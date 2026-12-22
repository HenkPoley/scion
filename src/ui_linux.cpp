/* ui_linux.cpp — host half of AppKit, GameController and AudioToolbox on the native Linux host (hostcall "ui",
 * uibridge.h), the counterpart of ui.cpp. SDL2 does windows, input, controllers, audio and the clipboard; FreeType and
 * fontconfig the text; libpng and libjpeg the images. Windows live on one host UI thread, as on Windows: their input
 * becomes MwEvents in a queue the guest drains.
 * Scion draws the menu bar and menus itself (see "menus" below).
 * Status items are StatusNotifierItems on D-Bus (see "the tray").
 * HiDPI: a scale per screen (screen_dpi; 96 = 1x), from SCION_SCALE, GDK_SCALE or Xft.dpi. A window takes the scale of
 * the screen it is on, and when that changes it keeps its size in points (UI_EV_DPI), as on Windows.
 * OpenGL views are in gl_linux.inc.
 * ponytail, not yet: per-pixel transparent windows, BMP/TIFF/GIF images. */
#include "scion.h"
#include "uibridge.h"
#include "pixelcopy.h"
#include "fontnames.h"
#include "metal/mtlbridge.h"
#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <fontconfig/fontconfig.h>
#include <png.h>
#include <jpeglib.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

/* the screens' scale, as dots per inch (96 = 1x). SCION_SCALE is a list: a number is every screen's scale ("2", "1.5"),
 * name=scale one screen's, by its RandR name ("DP-1=2,HDMI-1=1"), SDL's name for it or its index ("0=2"). Without a
 * number there, GDK_SCALE (GNOME's), else the X server's Xft.dpi resource (what KDE and Xfce set), else 96 */
static int g_dpi = 96;
static std::vector<std::pair<std::string, int>> g_dpi_named;
static std::map<int, int> g_dpi_test;   /* UI_TEST 11 (UI thread) */
static int to_dpi(double sc) { return sc >= 1 && sc <= 4 ? (int)(96 * sc + 0.5) : 0; }
static void dpi_init(Display *d) {
    double sc = 0;
    if (const char *e = getenv("SCION_SCALE")) {
        std::string s = e;
        for (size_t a = 0, b; a <= s.size(); a = b + 1) {
            b = s.find(',', a); if (b == std::string::npos) b = s.size();
            std::string t = s.substr(a, b - a);
            size_t eq = t.rfind('=');
            if (eq == std::string::npos) sc = atof(t.c_str());
            else if (int v = to_dpi(atof(t.c_str() + eq + 1))) g_dpi_named.push_back({t.substr(0, eq), v});
        }
    }
    if (!sc) {
        if (const char *e2 = getenv("GDK_SCALE")) sc = atof(e2);
        else if (const char *r = d ? XResourceManagerString(d) : nullptr) { if (const char *x = strstr(r, "Xft.dpi:")) sc = atof(x + 8) / 96; }
    }
    if (int v = to_dpi(sc)) g_dpi = v;
}
static Display *menu_dpy();
static std::string randr_name(const SDL_Rect &r) {   /* the RandR monitor at r ("DP-1"), "" without one (or libXrandr) */
    struct Mon { Atom name; int primary, automatic, noutput, x, y, width, height, mwidth, mheight; unsigned long *outputs; };
    static void *lib = dlopen("libXrandr.so.2", RTLD_NOW | RTLD_LOCAL);
    auto get = lib ? (Mon *(*)(Display *, Window, int, int *))dlsym(lib, "XRRGetMonitors") : nullptr;
    auto done = lib ? (void (*)(Mon *))dlsym(lib, "XRRFreeMonitors") : nullptr;
    Display *d = menu_dpy();
    if (!get || !done || !d) return "";
    int n = 0; Mon *m = get(d, DefaultRootWindow(d), 1, &n);
    std::string s;
    for (int i = 0; i < n; i++) if (m[i].x == r.x && m[i].y == r.y && m[i].width == r.w && m[i].height == r.h)
        if (char *a = XGetAtomName(d, m[i].name)) { s = a; XFree(a); }
    if (m) done(m);
    return s;
}
static int screen_dpi(int i) {   /* UI thread */
    auto t = g_dpi_test.find(i);
    if (t != g_dpi_test.end()) return t->second;
    SDL_Rect r;
    if (g_dpi_named.empty() || i < 0 || SDL_GetDisplayBounds(i, &r)) return g_dpi;
    const char *sdl = SDL_GetDisplayName(i);
    std::string names[] = {std::to_string(i), sdl ? sdl : "", randr_name(r)};
    for (auto &[n, v] : g_dpi_named) for (auto &m : names) if (!m.empty() && n == m) return v;
    return g_dpi;
}
/* 1x pixels -> the screen's: the scale of the window being drawn or laid out (PxScale, UI thread) */
static int g_px_dpi = 96;
static int px(int v) { return v * g_px_dpi / 96; }
struct PxScale { int old; explicit PxScale(int dpi) : old(g_px_dpi) { g_px_dpi = dpi; } ~PxScale() { g_px_dpi = old; } };
static uint64_t now_ns() { return (uint64_t)hc_clock(1, 0, 0, 0, 0, 0); }
static char *dup_str(const std::string &s) { char *p = (char *)malloc(s.size() + 1); memcpy(p, s.c_str(), s.size() + 1); return p; }

/* ======================================================================= event queue */
static std::mutex g_qmu;
static std::condition_variable g_qcv;
static std::deque<MwEvent> g_queue;
static bool g_woken;
static void push(MwEvent e) {
    e.time_ns = now_ns();
    { std::lock_guard<std::mutex> l(g_qmu); g_queue.push_back(e); }
    g_qcv.notify_all();
}
static A next_event(MwEvent *out, int64_t timeout_ns) {
    std::unique_lock<std::mutex> l(g_qmu);
    auto ready = [] { return !g_queue.empty() || g_woken; };
    if (timeout_ns < 0) g_qcv.wait(l, ready);
    else g_qcv.wait_for(l, std::chrono::nanoseconds(timeout_ns), ready);
    g_woken = false;
    if (g_queue.empty()) return 0;
    *out = g_queue.front(); g_queue.pop_front();
    return 1;
}

/* ======================================================================= keyboard */
/* SDL scan codes are USB HID usages -> Mac virtual key codes (kVK_*) */
static uint8_t mac_key_hid(int u) {
    static const uint8_t t[104] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x0B, 0x08, 0x02, 0x0E, 0x03, 0x05, 0x04, 0x22, 0x26, 0x28, 0x25,   /* 00: a.. */
        0x2E, 0x2D, 0x1F, 0x23, 0x0C, 0x0F, 0x01, 0x11, 0x20, 0x09, 0x0D, 0x07, 0x10, 0x06, 0x12, 0x13,   /* 10 */
        0x14, 0x15, 0x17, 0x16, 0x1A, 0x1C, 0x19, 0x1D, 0x24, 0x35, 0x33, 0x30, 0x31, 0x1B, 0x18, 0x21,   /* 20 */
        0x1E, 0x2A, 0x2A, 0x29, 0x27, 0x32, 0x2B, 0x2F, 0x2C, 0x39, 0x7A, 0x78, 0x63, 0x76, 0x60, 0x61,   /* 30 */
        0x62, 0x64, 0x65, 0x6D, 0x67, 0x6F, 0x69, 0x6B, 0x71, 0x72, 0x73, 0x74, 0x75, 0x77, 0x79, 0x7C,   /* 40 */
        0x7B, 0x7D, 0x7E, 0x47, 0x4B, 0x43, 0x4E, 0x45, 0x4C, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,   /* 50 */
        0x5B, 0x5C, 0x52, 0x41, 0x0A, 0x6E, 0xFF, 0x51,                                                   /* 60 */
    };
    switch (u) { case 224: return 0x3B; case 225: return 0x38; case 226: return 0x3A; case 227: return 0x37;
                 case 228: return 0x3E; case 229: return 0x3C; case 230: return 0x3D; case 231: return 0x36; }
    return u >= 0 && u < 104 ? t[u] : 0xFF;
}
/* PC set-1 scan codes (UI_INJECT carries Win32 key messages) -> Mac key codes; the same table as ui.cpp */
static uint8_t mac_key_scan(unsigned scan, bool ext) {
    static const uint8_t base[0x59] = {
        0xFF, 0x35, 0x12, 0x13, 0x14, 0x15, 0x17, 0x16, 0x1A, 0x1C, 0x19, 0x1D, 0x1B, 0x18, 0x33, 0x30,
        0x0C, 0x0D, 0x0E, 0x0F, 0x11, 0x10, 0x20, 0x22, 0x1F, 0x23, 0x21, 0x1E, 0x24, 0x3B, 0x00, 0x01,
        0x02, 0x03, 0x05, 0x04, 0x26, 0x28, 0x25, 0x29, 0x27, 0x32, 0x38, 0x2A, 0x06, 0x07, 0x08, 0x09,
        0x0B, 0x2D, 0x2E, 0x2B, 0x2F, 0x2C, 0x3C, 0x43, 0x3A, 0x31, 0x39, 0x7A, 0x78, 0x63, 0x76, 0x60,
        0x61, 0x62, 0x64, 0x65, 0x6D, 0x47, 0xFF, 0x59, 0x5B, 0x5C, 0x4E, 0x56, 0x57, 0x58, 0x45, 0x53,
        0x54, 0x55, 0x52, 0x41, 0xFF, 0xFF, 0x0A, 0x67, 0x6F,
    };
    if (ext) switch (scan) {
        case 0x1C: return 0x4C; case 0x1D: return 0x3E; case 0x35: return 0x4B; case 0x38: return 0x3D;
        case 0x47: return 0x73; case 0x48: return 0x7E; case 0x49: return 0x74; case 0x4B: return 0x7B;
        case 0x4D: return 0x7C; case 0x4F: return 0x77; case 0x50: return 0x7D; case 0x51: return 0x79;
        case 0x52: return 0x72; case 0x53: return 0x75; case 0x5B: return 0x37; case 0x5C: return 0x36;
        case 0x5D: return 0x6E; default: return 0xFF;
    }
    return scan < sizeof base ? base[scan] : 0xFF;
}
static bool is_modifier_key(uint8_t k) { return k >= 0x36 && k <= 0x3E; }   /* Command .. right Control, Caps Lock */
static uint32_t g_inject_mods;   /* modifiers held by injected key messages */
static uint32_t modifiers() {
    SDL_Keymod m = SDL_GetModState();
    uint32_t r = g_inject_mods;
    if (m & KMOD_SHIFT) r |= UI_MOD_SHIFT;
    if (m & KMOD_CTRL) r |= UI_MOD_CONTROL;
    if (m & KMOD_ALT) r |= UI_MOD_OPTION;
    if (m & KMOD_GUI) r |= UI_MOD_COMMAND;
    if (m & KMOD_CAPS) r |= UI_MOD_CAPS;
    return r;
}
static void put_utf8(uint32_t c, char *out) {
    if (c < 0x80) { out[0] = (char)c; out[1] = 0; }
    else if (c < 0x800) { out[0] = (char)(0xC0 | c >> 6); out[1] = (char)(0x80 | (c & 0x3F)); out[2] = 0; }
    else { out[0] = (char)(0xE0 | c >> 12); out[1] = (char)(0x80 | ((c >> 6) & 0x3F)); out[2] = (char)(0x80 | (c & 0x3F)); out[3] = 0; }
}
/* the characters of a key: Mac function-key characters, else the layout's character (shifted for letters and the US
 * symbols). ponytail: input methods and dead keys need SDL_TEXTINPUT */
static void key_chars(uint8_t mac, uint32_t base, uint32_t mods, char *chars, char *nomod) {
    static const struct { uint8_t k; uint16_t c; } fn[] = {{0x7E, 0xF700}, {0x7D, 0xF701}, {0x7B, 0xF702}, {0x7C, 0xF703},
        {0x7A, 0xF704}, {0x78, 0xF705}, {0x63, 0xF706}, {0x76, 0xF707}, {0x60, 0xF708}, {0x61, 0xF709}, {0x62, 0xF70A},
        {0x64, 0xF70B}, {0x65, 0xF70C}, {0x6D, 0xF70D}, {0x67, 0xF70E}, {0x6F, 0xF70F}, {0x72, 0xF727}, {0x75, 0xF728},
        {0x73, 0xF729}, {0x77, 0xF72B}, {0x74, 0xF72C}, {0x79, 0xF72D}, {0x33, 0x7F}, {0x24, '\r'}, {0x4C, 0x03}, {0x30, '\t'}, {0x35, 0x1B}};
    for (auto &f : fn) if (f.k == mac) { put_utf8(f.c, chars); put_utf8(f.c, nomod); return; }
    chars[0] = nomod[0] = 0;
    if (!base || base >= 0x110000) return;
    bool shift = mods & UI_MOD_SHIFT;
    uint32_t c = base;
    if (c >= 'a' && c <= 'z') { if (shift != !!(mods & UI_MOD_CAPS)) c -= 32; }
    else if (shift && c < 128) { static const char *from = "1234567890-=[]\\;',./`", *to = "!@#$%^&*()_+{}|:\"<>?~"; if (const char *p = strchr(from, (int)c)) c = (uint32_t)to[p - from]; }
    put_utf8(c, nomod);
    if (mods & UI_MOD_CONTROL && c >= '@' && c <= '_') c -= 64;
    else if (mods & UI_MOD_CONTROL && c >= 'a' && c <= 'z') c -= 96;
    put_utf8(c, chars);
}

/* ======================================================================= windows */
struct Win {
    uint32_t id;
    SDL_Window *sw = nullptr;
    uint32_t style = 0;
    bool fullscreen = false, cursor_hidden = false, inside = false;
    int lastx = INT32_MIN, lasty = INT32_MIN, buttons = 0;
    int clicks = 0; uint64_t last_click = 0; int click_btn = -1, clickx = 0, clicky = 0;
    std::mutex pmu; std::vector<uint32_t> px; int pw = 0, ph = 0;   /* UI_PRESENT */
    int mb = 0;                      /* the menu bar's height: the client area is the content plus the bar, above it */
    int dpi = 96;                    /* its screen's scale (UI thread) */
    unsigned long content = 0;       /* a Metal layer's X window: a child under the menu bar (Vulkan presents to it) */
    unsigned long gl_content = 0;    /* the same for OpenGL frames (gl_linux.inc); hidden while the guest composites the window */
    std::atomic<bool> gl_shown{false}; std::atomic<int> gl_w{0}, gl_h{0};   /* it is mapped; its size */
    int minw = 0, minh = 0, maxw = 0, maxh = 0;   /* content size limits */
    std::vector<int> bar_top, bar_x, bar_w; int bar_hot = -1, bar_open = -1;   /* the bar's titles (UI thread) */
};
static std::mutex g_wmu;
static std::vector<Win *> g_wins;
static std::atomic<bool> g_relative{false};
static Win *win_by_id(uint32_t id) { std::lock_guard<std::mutex> l(g_wmu); return id && id <= g_wins.size() ? g_wins[id - 1] : nullptr; }
static Win *win_by_sdl(uint32_t sdl_id) {
    SDL_Window *s = SDL_GetWindowFromID(sdl_id);
    std::lock_guard<std::mutex> l(g_wmu);
    for (Win *w : g_wins) if (w->sw && w->sw == s) return w;
    return nullptr;
}
static MwEvent ev(Win *w, uint32_t type) { MwEvent e{}; e.type = type; e.window = w ? w->id : 0; e.modifiers = modifiers(); return e; }
static void mouse(Win *w, uint32_t type, int x, int y, int button, float dx = 0, float dy = 0, bool rel = false) {
    MwEvent e = ev(w, type);
    e.x = x; e.y = y; e.button = (uint32_t)button;
    if (rel) { e.dx = dx; e.dy = dy; }
    else if (w->lastx != INT32_MIN) { e.dx = (float)(x - w->lastx); e.dy = (float)(y - w->lasty); }
    if (type == UI_EV_MOUSE_DOWN) {
        uint64_t t = now_ns();
        bool near = abs(x - w->clickx) <= 4 && abs(y - w->clicky) <= 4;
        w->clicks = button == w->click_btn && near && t - w->last_click < 500000000ull ? w->clicks + 1 : 1;
        w->last_click = t; w->click_btn = button; w->clickx = x; w->clicky = y;
        w->buttons |= 1 << (button < 2 ? button : 2);
    }
    if (type == UI_EV_MOUSE_UP) w->buttons &= ~(1 << (button < 2 ? button : 2));
    e.clicks = type == UI_EV_MOUSE_MOVE ? 0 : (uint32_t)w->clicks;
    e.b = (uint32_t)w->buttons;
    w->lastx = x; w->lasty = y;
    push(e);
}
static void key(Win *w, uint8_t mac, uint32_t base, bool down, bool repeat) {
    if (mac == 0xFF) return;
    if (is_modifier_key(mac)) { MwEvent e = ev(w, UI_EV_FLAGS); e.keycode = mac; e.a = down; push(e); return; }
    MwEvent e = ev(w, down ? UI_EV_KEY_DOWN : UI_EV_KEY_UP);
    e.keycode = mac; e.a = down && repeat;
    if (mac >= 0x41 && mac <= 0x5C && mac != 0x48 && mac != 0x49 && mac != 0x4A) e.modifiers |= UI_MOD_NUMPAD;
    if ((mac >= 0x60 && mac <= 0x7E) || mac == 0x72) e.modifiers |= UI_MOD_FUNCTION;
    key_chars(mac, base, e.modifiers, e.chars, e.chars_nomod);
    push(e);
}
static void draw_bar(Win *w, SDL_Surface *s);
static void redraw(Win *w) {   /* UI thread: the presented pixels into the window, under the menu bar */
    if (!w || !w->sw) return;
    std::lock_guard<std::mutex> l(w->pmu);
    if ((!w->pw || !w->ph || w->px.empty()) && !w->mb) return;   /* nothing of ours (a Metal window: Vulkan's) */
    SDL_Surface *s = SDL_GetWindowSurface(w->sw);
    if (!s) return;
    if (w->pw && w->ph && !w->px.empty())
        if (SDL_Surface *src = SDL_CreateRGBSurfaceWithFormatFrom(w->px.data(), w->pw, w->ph, 32, w->pw * 4, SDL_PIXELFORMAT_ARGB8888)) {
            SDL_Rect at{0, w->mb, w->pw, w->ph};
            SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE); SDL_BlitSurface(src, nullptr, s, &at); SDL_FreeSurface(src);
        }
    if (w->mb) draw_bar(w, s);
    SDL_UpdateWindowSurface(w->sw);
}

/* ======================================================================= raw input (GCKeyboard / GCMouse) */
static std::mutex g_rmu;
static std::condition_variable g_rcv;
static std::deque<MwRaw> g_raw;
static std::atomic<bool> g_raw_on{false};
static void raw_push(MwRaw r) {
    r.time_ns = now_ns();
    { std::lock_guard<std::mutex> l(g_rmu); if (g_raw.size() < 4096) g_raw.push_back(r); }
    g_rcv.notify_all();
}

/* ======================================================================= controllers */
static SDL_GameController *g_pads[4];
static MwPad g_virtual[4];
static bool g_virtual_on[4];
static uint16_t g_rumble_seen[4][2];

/* ======================================================================= status items, tests */
struct Tray { std::vector<uint32_t> px; uint32_t w = 0, h = 0; std::string tip; };
static std::map<int, Tray> g_trays;   /* g_tray_mu */
struct TrayMenuItem { int32_t id, level; uint32_t flags; std::string title; };
struct TrayMenu { std::vector<TrayMenuItem> items; uint32_t rev = 0; };
static std::map<int, TrayMenu> g_tray_menus;   /* g_tray_mu: the status items' menus (UI_STATUS_MENU) */
static std::mutex g_tray_mu;
static std::condition_variable g_tray_cv;   /* a menu changed */
static std::mutex g_test_mu;
static std::string g_test_dialog; static bool g_test_dialog_set;
static int g_test_popup = -1;
static std::string g_test_notify;   /* the last notification, "title\nbody" (UI_TEST 6) */
static std::string g_test_open;     /* the last UI_OPEN, "how target" (UI_TEST 7) */
static bool g_test_open_dry;        /* tests: UI_OPEN only records */
/* a program run in the background, its output discarded; false when it cannot start */
static bool run_detached(std::vector<std::string> args) {
    std::vector<char *> argv;
    for (auto &s : args) argv.push_back((char *)s.c_str());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa; posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0); posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    bool ok = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ) == 0;
    posix_spawn_file_actions_destroy(&fa);
    if (ok) std::thread([pid] { waitpid(pid, nullptr, 0); }).detach();
    return ok;
}

/* ======================================================================= UI thread */
struct Req { int op; A a, b, c, d, e; A r; bool done; };
static Uint32 g_req_event = (Uint32)-1;
static std::thread::id g_ui_thread;
static std::mutex g_reqmu;
static std::condition_variable g_reqcv;
static std::deque<Req *> g_reqs;
static A ui_thread_op(Req *q);
static int bar_hit(Win *w, int x);
static void bar_click(Win *w, int t);
static int want_mb(Win *w);
static void set_mb(Win *w, bool resize);
static void apply_limits(Win *w);
/* a titled window's top, y (its menu bar's), not above the top of its screen: its title bar must be reachable */
static int reachable_top(uint32_t style, int x, int y, int w) {
    SDL_Rect row{x, y, std::max(1, w), 1}, u;
    int i = SDL_GetRectDisplayIndex(&row);
    if (!(style & UI_STYLE_TITLED) || i < 0 || SDL_GetDisplayUsableBounds(i, &u)) return y;
    return std::max(y, u.y);
}
static void place_content(Win *w);
static void check_dpi(Win *w);
static A menu_set(const MwMenuItem *items, A n);
static A popup_menu(Win *w, int x, int y, const MwMenuItem *items, A n);
static void tray_update(int id);
static A tray_test(int id, int op, char *buf, A cap);
static A tray_menu(int id, const MwMenuItem *items, A n);
enum { UI_PRIV_METAL = 1000,   /* ui_native_window: the window gets a Metal layer -> the X window it draws into */
       UI_PRIV_GL };           /* gl_linux.inc: window, 1 shows / 0 hides the child OpenGL frames go to -> its X window */
static void drain_reqs() {
    for (;;) {
        Req *q = nullptr;
        {
            std::lock_guard<std::mutex> l(g_reqmu);
            if (g_reqs.empty()) return;
            q = g_reqs.front();
            g_reqs.pop_front();
        }
        q->r = ui_thread_op(q);
        { std::lock_guard<std::mutex> l(g_reqmu); q->done = true; }
        g_reqcv.notify_all();
    }
}
static void handle(const SDL_Event &e) {
    if (g_req_event != (Uint32)-1 && e.type == g_req_event) {
        drain_reqs();
        return;
    }
    switch (e.type) {
    case SDL_WINDOWEVENT: {
        Win *w = win_by_sdl(e.window.windowID); if (!w) return;
        switch (e.window.event) {
        case SDL_WINDOWEVENT_CLOSE: push(ev(w, UI_EV_CLOSE_REQUEST)); break;   /* the guest decides (windowShouldClose:) */
        case SDL_WINDOWEVENT_FOCUS_GAINED: case SDL_WINDOWEVENT_FOCUS_LOST: { MwEvent m = ev(w, UI_EV_FOCUS); m.a = e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED; push(m); break; }
        case SDL_WINDOWEVENT_SIZE_CHANGED: { MwEvent m = ev(w, UI_EV_RESIZE); m.x = e.window.data1; m.y = e.window.data2 - w->mb; m.a = (uint32_t)w->dpi; push(m); place_content(w); redraw(w); break; }
        case SDL_WINDOWEVENT_MOVED: push(ev(w, UI_EV_MOVE)); check_dpi(w); break;
        case SDL_WINDOWEVENT_DISPLAY_CHANGED: check_dpi(w); break;
        case SDL_WINDOWEVENT_MINIMIZED: { MwEvent m = ev(w, UI_EV_MINIMIZE); m.a = 1; push(m); break; }
        case SDL_WINDOWEVENT_RESTORED: { MwEvent m = ev(w, UI_EV_MINIMIZE); m.a = 0; push(m); break; }
        case SDL_WINDOWEVENT_ENTER: w->inside = true; push(ev(w, UI_EV_MOUSE_ENTER)); break;
        case SDL_WINDOWEVENT_LEAVE: w->inside = false; w->lastx = INT32_MIN; push(ev(w, UI_EV_MOUSE_EXIT)); if (w->bar_hot >= 0) { w->bar_hot = -1; redraw(w); } break;
        case SDL_WINDOWEVENT_EXPOSED: redraw(w); break;
        }
        break;
    }
    case SDL_KEYDOWN: case SDL_KEYUP: {
        if (g_raw_on) { MwRaw r{}; r.type = UI_RAW_KEY; r.code = (uint32_t)e.key.keysym.scancode; r.down = e.type == SDL_KEYDOWN; if (!e.key.repeat) raw_push(r); }
        Win *w = win_by_sdl(e.key.windowID); if (!w) return;
        if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F4 && (e.key.keysym.mod & KMOD_ALT)) { push(ev(w, UI_EV_CLOSE_REQUEST)); return; }
        uint32_t base = e.key.keysym.sym & SDLK_SCANCODE_MASK ? 0 : (uint32_t)e.key.keysym.sym;
        key(w, mac_key_hid(e.key.keysym.scancode), base, e.type == SDL_KEYDOWN, e.key.repeat);
        break;
    }
    case SDL_MOUSEMOTION: {
        if (g_raw_on) { MwRaw r{}; r.type = UI_RAW_MOVE; r.dx = (float)e.motion.xrel; r.dy = (float)e.motion.yrel; raw_push(r); }
        Win *w = win_by_sdl(e.motion.windowID); if (!w) return;
        int hot = w->mb && !w->buttons && e.motion.y < w->mb ? bar_hit(w, e.motion.x) : -1;   /* over the menu bar */
        if (hot != w->bar_hot) { w->bar_hot = hot; redraw(w); }
        if (w->mb && !w->buttons && e.motion.y < w->mb && !g_relative) break;
        mouse(w, UI_EV_MOUSE_MOVE, e.motion.x, e.motion.y - w->mb, -1, (float)e.motion.xrel, (float)e.motion.yrel, g_relative);
        break;
    }
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: {
        int b = e.button.button == SDL_BUTTON_LEFT ? 0 : e.button.button == SDL_BUTTON_RIGHT ? 1 : 2 + (e.button.button > SDL_BUTTON_MIDDLE ? e.button.button - SDL_BUTTON_MIDDLE : 0);
        if (g_raw_on) { MwRaw r{}; r.type = UI_RAW_BUTTON; r.code = (uint32_t)(b < 2 ? b : b == 2 ? 2 : b + 1 - 2); r.down = e.type == SDL_MOUSEBUTTONDOWN; raw_push(r); }
        Win *w = win_by_sdl(e.button.windowID); if (!w) return;
        if (w->mb && !w->buttons && e.button.y < w->mb && !g_relative) {   /* the menu bar's: a title opens its menu */
            int t = e.type == SDL_MOUSEBUTTONDOWN && b == 0 ? bar_hit(w, e.button.x) : -1;
            if (t >= 0) bar_click(w, t);
            break;
        }
        mouse(w, e.type == SDL_MOUSEBUTTONDOWN ? UI_EV_MOUSE_DOWN : UI_EV_MOUSE_UP, e.button.x, e.button.y - w->mb, b);
        break;
    }
    case SDL_MOUSEWHEEL: {
        if (g_raw_on) { MwRaw r{}; r.type = UI_RAW_SCROLL; r.dx = e.wheel.preciseX; r.dy = e.wheel.preciseY; raw_push(r); }
        Win *w = win_by_sdl(e.wheel.windowID); if (!w) return;
        MwEvent m = ev(w, UI_EV_SCROLL);
        SDL_GetMouseState(&m.x, &m.y); m.y -= w->mb;
        m.dx = -e.wheel.preciseX; m.dy = e.wheel.preciseY;
        push(m);
        break;
    }
    case SDL_CONTROLLERDEVICEADDED:
        for (int i = 0; i < 4; i++) if (!g_pads[i]) { g_pads[i] = SDL_GameControllerOpen(e.cdevice.which); break; }
        break;
    case SDL_CONTROLLERDEVICEREMOVED:
        for (int i = 0; i < 4; i++)
            if (g_pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pads[i])) == e.cdevice.which) { SDL_GameControllerClose(g_pads[i]); g_pads[i] = nullptr; }
        break;
    case SDL_QUIT: { MwEvent m{}; m.type = UI_EV_QUIT; push(m); break; }
    }
}
static void ui_start() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::mutex m; std::condition_variable cv; bool ready = false;
        std::thread([&] {
            SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");          /* signals belong to the guest */
            SDL_SetHint(SDL_HINT_VIDEODRIVER, "x11");               /* Metal layers draw into X11 windows (XWayland on Wayland) */
            XInitThreads();                                          /* Vulkan presents from other threads */
            /* window surfaces on X11 itself: a GL-backed one would re-create the X window, under a Metal layer's swapchain */
            SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
            SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
            /* no XGrabPointer on a press (X's own implicit grab keeps drags in the window): an open menu grabs the pointer */
            SDL_SetHint(SDL_HINT_MOUSE_AUTO_CAPTURE, "0");
            SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
            if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS)) fprintf(stderr, "scion: SDL: %s\n", SDL_GetError());
            /* Async X11 errors (e.g. BadWindow on X_SendEvent during rapid window teardown) must not invoke Xlib's
             * default exit(1) handler on the detached UI thread, which would deadlock callers waiting in on_ui(). */
            XSetErrorHandler([](Display *dpy, XErrorEvent *err) -> int {
                if (err->error_code == BadWindow || err->error_code == BadDrawable || err->error_code == BadMatch) {
                    TRACE("X11 transient error: code=%d req=%d minor=%d res=0x%lx\n",
                          (int)err->error_code, (int)err->request_code, (int)err->minor_code, (unsigned long)err->resourceid);
                } else {
                    char msg[128] = "";
                    if (dpy) XGetErrorText(dpy, err->error_code, msg, sizeof msg);
                    fprintf(stderr, "scion: X11 error: %s (code=%d req=%d minor=%d res=0x%lx)\n",
                            msg, (int)err->error_code, (int)err->request_code, (int)err->minor_code, (unsigned long)err->resourceid);
                }
                return 0;
            });
            if (Display *d = XOpenDisplay(nullptr)) { dpi_init(d); XCloseDisplay(d); } else dpi_init(nullptr);
            g_req_event = SDL_RegisterEvents(1);
            g_ui_thread = std::this_thread::get_id();
            { std::lock_guard<std::mutex> l(m); ready = true; cv.notify_all(); }
            SDL_Event e;
            for (;;) {
                drain_reqs();
                if (SDL_WaitEventTimeout(&e, 250)) {
                    handle(e);
                    while (SDL_PollEvent(&e)) handle(e);
                }
            }
        }).detach();
        std::unique_lock<std::mutex> l(m); cv.wait(l, [&] { return ready; });
    });
}
static A on_ui(int op, A a = 0, A b = 0, A c = 0, A d = 0, A e = 0) {
    ui_start();
    Req q{op, a, b, c, d, e, 0, false};
    if (std::this_thread::get_id() == g_ui_thread) return ui_thread_op(&q);
    {
        std::lock_guard<std::mutex> l(g_reqmu);
        g_reqs.push_back(&q);
    }
    bool pushed = false;
    if (g_req_event != (Uint32)-1) {
        SDL_Event ev{}; ev.type = g_req_event;
        pushed = SDL_PushEvent(&ev) > 0;
    }
    std::unique_lock<std::mutex> l(g_reqmu);
    if (pushed) {
        g_reqcv.wait(l, [&] { return q.done; });
    } else {
        while (!q.done) {
            if (g_reqcv.wait_for(l, std::chrono::milliseconds(5), [&] { return q.done; })) break;
            if (g_req_event != (Uint32)-1) {
                l.unlock();
                SDL_Event ev{}; ev.type = g_req_event;
                SDL_PushEvent(&ev);
                l.lock();
            }
        }
    }
    return q.r;
}

/* ---------------------------------------------------------------- file dialogs, Win32 messages for tests
 * The desktop's own dialog through xdg-desktop-portal (inside a Flatpak too); zenity where there is no portal. */
static bool portal_file_dialog(const MwFileDialog *d, const std::string &parent, std::string &out);
static A file_dialog(const MwFileDialog *d) {
    {
        std::lock_guard<std::mutex> l(g_test_mu);
        if (g_test_dialog_set) { g_test_dialog_set = false; return g_test_dialog.empty() ? 0 : (A)dup_str(g_test_dialog); }
    }
    std::string parent, out;
    if (Win *w = win_by_id(d->window)) {
        SDL_SysWMinfo i; SDL_VERSION(&i.version);
        if (SDL_GetWindowWMInfo(w->sw, &i) && i.subsystem == SDL_SYSWM_X11) { char b[32]; snprintf(b, sizeof b, "x11:%lx", (unsigned long)i.info.x11.window); parent = b; }
    }
    if (portal_file_dialog(d, parent, out)) return out.empty() ? 0 : (A)dup_str(out);
    auto q = [](const char *s) { std::string r = "'"; for (const char *c = s; *c; c++) { if (*c == '\'') r += "'\\''"; else r += *c; } return r + "'"; };
    std::string cmd = "zenity --file-selection";
    if (d->flags & UI_FD_SAVE) cmd += " --save --confirm-overwrite";
    if (!(d->flags & UI_FD_SAVE) && (d->flags & UI_FD_DIRS) && !(d->flags & UI_FD_FILES)) cmd += " --directory";
    if (!(d->flags & UI_FD_SAVE) && (d->flags & UI_FD_MULTIPLE)) cmd += " --multiple --separator='\n'";
    if (d->title && *d->title) cmd += " --title=" + q(d->title);
    std::string start = d->directory && *d->directory ? std::string(d->directory) + "/" : "";
    if (d->filename && *d->filename) start += d->filename;
    if (!start.empty()) cmd += " --filename=" + q(start.c_str());
    if (d->types && *d->types) {
        std::string t = d->types, f;
        for (size_t i = 0; i <= t.size();) { size_t j = t.find(';', i); if (j == std::string::npos) j = t.size(); if (j > i) f += " *." + t.substr(i, j - i); i = j + 1; }
        cmd += " --file-filter=" + q(f.c_str() + 1);
    }
    if (FILE *p = popen((cmd + " 2>/dev/null").c_str(), "r")) { char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, p)) > 0) out.append(b, n); pclose(p); }
    if (!out.empty() && out.back() != '\n') out += '\n';
    return out.empty() ? 0 : (A)dup_str(out);
}
/* scion open: a folder dialog for the .app to run, "" when cancelled */
std::string mw_choose_app() {
    MwFileDialog d = {}; d.flags = UI_FD_DIRS; d.title = "Open a macOS app"; d.button = "Open";
    char *r = (char *)file_dialog(&d);
    std::string s = r ? r : ""; free(r);
    return s.substr(0, s.find('\n'));
}
/* the library window's file dialog: a folder (an App.app) or a file, "" when cancelled */
std::string mw_choose_path(const char *title, bool dirs) {
    MwFileDialog d = {}; d.flags = dirs ? UI_FD_DIRS : UI_FD_FILES; d.title = title; d.button = "Open";
    char *r = (char *)file_dialog(&d);
    std::string s = r ? r : ""; free(r);
    return s.substr(0, s.find('\n'));
}
/* tests drive windows with Win32 messages (UI_INJECT): the ones they use, as ui.cpp's window procedure sees them */
static A inject(Win *w, unsigned msg, uint64_t wp, uint64_t lp) {
    int x = (int16_t)(lp & 0xFFFF), y = (int16_t)(lp >> 16 & 0xFFFF);
    switch (msg) {
    case 0x10: push(ev(w, UI_EV_CLOSE_REQUEST)); return 0;                                  /* WM_CLOSE */
    case 0x100: case 0x101: case 0x104: case 0x105: {                                         /* WM_(SYS)KEYDOWN/UP */
        bool down = msg == 0x100 || msg == 0x104;
        uint32_t m = wp == 0x10 || wp == 0xA0 || wp == 0xA1 ? UI_MOD_SHIFT : wp == 0x11 || wp == 0xA2 || wp == 0xA3 ? UI_MOD_CONTROL
                   : wp == 0x12 || wp == 0xA4 || wp == 0xA5 ? UI_MOD_OPTION : wp == 0x5B || wp == 0x5C ? UI_MOD_COMMAND : 0;
        if (m) g_inject_mods = down ? g_inject_mods | m : g_inject_mods & ~m;
        uint32_t base = wp >= 'A' && wp <= 'Z' ? (uint32_t)(wp + 32) : wp >= '0' && wp <= '9' ? (uint32_t)wp : wp == 0x20 ? ' ' : 0;
        key(w, mac_key_scan((unsigned)(lp >> 16 & 0xFF), lp >> 24 & 1), base, down, down && (lp >> 30 & 1));
        return 0;
    }
    case 0x200: mouse(w, UI_EV_MOUSE_MOVE, x, y, -1); return 0;                               /* WM_MOUSEMOVE */
    case 0x201: case 0x204: case 0x207: mouse(w, UI_EV_MOUSE_DOWN, x, y, msg == 0x201 ? 0 : msg == 0x204 ? 1 : 2); return 0;
    case 0x202: case 0x205: case 0x208: mouse(w, UI_EV_MOUSE_UP, x, y, msg == 0x202 ? 0 : msg == 0x205 ? 1 : 2); return 0;
    case 0x20A: case 0x20E: {                                                                 /* WM_MOUSE(H)WHEEL: screen coordinates */
        int wx = 0, wy = 0; SDL_GetWindowPosition(w->sw, &wx, &wy);
        MwEvent e = ev(w, UI_EV_SCROLL); e.x = x - wx; e.y = y - wy;
        float d = (float)(int16_t)(wp >> 16) / 120;
        if (msg == 0x20A) e.dy = d; else e.dx = -d;
        push(e);
        return 0;
    }
    }
    return -1;
}

/* a child window without input: the pointer stays in SDL's window. Else SDL gets no motion when the pointer jumps from the
 * child to the menu bar, and a click there counts where the pointer was before */
static void no_input(Display *d, Window w) {
    static void *lib = dlopen("libXext.so.6", RTLD_NOW | RTLD_LOCAL);
    static auto shape = lib ? (void (*)(Display *, Window, int, int, int, XRectangle *, int, int, int))dlsym(lib, "XShapeCombineRectangles") : nullptr;
    if (shape) shape(d, w, 2 /* ShapeInput */, 0, 0, nullptr, 0, 0 /* ShapeSet */, 0);
}
static A ui_thread_op(Req *q) {
    switch (q->op) {
    case UI_WINDOW_CREATE: {
        const MwWindowDesc *d = (const MwWindowDesc *)q->a;
        Uint32 fl = SDL_WINDOW_HIDDEN | (d->style & UI_STYLE_RESIZABLE ? SDL_WINDOW_RESIZABLE : 0) | (d->style & UI_STYLE_TITLED ? 0 : SDL_WINDOW_BORDERLESS);
        Win *w = new Win; w->style = d->style;
        bool center = d->x < -30000 || d->y < -30000;
        SDL_Rect want{center ? 0 : d->x, center ? 0 : d->y, std::max(1, d->w), std::max(1, d->h)};
        w->dpi = screen_dpi(center ? 0 : std::max(0, SDL_GetRectDisplayIndex(&want)));
        w->mb = want_mb(w);
        int x = center ? (int)SDL_WINDOWPOS_CENTERED : d->x, y = center ? (int)SDL_WINDOWPOS_CENTERED : reachable_top(d->style, d->x, d->y - w->mb, d->w);
        SDL_Window *sw = SDL_CreateWindow(d->title ? d->title : "", x, y, d->w > 0 ? d->w : 1, (d->h > 0 ? d->h : 1) + w->mb, fl);
        if (!sw) { TRACE("SDL_CreateWindow: %s\n", SDL_GetError()); delete w; return 0; }
        w->sw = sw;
        { std::lock_guard<std::mutex> l(g_wmu); g_wins.push_back(w); w->id = (uint32_t)g_wins.size(); }
        if (d->visible) SDL_ShowWindow(sw);
        /* the window must exist on the X server before another connection (Vulkan's) names it */
        SDL_SysWMinfo i; SDL_VERSION(&i.version);
        if (SDL_GetWindowWMInfo(sw, &i) && i.subsystem == SDL_SYSWM_X11) { XSync(i.info.x11.display, False);
        }
        return w->id;
    }
    case UI_WINDOW_SET: {
        Win *w = win_by_id((uint32_t)q->a);
        if (!w || !w->sw) return -1;
        switch (q->b) {
        case UI_W_TITLE: SDL_SetWindowTitle(w->sw, q->c ? (const char *)q->c : ""); return 0;
        case UI_W_FRAME: SDL_SetWindowPosition(w->sw, (int)q->c, (int)q->d - w->mb); SDL_SetWindowSize(w->sw, (int)(q->e & 0xFFFFFFFF), (int)(q->e >> 32) + w->mb); return 0;
        case UI_W_SHOW:
            if (!q->c) SDL_HideWindow(w->sw);
            else { SDL_ShowWindow(w->sw); if (q->c == 2) SDL_RaiseWindow(w->sw); redraw(w); }
            return 0;
        case UI_W_CLOSE: {
            SDL_Window *sw = nullptr;
            { std::lock_guard<std::mutex> l(g_wmu); sw = w->sw; w->sw = nullptr; }
            { std::lock_guard<std::mutex> l(w->pmu); w->px.clear(); w->px.shrink_to_fit(); w->pw = w->ph = 0; }
            if (sw) {
                SDL_SysWMinfo i; SDL_VERSION(&i.version);
                if (SDL_GetWindowWMInfo(sw, &i) && i.subsystem == SDL_SYSWM_X11) XSync(i.info.x11.display, False);
                SDL_DestroyWindow(sw);
            }
            return 0;
        }
        case UI_W_MINIMIZE: if (q->c) SDL_MinimizeWindow(w->sw); else SDL_RestoreWindow(w->sw); return 0;
        case UI_W_FULLSCREEN:
            if ((q->c != 0) != w->fullscreen) {
                w->fullscreen = q->c != 0;
                set_mb(w, false);   /* none in full screen; back when the window size (which had it) comes back */
                SDL_SetWindowFullscreen(w->sw, w->fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                MwEvent e = ev(w, UI_EV_FULLSCREEN); e.a = w->fullscreen; push(e);
            }
            return 0;
        case UI_W_MIN_SIZE: w->minw = (int)q->c; w->minh = (int)q->d; apply_limits(w); return 0;
        case UI_W_MAX_SIZE: w->maxw = (int)q->c; w->maxh = (int)q->d; apply_limits(w); return 0;
        case UI_W_ASPECT: return 0;   /* ponytail: SDL2 has no aspect constraint */
        case UI_W_STYLE:
            w->style = (uint32_t)q->c;
            SDL_SetWindowBordered(w->sw, w->style & UI_STYLE_TITLED ? SDL_TRUE : SDL_FALSE);
            SDL_SetWindowResizable(w->sw, w->style & UI_STYLE_RESIZABLE ? SDL_TRUE : SDL_FALSE);
            set_mb(w, true);
            return 0;
        case UI_W_CURSOR_HIDDEN: w->cursor_hidden = q->c != 0; return 0;
        case UI_W_TRANSPARENT: return 0;   /* ponytail: opaque */
        }
        return -1;
    }
    case UI_WINDOW_INFO: {
        Win *w = win_by_id((uint32_t)q->a);
        MwWindowInfo *o = (MwWindowInfo *)q->b;
        memset(o, 0, sizeof *o);
        if (!w || !w->sw) return -1;
        SDL_GetWindowPosition(w->sw, &o->x, &o->y); SDL_GetWindowSize(w->sw, &o->w, &o->h);
        int t = 0, l = 0, b = 0, r = 0; SDL_GetWindowBordersSize(w->sw, &t, &l, &b, &r);
        o->fx = o->x - l; o->fy = o->y - t; o->fw = o->w + l + r; o->fh = o->h + t + b;
        o->y += w->mb; o->h -= w->mb;   /* the content is below the menu bar */
        Uint32 f = SDL_GetWindowFlags(w->sw);
        o->dpi = (uint32_t)w->dpi; o->key = (f & SDL_WINDOW_INPUT_FOCUS) != 0; o->visible = (f & SDL_WINDOW_SHOWN) && !(f & SDL_WINDOW_HIDDEN);
        o->minimized = (f & SDL_WINDOW_MINIMIZED) != 0; o->zoomed = (f & SDL_WINDOW_MAXIMIZED) != 0; o->fullscreen = w->fullscreen;
        return 0;
    }
    case UI_SCREEN: {
        int n = SDL_GetNumVideoDisplays(); if (n < 1) n = 0;
        if (q->a < 0 || q->a >= n) return n;
        MwScreen *s = (MwScreen *)q->b; memset(s, 0, sizeof *s);
        SDL_Rect r, u; SDL_GetDisplayBounds((int)q->a, &r); if (SDL_GetDisplayUsableBounds((int)q->a, &u)) u = r;
        s->x = r.x; s->y = r.y; s->w = r.w; s->h = r.h; s->vx = u.x; s->vy = u.y; s->vw = u.w; s->vh = u.h;
        s->dpi = (uint32_t)screen_dpi((int)q->a); s->primary = q->a == 0;
        SDL_DisplayMode m; s->refresh_mhz = !SDL_GetCurrentDisplayMode((int)q->a, &m) && m.refresh_rate > 1 ? (uint32_t)m.refresh_rate * 1000 : 60000;
        const char *nm = SDL_GetDisplayName((int)q->a); snprintf(s->name, sizeof s->name, "%s", nm ? nm : "screen");
        return n;
    }
    case UI_MENU: return menu_set((const MwMenuItem *)q->a, q->b);
    case UI_PRIV_METAL: {   /* windows that can have a menu bar get a child window for the layer, under the bar */
        Win *w = win_by_id((uint32_t)q->a);
        if (!w || !w->sw) return 0;
        SDL_SysWMinfo i; SDL_VERSION(&i.version);
        if (!SDL_GetWindowWMInfo(w->sw, &i) || i.subsystem != SDL_SYSWM_X11) return 0;
        if (!(w->style & UI_STYLE_TITLED) || (w->style & UI_STYLE_NOMENU)) return (A)i.info.x11.window;
        if (!w->content) {
            Display *d = i.info.x11.display;
            XSetWindowAttributes a{}; a.background_pixmap = None;   /* nothing painted over Vulkan's frames */
            int cw = 1, ch = 1; SDL_GetWindowSize(w->sw, &cw, &ch);
            w->content = XCreateWindow(d, i.info.x11.window, 0, w->mb, (unsigned)std::max(1, cw), (unsigned)std::max(1, ch - w->mb), 0, CopyFromParent,
                                       InputOutput, CopyFromParent, CWBackPixmap, &a);
            no_input(d, w->content);
            XMapWindow(d, w->content); XSync(d, False);
        }
        return (A)w->content;
    }
    case UI_PRIV_GL: {   /* every window's own is left to SDL, which shows what the guest composites */
        Win *w = win_by_id((uint32_t)q->a);
        SDL_SysWMinfo i; SDL_VERSION(&i.version);
        if (!w || !w->sw || !SDL_GetWindowWMInfo(w->sw, &i) || i.subsystem != SDL_SYSWM_X11) return 0;
        Display *d = i.info.x11.display;
        if (!q->b) {
            if (w->gl_content && w->gl_shown) { XUnmapWindow(d, w->gl_content); XSync(d, False); w->gl_shown = false; }
            return (A)w->gl_content;
        }
        if (!w->gl_content) {
            XSetWindowAttributes a{}; a.background_pixmap = None;
            w->gl_content = XCreateWindow(d, i.info.x11.window, 0, w->mb, 1, 1, 0, CopyFromParent, InputOutput, CopyFromParent, CWBackPixmap, &a);
            no_input(d, w->gl_content);
        }
        place_content(w);
        if (!w->gl_shown) { XMapWindow(d, w->gl_content); w->gl_shown = true; }
        XSync(d, False);
        return (A)w->gl_content;
    }
    case UI_CURSOR:
        if (q->a == 0) { SDL_ShowCursor(SDL_DISABLE); return 0; }
        if (q->a == 1) { SDL_ShowCursor(SDL_ENABLE); return 0; }
        if (q->a == 2) { SDL_WarpMouseGlobal((int)q->b, (int)q->c); return 0; }
        if (q->a == 3) { g_relative = q->b == 0; SDL_SetRelativeMouseMode(g_relative ? SDL_TRUE : SDL_FALSE); return 0; }
        return -1;
    case UI_MOUSE_POS: { int x, y; Uint32 b = SDL_GetGlobalMouseState(&x, &y); ((int32_t *)q->a)[0] = x; ((int32_t *)q->a)[1] = y;
                         return (b & SDL_BUTTON_LMASK ? 1 : 0) | (b & SDL_BUTTON_RMASK ? 2 : 0) | (b & SDL_BUTTON_MMASK ? 4 : 0); }
    case UI_INJECT: { Win *w = win_by_id((uint32_t)q->a); return w && w->sw ? inject(w, (unsigned)q->b, (uint64_t)q->c, (uint64_t)q->d) : -1; }
    case UI_FILE_DIALOG: return file_dialog((const MwFileDialog *)q->a);
    case UI_POPUP_MENU: return popup_menu(win_by_id((uint32_t)q->a), (int)q->b, (int)q->c, (const MwMenuItem *)q->d, q->e);
    case UI_STATUS_ITEM: {   /* kept for the guest and the tests, and shown in the tray */
        int id = (int)q->a;
        {
            std::lock_guard<std::mutex> l(g_tray_mu);
            if (!q->b) { if (!g_trays.erase(id)) return 0; g_tray_menus.erase(id); }
            else {
                Tray &t = g_trays[id];
                const MwImage *img = (const MwImage *)q->c;
                if (img && img->w && img->h) { t.w = img->w; t.h = img->h; t.px.assign((const uint32_t *)img->pixels, (const uint32_t *)img->pixels + (size_t)img->w * img->h); }
                if (q->d) t.tip = (const char *)q->d;
            }
        }
        tray_update(id);
        return 1;
    }
    case UI_TEST: {   /* 4: click status item b with button c, 5: its icon into MwImage *c; 11: screen b's scale is c */
        if (q->a == 11) {
            if (q->c) g_dpi_test[(int)q->b] = (int)q->c; else g_dpi_test.erase((int)q->b);
            std::vector<Win *> ws; { std::lock_guard<std::mutex> l(g_wmu); ws = g_wins; }
            for (Win *w : ws) check_dpi(w);
            return 1;
        }
        std::lock_guard<std::mutex> l(g_tray_mu);
        auto it = g_trays.find((int)q->b);
        if (it == g_trays.end()) return 0;
        if (q->a == 4) { MwEvent e{}; e.type = UI_EV_STATUS; e.a = (uint32_t)q->b; e.button = (uint32_t)q->c; e.x = 0; e.y = 0; e.dx = 24; e.dy = 24; push(e); }
        else { MwImage *o = (MwImage *)q->c; o->w = it->second.w; o->h = it->second.h; o->pixels = malloc(it->second.px.size() * 4 + 1);
               memcpy(o->pixels, it->second.px.data(), it->second.px.size() * 4); }
        return 1;
    }
    case UI_PAD: {
        MwPad *p = (MwPad *)q->b; SDL_GameController *c = g_pads[q->a];
        if (!c) return 0;
        memset(p, 0, sizeof *p);
        static const struct { SDL_GameControllerButton b; uint32_t m; } map[] = {
            {SDL_CONTROLLER_BUTTON_A, UI_PAD_A}, {SDL_CONTROLLER_BUTTON_B, UI_PAD_B}, {SDL_CONTROLLER_BUTTON_X, UI_PAD_X}, {SDL_CONTROLLER_BUTTON_Y, UI_PAD_Y},
            {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, UI_PAD_LB}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, UI_PAD_RB}, {SDL_CONTROLLER_BUTTON_LEFTSTICK, UI_PAD_LS},
            {SDL_CONTROLLER_BUTTON_RIGHTSTICK, UI_PAD_RS}, {SDL_CONTROLLER_BUTTON_START, UI_PAD_MENU}, {SDL_CONTROLLER_BUTTON_BACK, UI_PAD_VIEW},
            {SDL_CONTROLLER_BUTTON_DPAD_UP, UI_PAD_UP}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, UI_PAD_DOWN}, {SDL_CONTROLLER_BUTTON_DPAD_LEFT, UI_PAD_LEFT},
            {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, UI_PAD_RIGHT}, {SDL_CONTROLLER_BUTTON_GUIDE, UI_PAD_HOME}};
        for (auto &m : map) if (SDL_GameControllerGetButton(c, m.b)) p->buttons |= m.m;
        auto ax = [&](SDL_GameControllerAxis a, bool flip) { float v = SDL_GameControllerGetAxis(c, a) / 32767.0f; if (v > -0.24f && v < 0.24f) v = 0; v = v < -1 ? -1 : v > 1 ? 1 : v; return flip ? -v : v; };
        p->lx = ax(SDL_CONTROLLER_AXIS_LEFTX, false); p->ly = ax(SDL_CONTROLLER_AXIS_LEFTY, true);
        p->rx = ax(SDL_CONTROLLER_AXIS_RIGHTX, false); p->ry = ax(SDL_CONTROLLER_AXIS_RIGHTY, true);
        p->lt = ax(SDL_CONTROLLER_AXIS_TRIGGERLEFT, false); p->rt = ax(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, false);
        snprintf(p->name, sizeof p->name, "%s", SDL_GameControllerName(c) ? SDL_GameControllerName(c) : "Controller");
        p->has_rumble = SDL_GameControllerHasRumble(c);
        return 1;
    }
    case UI_RUMBLE: return g_pads[q->a] ? SDL_GameControllerRumble(g_pads[q->a], (Uint16)q->b, (Uint16)q->c, 1000) : -1;
    case UI_CLIPBOARD:
        if (q->a == 0) { char *t = SDL_GetClipboardText(); A r = t ? (A)dup_str(t) : 0; SDL_free(t); return r; }
        SDL_SetClipboardText(q->b ? (const char *)q->b : "");
        return 0;
    case UI_PRESENT: {
        Win *w = win_by_id((uint32_t)q->a);
        if (!w || !w->sw) return -1;
        if (w->gl_shown) { Req hide{UI_PRIV_GL, q->a, 0, 0, 0, 0, 0, false}; ui_thread_op(&hide); }   /* OpenGL frames no longer cover it */
        redraw(w);
        return 0;
    }
    }
    return -1;
}

/* ======================================================================= audio (SDL), a null sink without a device */
struct Stream {
    SDL_AudioDeviceID dev = 0;
    int channels = 2, rate = 48000; uint32_t buf_frames = 0;
    bool null_sink = true, started = false;
    uint64_t null_t0 = 0, null_written = 0;
    std::mutex mu;
};
static std::mutex g_amu;
static std::vector<Stream *> g_streams;
static A audio_open(A rate, A channels) {
    Stream *s = new Stream; s->rate = (int)rate; s->channels = (int)channels; s->buf_frames = (uint32_t)(rate / 25);   /* 40 ms */
    if (!getenv("SCION_AUDIO_NULL")) {
        static std::once_flag once; static bool ok;
        std::call_once(once, [] { ok = SDL_InitSubSystem(SDL_INIT_AUDIO) == 0; });
        SDL_AudioSpec want{}, got{};
        want.freq = (int)rate; want.format = AUDIO_F32SYS; want.channels = (Uint8)channels; want.samples = 512;
        if (ok && (s->dev = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0))) s->null_sink = false;
    }
    if (s->null_sink) TRACE("audio: no device, output discarded\n");
    std::lock_guard<std::mutex> l(g_amu);
    g_streams.push_back(s);
    return (A)g_streams.size();
}
static Stream *stream(A id) { std::lock_guard<std::mutex> l(g_amu); return id > 0 && id <= (A)g_streams.size() ? g_streams[id - 1] : nullptr; }
static uint64_t queued(Stream *s) {
    if (!s->null_sink) return SDL_GetQueuedAudioSize(s->dev) / (4 * (uint32_t)s->channels);
    if (!s->started) return s->null_written;
    uint64_t played = (now_ns() - s->null_t0) * (uint64_t)s->rate / 1000000000ull;
    return s->null_written > played ? s->null_written - played : 0;
}
static A audio_write(A id, const float *data, A frames) {
    Stream *s = stream(id);
    if (!s) return -1;
    A done = 0;
    while (done < frames) {
        std::unique_lock<std::mutex> l(s->mu);
        uint64_t q = queued(s);
        if (q >= s->buf_frames) {
            if (!s->started) return done;   /* nothing drains a stopped stream */
            l.unlock(); struct timespec t = {0, 2000000}; nanosleep(&t, nullptr); continue;
        }
        A n = std::min<A>(frames - done, (A)(s->buf_frames - q));
        if (s->null_sink) { if (s->started && !q) { s->null_t0 = now_ns(); s->null_written = 0; } s->null_written += (uint64_t)n; }
        else SDL_QueueAudio(s->dev, data + done * s->channels, (Uint32)(n * 4 * s->channels));
        done += n;
    }
    return done;
}
static A audio_ctl(A id, A op) {
    Stream *s = stream(id);
    if (!s) return -1;
    std::lock_guard<std::mutex> l(s->mu);
    switch (op) {
    case 0: if (!s->started) { if (s->null_sink) s->null_t0 = now_ns(); else SDL_PauseAudioDevice(s->dev, 0); s->started = true; } return 0;
    case 1: if (s->started && !s->null_sink) SDL_PauseAudioDevice(s->dev, 1); s->started = false;
            if (s->null_sink) s->null_written = 0; else SDL_ClearQueuedAudio(s->dev);
            return 0;
    case 2: if (!s->null_sink) SDL_CloseAudioDevice(s->dev); s->dev = 0; s->null_sink = true; s->started = false; s->null_written = 0; return 0;
    case 3: return (A)queued(s);
    case 4: return s->rate;
    case 5: return s->null_sink;
    }
    return -1;
}

/* ======================================================================= text (FreeType + fontconfig) */
static std::mutex g_tmu;
static FT_Library g_ft;
static FontRegistry g_fonts;
/* a font file: fontconfig takes it for this process; its faces are then known by their names */
static A font_add(const char *path, char *out, size_t cap) {
    std::lock_guard<std::mutex> l(g_tmu);
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    std::vector<uint8_t> data(64 << 20);
    size_t got = fread(data.data(), 1, data.size(), fp);
    fclose(fp);
    std::vector<FontFace> faces = sfnt_faces(data.data(), got);
    if (faces.empty() || !FcConfigAppFontAddFile(nullptr, (const FcChar8 *)path)) return -1;
    std::string names;
    for (auto &f : faces) { g_fonts.add(f); names += f.postscript + "\n"; }
    if (out && cap) { size_t n = std::min(names.size(), cap - 1); memcpy(out, names.data(), n); out[n] = 0; }
    return (A)faces.size();
}
/* the font a name stands for: one the app registered, else the families it may name ("ArialMT" -> Arial), in front of a
 * generic family of the same kind, for fontconfig to choose from (its aliases map Helvetica, Times... to look-alikes) */
static FT_Face text_face(const char *name, int px, int weight, bool italic, bool mono) {
    static std::map<std::string, FT_Face> cache;
    std::string n = name ? name : "";
    auto has = [&](const char *k) { return n.find(k) != std::string::npos; };
    const char *generic = mono || has("Mono") || has("Menlo") || has("Courier") || has("Monaco") ? "monospace"
                        : has("Times") || has("Georgia") || has("Serif") ? "serif" : "sans-serif";
    if (has("Bold") && weight < 700) weight = 700;
    if (has("Semibold") && weight < 600) weight = 600;
    if (has("Italic") || has("Oblique")) italic = true;
    std::vector<std::string> families;
    FontFace reg;
    if (g_fonts.find(n, reg)) { families.push_back(reg.family); weight = reg.weight == 400 ? weight : reg.weight; italic = italic || reg.italic; }
    else families = font_candidates(n, weight, italic);
    std::string key = n + "/" + generic + "/" + std::to_string(weight) + (italic ? "/i" : "");
    FT_Face f = cache.count(key) ? cache[key] : nullptr;
    if (!f) {
        if (!g_ft && FT_Init_FreeType(&g_ft)) return nullptr;
        FcPattern *p = FcPatternCreate();
        for (auto &fam : families) FcPatternAddString(p, FC_FAMILY, (const FcChar8 *)fam.c_str());
        FcPatternAddString(p, FC_FAMILY, (const FcChar8 *)generic);
        FcPatternAddInteger(p, FC_WEIGHT, FcWeightFromOpenType(weight));
        FcPatternAddInteger(p, FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
        FcConfigSubstitute(nullptr, p, FcMatchPattern); FcDefaultSubstitute(p);
        FcResult r; FcPattern *m = FcFontMatch(nullptr, p, &r);
        FcChar8 *file = nullptr; int index = 0;
        if (m && FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch) {
            FcPatternGetInteger(m, FC_INDEX, 0, &index);
            if (FT_New_Face(g_ft, (const char *)file, index, &f)) f = nullptr;
        }
        if (m) FcPatternDestroy(m);
        FcPatternDestroy(p);
        if (!f) return nullptr;
        cache[key] = f;
    }
    FT_Set_Pixel_Sizes(f, 0, (FT_UInt)px);
    return f;
}
static uint32_t next_cp(const unsigned char *&s) {
    uint32_t c = *s++;
    if (c < 0x80) return c;
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1; c &= 0x3F >> n;
    while (n-- && (*s & 0xC0) == 0x80) c = c << 6 | (*s++ & 0x3F);
    return c;
}
/* f, or if it has no glyph for c another installed font that does (arrows, symbols, other scripts), at the same size.
 * ponytail: outline fonts only, so no color emoji */
static FT_Face glyph_face(FT_Face f, uint32_t c, int px) {
    if (FT_Get_Char_Index(f, c)) return f;
    static std::map<uint32_t, FT_Face> cache;
    static std::map<std::string, FT_Face> files;
    auto known = cache.find(c);
    FT_Face o = known == cache.end() ? nullptr : known->second;
    if (known == cache.end()) {
        FcPattern *p = FcPatternCreate(); FcCharSet *cs = FcCharSetCreate();
        FcCharSetAddChar(cs, c); FcPatternAddCharSet(p, FC_CHARSET, cs);
        FcPatternAddString(p, FC_FAMILY, (const FcChar8 *)"sans-serif");
        FcPatternAddBool(p, FC_SCALABLE, FcTrue); FcPatternAddBool(p, FC_COLOR, FcFalse);
        FcConfigSubstitute(nullptr, p, FcMatchPattern); FcDefaultSubstitute(p);
        FcResult r; FcPattern *m = FcFontMatch(nullptr, p, &r);
        FcChar8 *file = nullptr; int index = 0;
        if (m && FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch) {
            FcPatternGetInteger(m, FC_INDEX, 0, &index);
            std::string key = std::string((const char *)file) + ":" + std::to_string(index);
            if (!files.count(key) && FT_New_Face(g_ft, (const char *)file, index, &files[key])) files[key] = nullptr;
            o = files[key];
            if (o && (!FT_IS_SCALABLE(o) || !FT_Get_Char_Index(o, c))) o = nullptr;
        }
        if (m) FcPatternDestroy(m);
        FcCharSetDestroy(cs); FcPatternDestroy(p);
        cache[c] = o;
    }
    if (!o) return f;
    FT_Set_Pixel_Sizes(o, 0, (FT_UInt)px);
    return o;
}
static A text_op(MwText *t) {
    std::lock_guard<std::mutex> l(g_tmu);
    int px = std::max(1, (int)(t->size + 0.5f));
    FT_Face f = text_face(t->font, px, t->weight ? (int)t->weight : 400, t->flags & UI_TEXT_ITALIC, t->flags & UI_TEXT_MONO);
    if (!f) return 0;
    int asc = (int)(f->size->metrics.ascender >> 6), desc = (int)(-f->size->metrics.descender >> 6);
    long width = 0;   /* 26.6 */
    for (const unsigned char *s = (const unsigned char *)t->text; s && *s;) {
        uint32_t cp = next_cp(s);
        FT_Face g = glyph_face(f, cp, px);
        if (!FT_Load_Char(g, cp, FT_LOAD_DEFAULT)) width += g->glyph->advance.x;
    }
    t->width = (float)width / 64; t->ascent = (float)asc; t->descent = (float)desc;
    t->pad = (uint32_t)(px / 4 + 2);
    t->w = (uint32_t)((width + 63) >> 6) + 2 * t->pad; t->h = (uint32_t)(asc + desc);
    if (t->mask && t->w && t->h) {
        memset(t->mask, 0, (size_t)t->w * t->h);
        long pen = (long)t->pad << 6;
        for (const unsigned char *s = (const unsigned char *)t->text; *s;) {
            uint32_t cp = next_cp(s);
            FT_Face g = glyph_face(f, cp, px);
            if (FT_Load_Char(g, cp, FT_LOAD_RENDER)) continue;
            FT_Bitmap &b = g->glyph->bitmap;
            int x0 = (int)(pen >> 6) + g->glyph->bitmap_left, y0 = asc - g->glyph->bitmap_top;
            for (unsigned r = 0; r < b.rows; r++) for (unsigned c = 0; c < b.width; c++) {
                int x = x0 + (int)c, y = y0 + (int)r;
                if (x < 0 || y < 0 || x >= (int)t->w || y >= (int)t->h) continue;
                uint8_t v = b.buffer[r * b.pitch + c], &d = t->mask[(size_t)y * t->w + x];
                if (v > d) d = v;
            }
            pen += g->glyph->advance.x;
        }
    }
    return 1;
}

/* ======================================================================= menus, drawn by Scion
 * The main menu is a bar at the top of every titled window, as on Windows: the window is MB_H taller than its content
 * and the guest never sees the bar (events, sizes and frames are shifted by Win::mb). Windows with a Metal layer have
 * the layer in a child X window under the bar.
 * Menus open in override-redirect X windows on a connection of their own, in a modal loop on the UI thread with the
 * pointer and keyboard grabbed, as TrackPopupMenu does on Windows. Key equivalents are the guest's (menu.m). */
/* sizes at 1x, scaled to the screen with px() */
#define MB_H px(24)
#define ROW_H px(22)
#define SEP_H px(9)
#define MENU_PX px(13)
struct MItem { int id, level; uint32_t flags, mods; std::string title, key; };
static std::vector<MItem> g_mbar;   /* the main menu, UI thread */
static std::mutex g_mstate_mu; static std::condition_variable g_mstate_cv;
static std::vector<std::pair<int, uint32_t>> g_mstate; static bool g_mstate_new;   /* UI_MENU_STATE answers */
static std::mutex g_geom_mu; static std::map<int, SDL_Rect> g_geom;   /* tests: where each item shows (screen pixels) */
static int g_geom_base;   /* added to the ids of an open context menu's items (UI_TEST 8), not to the bar's */

static std::vector<MItem> menu_items(const MwMenuItem *it, A n) {
    std::vector<MItem> v;
    for (A i = 0; i < n; i++) v.push_back({it[i].id, it[i].level < 0 ? 0 : it[i].level, it[i].flags, it[i].key_modifiers, it[i].title ? it[i].title : "", it[i].key ? it[i].key : ""});
    return v;
}
static std::string key_label(const MItem &m) {   /* as on Windows: Command shortcuts answer to Ctrl */
    if (m.key.empty()) return "";
    std::string s;
    if (m.mods & UI_MOD_COMMAND) s += "Ctrl+";
    if (m.mods & UI_MOD_CONTROL) s += "Super+";
    if (m.mods & UI_MOD_OPTION) s += "Alt+";
    if (m.mods & UI_MOD_SHIFT) s += "Shift+";
    const unsigned char *p = (const unsigned char *)m.key.c_str();
    uint32_t c = next_cp(p);
    static const struct { uint32_t c; const char *n; } named[] = {{'\r', "Enter"}, {'\t', "Tab"}, {' ', "Space"}, {0x1B, "Esc"}, {8, "Backspace"},
        {0x7F, "Backspace"}, {0xF728, "Delete"}, {0xF700, "Up"}, {0xF701, "Down"}, {0xF702, "Left"}, {0xF703, "Right"}, {0xF729, "Home"},
        {0xF72B, "End"}, {0xF72C, "PgUp"}, {0xF72D, "PgDn"}};
    for (auto &k : named) if (k.c == c) return s + k.n;
    if (c >= 0xF704 && c <= 0xF726) return s + "F" + std::to_string(c - 0xF703);
    if (c >= 'a' && c <= 'z') c -= 32;
    char u[8]; put_utf8(c, u);
    return s + u;
}

/* drawing: premultiplied BGRA (0xAARRGGBB), text through FreeType */
struct Canvas {
    int w, h; std::vector<uint32_t> px;
    Canvas(int w_, int h_, uint32_t c) : w(w_), h(h_), px((size_t)w_ * h_, c) {}
    void fill(int x, int y, int fw, int fh, uint32_t c) {
        for (int j = std::max(0, y); j < std::min(h, y + fh); j++) for (int i = std::max(0, x); i < std::min(w, x + fw); i++) px[(size_t)j * w + i] = c;
    }
    void blend(int x, int y, uint32_t c, int a) {
        if (x < 0 || y < 0 || x >= w || y >= h || !a) return;
        uint32_t &d = px[(size_t)y * w + x], r = 0xFF000000;
        for (int s = 0; s < 24; s += 8) r |= (uint32_t)((((c >> s) & 0xFF) * a + ((d >> s) & 0xFF) * (255 - a)) / 255) << s;
        d = r;
    }
};
/* draws s left-aligned at x, centered in the band top..top+bh (c may be null: measures); returns the width */
static int menu_text(Canvas *c, int x, int top, int bh, const std::string &s, uint32_t color, bool bold) {
    std::lock_guard<std::mutex> l(g_tmu);
    FT_Face f = text_face("", MENU_PX, bold ? 700 : 400, false, false);
    if (!f) return (int)s.size() * 7;
    int asc = (int)(f->size->metrics.ascender >> 6), desc = (int)(-f->size->metrics.descender >> 6), base = top + (bh + asc - desc) / 2;
    long pen = (long)x << 6;
    for (const unsigned char *p = (const unsigned char *)s.c_str(); *p;) {
        uint32_t cp = next_cp(p);
        FT_Face g = glyph_face(f, cp, MENU_PX);
        if (FT_Load_Char(g, cp, c ? FT_LOAD_RENDER : FT_LOAD_DEFAULT)) continue;
        if (c) {
            FT_Bitmap &b = g->glyph->bitmap;
            int x0 = (int)(pen >> 6) + g->glyph->bitmap_left, y0 = base - g->glyph->bitmap_top;
            for (unsigned r = 0; r < b.rows; r++) for (unsigned k = 0; k < b.width; k++) c->blend(x0 + (int)k, y0 + (int)r, color, b.buffer[r * b.pitch + k]);
        }
        pen += g->glyph->advance.x;
    }
    return (int)((pen + 63) >> 6) - x;
}
enum : uint32_t { M_BG = 0xFFF5F5F5, M_BAR = 0xFFEDEDED, M_LINE = 0xFFC8C8C8, M_SEL = 0xFF3D7BD6, M_TEXT = 0xFF1E1E1E, M_DIS = 0xFF9A9A9A, M_WHITE = 0xFFFFFFFF };

/* ---------------------------------------------------------------- the bar */
static std::vector<int> menu_children(const std::vector<MItem> &it, int parent) {   /* parent -1: the level-0 rows */
    std::vector<int> r;
    int level = parent < 0 ? 0 : it[parent].level + 1;
    for (int i = parent + 1; i < (int)it.size() && (parent < 0 || it[i].level > it[parent].level); i++) if (it[i].level == level) r.push_back(i);
    return r;
}
static void bar_layout(Win *w) {   /* the titles' x and width, in client pixels */
    PxScale sc(w->dpi);
    w->bar_top = menu_children(g_mbar, -1); w->bar_x.clear(); w->bar_w.clear();
    int x = px(6);
    for (size_t k = 0; k < w->bar_top.size(); k++) {
        int tw = menu_text(nullptr, 0, 0, 0, g_mbar[w->bar_top[k]].title, 0, k == 0) + px(18);
        w->bar_x.push_back(x); w->bar_w.push_back(tw); x += tw;
    }
}
static void draw_bar(Win *w, SDL_Surface *s) {   /* UI thread */
    PxScale sc(w->dpi);
    bar_layout(w);
    Canvas c(s->w, w->mb, M_BAR);
    c.fill(0, w->mb - 1, c.w, 1, M_LINE);
    int wx = 0, wy = 0; SDL_GetWindowPosition(w->sw, &wx, &wy);
    std::lock_guard<std::mutex> l(g_geom_mu);
    for (size_t k = 0; k < w->bar_top.size(); k++) {
        bool open = (int)k == w->bar_open, hot = (int)k == w->bar_hot;
        if (open || hot) c.fill(w->bar_x[k], px(2), w->bar_w[k], w->mb - px(4), open ? M_SEL : M_LINE);
        menu_text(&c, w->bar_x[k] + px(9), 0, w->mb, g_mbar[w->bar_top[k]].title, open ? M_WHITE : M_TEXT, k == 0);
        g_geom[g_mbar[w->bar_top[k]].id] = SDL_Rect{wx + w->bar_x[k], wy, w->bar_w[k], w->mb};
    }
    SDL_Surface *src = SDL_CreateRGBSurfaceWithFormatFrom(c.px.data(), c.w, c.h, 32, c.w * 4, SDL_PIXELFORMAT_ARGB8888);
    if (src) { SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE); SDL_BlitSurface(src, nullptr, s, nullptr); SDL_FreeSurface(src); }
}
static int bar_hit(Win *w, int x) {
    for (size_t k = 0; k < w->bar_x.size(); k++) if (x >= w->bar_x[k] && x < w->bar_x[k] + w->bar_w[k]) return (int)k;
    return -1;
}
/* the guest validates the items before a menu opens (validateMenuItem:): ask and wait a little, as on Windows */
static void ask_state(Win *w) {
    { std::lock_guard<std::mutex> l(g_mstate_mu); g_mstate_new = false; }
    push(ev(w, UI_EV_MENU_OPEN));
    std::unique_lock<std::mutex> l(g_mstate_mu);
    if (!g_mstate_cv.wait_for(l, std::chrono::milliseconds(150), [] { return g_mstate_new; })) return;
    for (auto &[id, fl] : g_mstate) for (MItem &m : g_mbar) if (m.id == id) m.flags = (m.flags & ~(UI_MI_DISABLED | UI_MI_CHECKED)) | (fl & (UI_MI_DISABLED | UI_MI_CHECKED));
}

/* ---------------------------------------------------------------- open menus */
static Display *menu_dpy() { static Display *d = XOpenDisplay(nullptr); return d; }
struct Pop { Window xw = 0; int x = 0, y = 0, w = 0, h = 0, hot = -1; std::vector<int> rows, ry; };
static bool selectable(const MItem &m) { return !(m.flags & (UI_MI_SEPARATOR | UI_MI_DISABLED)); }
static int row_h(const MItem &m) { return m.flags & UI_MI_SEPARATOR ? SEP_H : ROW_H; }
static void pop_layout(Pop &p, const std::vector<MItem> &it) {
    int tw = 0, kw = 0, y = px(4);
    p.ry.clear();
    for (int r : p.rows) {
        p.ry.push_back(y); y += row_h(it[r]);
        if (it[r].flags & UI_MI_SEPARATOR) continue;
        tw = std::max(tw, menu_text(nullptr, 0, 0, 0, it[r].title, 0, false));
        kw = std::max(kw, menu_text(nullptr, 0, 0, 0, key_label(it[r]), 0, false));
    }
    p.w = std::max(px(160), px(26) + tw + (kw ? px(32) + kw : 0) + px(26)); p.h = y + px(4);
}
static void pop_paint(Pop &p, const std::vector<MItem> &it) {
    Canvas c(p.w, p.h, M_LINE);
    c.fill(1, 1, p.w - 2, p.h - 2, M_BG);
    for (size_t i = 0; i < p.rows.size(); i++) {
        const MItem &m = it[p.rows[i]]; int y = p.ry[i];
        if (m.flags & UI_MI_SEPARATOR) { c.fill(px(8), y + SEP_H / 2, p.w - px(16), px(1), M_LINE); continue; }
        bool hot = (int)i == p.hot && selectable(m);
        uint32_t col = m.flags & UI_MI_DISABLED ? M_DIS : hot ? M_WHITE : M_TEXT;
        if (hot) c.fill(px(4), y, p.w - px(8), ROW_H, M_SEL);
        if (m.flags & UI_MI_CHECKED)   /* a check mark: two strokes */
            for (int k = 0; k < px(9); k++) { int cx = px(9) + k, cy = k < px(3) ? y + px(11) + k : y + px(13) - (k - px(3)); c.fill(cx, cy, 1, px(2), col); }
        menu_text(&c, px(26), y, ROW_H, m.title, col, false);
        std::string kl = key_label(m);
        if (!kl.empty()) menu_text(&c, p.w - px(14) - menu_text(nullptr, 0, 0, 0, kl, 0, false), y, ROW_H, kl, m.flags & UI_MI_DISABLED ? M_DIS : hot ? M_WHITE : M_DIS, false);
        if (m.flags & UI_MI_SUBMENU) for (int k = 0; k < px(5); k++) c.fill(p.w - px(14) + k, y + px(6) + k, 1, px(10) - 2 * k, col);
    }
    Display *d = menu_dpy(); int sc = DefaultScreen(d);
    if (XImage *im = XCreateImage(d, DefaultVisual(d, sc), (unsigned)DefaultDepth(d, sc), ZPixmap, 0, (char *)c.px.data(), (unsigned)c.w, (unsigned)c.h, 32, c.w * 4)) {
        XPutImage(d, p.xw, DefaultGC(d, sc), im, 0, 0, 0, 0, (unsigned)c.w, (unsigned)c.h);
        im->data = nullptr; XDestroyImage(im);
    }
    std::lock_guard<std::mutex> l(g_geom_mu);
    for (size_t i = 0; i < p.rows.size(); i++) g_geom[g_geom_base + it[p.rows[i]].id] = SDL_Rect{p.x, p.y + p.ry[i], p.w, row_h(it[p.rows[i]])};
}
/* a menu's window at x, y (screen pixels; moved to stay on the screen; alt_x: where it goes when it does not fit on
 * the right, for submenus) */
static void pop_open(Pop &p, const std::vector<MItem> &it, int x, int y, int alt_x) {
    Display *d = menu_dpy(); int sc = DefaultScreen(d), sw = DisplayWidth(d, sc), sh = DisplayHeight(d, sc);
    pop_layout(p, it);
    p.x = x + p.w > sw ? std::max(0, alt_x >= 0 ? alt_x - p.w : sw - p.w) : x;
    p.y = y + p.h > sh ? std::max(0, sh - p.h) : y;
    XSetWindowAttributes a{}; a.override_redirect = True; a.event_mask = ExposureMask; a.save_under = True;
    p.xw = XCreateWindow(d, RootWindow(d, sc), p.x, p.y, (unsigned)p.w, (unsigned)p.h, 0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect | CWEventMask | CWSaveUnder, &a);
    Atom type = XInternAtom(d, "_NET_WM_WINDOW_TYPE", False), popup = XInternAtom(d, "_NET_WM_WINDOW_TYPE_POPUP_MENU", False);
    XChangeProperty(d, p.xw, type, XA_ATOM, 32, PropModeReplace, (unsigned char *)&popup, 1);
    XMapRaised(d, p.xw);
}
static void pop_close(Pop &p, const std::vector<MItem> &it) {
    if (p.xw) XDestroyWindow(menu_dpy(), p.xw);
    p.xw = 0;
    std::lock_guard<std::mutex> l(g_geom_mu);
    for (int r : p.rows) g_geom.erase(g_geom_base + it[r].id);
}
/* The modal loop of an open menu: its first rows are `top`'s children (-1: the level-0 rows), at x, y (screen pixels).
 * In a window's bar (w with bar >= 0: the title's index) the pointer can slide to the other titles. -> the chosen id, 0 */
static int run_menu(Win *w, std::vector<MItem> &it, int bar, int x, int y) {
    Display *d = menu_dpy();
    if (!d) return 0;
    SDL_Point at{x, y};
    PxScale pxs(w ? w->dpi : screen_dpi(std::max(0, SDL_GetPointDisplayIndex(&at))));
    int sc = DefaultScreen(d), wx = 0, wy = 0;
    if (w && w->sw) SDL_GetWindowPosition(w->sw, &wx, &wy);
    g_geom_base = bar >= 0 ? 0 : 1 << 20;
    std::vector<Pop> pops(1);
    auto open_top = [&](int t) {   /* bar mode: the menu of title t */
        while (!pops.empty()) { pop_close(pops.back(), it); pops.pop_back(); }
        pops.emplace_back();
        pops[0].rows = menu_children(it, w->bar_top[(size_t)t]);
        pop_open(pops[0], it, wx + w->bar_x[(size_t)t], wy + w->mb, -1);
        w->bar_open = bar = t; w->bar_hot = -1; redraw(w);
    };
    if (bar >= 0) open_top(bar);
    else { pops[0].rows = menu_children(it, -1); pop_open(pops[0], it, x, y, -1); }
    /* the pointer and keyboard go to an invisible window of ours while the menu is open */
    XSetWindowAttributes a{}; a.override_redirect = True;
    Window grab = XCreateWindow(d, RootWindow(d, sc), -10, -10, 1, 1, 0, 0, InputOnly, CopyFromParent, CWOverrideRedirect, &a);
    XMapWindow(d, grab); XSync(d, False);
    bool grabbed = false;
    uint64_t t0 = now_ns();
    auto pop_at = [&](int rx, int ry) { for (int k = (int)pops.size() - 1; k >= 0; k--) if (rx >= pops[k].x && rx < pops[k].x + pops[k].w && ry >= pops[k].y && ry < pops[k].y + pops[k].h) return k; return -1; };
    auto row_at = [&](Pop &p, int ry) { for (size_t i = 0; i < p.rows.size(); i++) if (ry - p.y >= p.ry[i] && ry - p.y < p.ry[i] + row_h(it[p.rows[i]])) return (int)i; return -1; };
    auto title_at = [&](int rx, int ry) { return bar >= 0 && ry >= wy && ry < wy + w->mb ? bar_hit(w, rx - wx) : -1; };
    auto set_hot = [&](int k, int r) {   /* row r of menu k is under the pointer (or chosen by keys) */
        if (r >= 0 && (it[pops[k].rows[r]].flags & UI_MI_SEPARATOR)) r = -1;
        bool same = pops[k].hot == r;
        while ((int)pops.size() > k + 1 && !(same && r >= 0)) { pop_close(pops.back(), it); pops.pop_back(); }
        if (same) return;
        pops[k].hot = r; pop_paint(pops[k], it);
        if (r >= 0 && (it[pops[k].rows[r]].flags & UI_MI_SUBMENU) && selectable(it[pops[k].rows[r]])) {
            Pop c; c.rows = menu_children(it, pops[k].rows[r]);
            if (c.rows.empty()) return;
            pop_open(c, it, pops[k].x + pops[k].w - 3, pops[k].y + pops[k].ry[r] - 4, pops[k].x + 3);
            pops.push_back(c);
        }
    };
    auto step = [&](int k, int dir) {   /* the next selectable row of menu k */
        Pop &p = pops[(size_t)k]; int n = (int)p.rows.size(), r = p.hot;
        for (int i = 0; i < n; i++) { r = r < 0 ? (dir > 0 ? 0 : n - 1) : (r + dir + n) % n; if (selectable(it[p.rows[r]])) { set_hot(k, r); return; } }
    };
    int chosen = -1;
    while (chosen < 0) {
        if (!grabbed) {   /* the button that opened the menu may still hold the pointer for the window's own client */
            grabbed = XGrabPointer(d, grab, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync, GrabModeAsync, None, None, CurrentTime) == GrabSuccess;
            if (grabbed) XGrabKeyboard(d, grab, False, GrabModeAsync, GrabModeAsync, CurrentTime);
            else if (now_ns() - t0 > 5000000000ull) chosen = 0;
        }
        if (!XPending(d)) { struct pollfd pf{ConnectionNumber(d), POLLIN, 0}; poll(&pf, 1, grabbed ? 100 : 10); continue; }
        XEvent e; XNextEvent(d, &e);
        switch (e.type) {
        case Expose: for (Pop &p : pops) if (p.xw == e.xexpose.window && !e.xexpose.count) pop_paint(p, it); break;
        case MotionNotify: {
            int rx = e.xmotion.x_root, ry = e.xmotion.y_root, k = pop_at(rx, ry), t;
            if (k >= 0) set_hot(k, row_at(pops[k], ry));
            else if ((t = title_at(rx, ry)) >= 0 && t != bar) open_top(t);
            else if (pops.size() == 1 && pops[0].hot >= 0) set_hot(0, -1);
            break;
        }
        case ButtonPress: {
            int rx = e.xbutton.x_root, ry = e.xbutton.y_root, t = title_at(rx, ry);
            if (pop_at(rx, ry) >= 0) break;
            if (t >= 0 && t != bar) open_top(t);
            else chosen = 0;   /* a click outside (or on the open title) closes the menu */
            break;
        }
        case ButtonRelease: {
            int k = pop_at(e.xbutton.x_root, e.xbutton.y_root), r = k >= 0 ? row_at(pops[k], e.xbutton.y_root) : -1;
            if (r >= 0 && selectable(it[pops[k].rows[r]]) && !(it[pops[k].rows[r]].flags & UI_MI_SUBMENU)) chosen = it[pops[k].rows[r]].id;
            break;
        }
        case KeyPress: {   /* the keys work in the deepest menu with a highlighted row (a submenu shows before it is entered) */
            KeySym k = XLookupKeysym(&e.xkey, 0);
            int n = (int)pops.size(), act = n > 1 && pops.back().hot < 0 ? n - 2 : n - 1, tops = bar >= 0 ? (int)w->bar_top.size() : 0;
            Pop &p = pops[(size_t)act];
            if (k == XK_Escape) { if (n > 1) { pop_close(pops.back(), it); pops.pop_back(); } else chosen = 0; }
            else if (k == XK_Up || k == XK_Down) step(act, k == XK_Down ? 1 : -1);
            else if (k == XK_Right) { if (act < n - 1) step(n - 1, 1); else if (bar >= 0) open_top((bar + 1) % tops); }
            else if (k == XK_Left) {
                if (act > 0) { while ((int)pops.size() > act) { pop_close(pops.back(), it); pops.pop_back(); } }
                else if (bar >= 0) open_top((bar + tops - 1) % tops);
            }
            else if ((k == XK_Return || k == XK_KP_Enter || k == XK_space) && p.hot >= 0 && selectable(it[p.rows[p.hot]])) {
                if (it[p.rows[p.hot]].flags & UI_MI_SUBMENU) step(n - 1, 1); else chosen = it[p.rows[p.hot]].id;
            }
            break;
        }
        }
    }
    if (grabbed) { XUngrabKeyboard(d, CurrentTime); XUngrabPointer(d, CurrentTime); }
    while (!pops.empty()) { pop_close(pops.back(), it); pops.pop_back(); }
    XDestroyWindow(d, grab); XSync(d, False);
    if (w && bar >= 0) { w->bar_open = -1; redraw(w); }
    return chosen;
}

/* ---------------------------------------------------------------- windows with a bar, the hostcall's menu ops */
static int want_mb(Win *w) {
    PxScale sc(w->dpi);
    return !g_mbar.empty() && (w->style & UI_STYLE_TITLED) && !(w->style & UI_STYLE_NOMENU) && !w->fullscreen ? MB_H : 0;
}
static void apply_limits(Win *w) {
    SDL_SetWindowMinimumSize(w->sw, w->minw, w->minh + (w->minh ? w->mb : 0));
    SDL_SetWindowMaximumSize(w->sw, w->maxw ? w->maxw : 16384, w->maxh ? w->maxh + w->mb : 16384);
}
/* the bar comes or goes; resize: the window grows or shrinks by it, the content staying where it is */
static void set_mb(Win *w, bool resize) {
    int want = want_mb(w), d = want - w->mb;
    if (!d || !w->sw) { w->mb = want; return; }
    int x, y, cw, ch;
    SDL_GetWindowPosition(w->sw, &x, &y); SDL_GetWindowSize(w->sw, &cw, &ch);
    w->mb = want;
    if (resize) { apply_limits(w); SDL_SetWindowSize(w->sw, cw, ch + d); SDL_SetWindowPosition(w->sw, x, reachable_top(w->style, x, y - d, cw)); }
    place_content(w);
    redraw(w);
}
/* the scale of the window's screen changed (it moved to another, or the screen's changed): it keeps its size in points */
static void check_dpi(Win *w) {
    if (!w->sw) return;
    int dpi = screen_dpi(std::max(0, SDL_GetWindowDisplayIndex(w->sw))), old = w->dpi;
    if (dpi == old) return;
    int cw, ch; SDL_GetWindowSize(w->sw, &cw, &ch); ch -= w->mb;
    w->dpi = dpi;
    for (int *v : {&w->minw, &w->minh, &w->maxw, &w->maxh}) *v = *v * dpi / old;
    w->mb = want_mb(w);
    apply_limits(w);
    SDL_SetWindowSize(w->sw, cw * dpi / old, ch * dpi / old + w->mb);
    place_content(w);
    MwEvent e = ev(w, UI_EV_DPI); e.a = (uint32_t)dpi; push(e);
    redraw(w);
}
static void place_content(Win *w) {   /* the child windows of a Metal layer and of OpenGL frames: the whole content, under the bar */
    if ((!w->content && !w->gl_content) || !w->sw) return;
    SDL_SysWMinfo i; SDL_VERSION(&i.version);
    if (!SDL_GetWindowWMInfo(w->sw, &i) || i.subsystem != SDL_SYSWM_X11) return;
    int cw = 1, ch = 1; SDL_GetWindowSize(w->sw, &cw, &ch);
    cw = std::max(1, cw); ch = std::max(1, ch - w->mb);
    for (unsigned long c : {w->content, w->gl_content}) if (c) XMoveResizeWindow(i.info.x11.display, c, 0, w->mb, (unsigned)cw, (unsigned)ch);
    w->gl_w = cw; w->gl_h = ch;
    XFlush(i.info.x11.display);
}
static A menu_set(const MwMenuItem *items, A n) {   /* UI_MENU: the bar of every window */
    g_mbar = menu_items(items, n);
    { std::lock_guard<std::mutex> l(g_geom_mu); g_geom.clear(); }
    std::vector<Win *> ws; { std::lock_guard<std::mutex> l(g_wmu); ws = g_wins; }
    for (Win *w : ws) if (w->sw) { w->bar_hot = w->bar_open = -1; if (want_mb(w) != w->mb) set_mb(w, true); else redraw(w); }
    return 0;
}
static void bar_click(Win *w, int t) {
    ask_state(w);
    int id = run_menu(w, g_mbar, t, 0, 0);
    if (id > 0) { MwEvent e = ev(w, UI_EV_MENU); e.a = (uint32_t)id; push(e); }
}
/* UI_POPUP_MENU: at x, y in w's content (no window, or a hidden one, e.g. a status item's: at the pointer) */
static A popup_menu(Win *w, int x, int y, const MwMenuItem *items, A n) {
    {
        std::lock_guard<std::mutex> l(g_test_mu);
        if (g_test_popup >= 0) { A r = g_test_popup; g_test_popup = -1; return r; }
    }
    std::vector<MItem> it = menu_items(items, n);
    if (w && w->sw && (SDL_GetWindowFlags(w->sw) & SDL_WINDOW_SHOWN)) { int wx, wy; SDL_GetWindowPosition(w->sw, &wx, &wy); x += wx; y += wy + w->mb; }
    else if (Display *d = menu_dpy()) {
        Window r, c; int cx, cy; unsigned m;
        XQueryPointer(d, DefaultRootWindow(d), &r, &c, &x, &y, &cx, &cy, &m);
    }
    return run_menu(nullptr, it, -1, x, y);
}
/* tests: the pointer moves to x, y (screen pixels) and, with a button (1 left, 2 middle, 3 right), clicks there:
 * real X input, through the XTest extension -> 1, 0 without it */
static A fake_pointer(int x, int y, int button) {
    static void *xt = dlopen("libXtst.so.6", RTLD_NOW);
    static auto motion = xt ? (int (*)(Display *, int, int, int, unsigned long))dlsym(xt, "XTestFakeMotionEvent") : nullptr;
    static auto press = xt ? (int (*)(Display *, unsigned, Bool, unsigned long))dlsym(xt, "XTestFakeButtonEvent") : nullptr;
    static Display *d = XOpenDisplay(nullptr);
    static std::mutex mu;
    std::lock_guard<std::mutex> l(mu);
    if (!motion || !press || !d) return 0;
    motion(d, -1, x, y, 0); XSync(d, False);
    if (button > 0) { press(d, (unsigned)button, True, 0); XSync(d, False); press(d, (unsigned)button, False, 0); XSync(d, False); }
    return 1;
}

/* ======================================================================= the tray: StatusNotifierItem on D-Bus
 * Each status item is an org.kde.StatusNotifierItem object on the session bus (KDE, GNOME with the AppIndicator
 * extension, XFCE, Cinnamon...), registered with the StatusNotifierWatcher by its path, again whenever a watcher
 * appears. Clicks come back as Activate / ContextMenu calls: UI_EV_STATUS, and the guest shows its popover or runs its
 * action. An item's menu (UI_STATUS_MENU) is a com.canonical.dbusmenu object at <item>/Menu, which the desktop draws in
 * its own style: AboutToShow asks the guest to bring it up to date (waiting a moment for it), Event "clicked" reports the
 * item chosen. libgio is loaded when first needed: no tray without it or without a session bus, and the items still
 * work for the guest and the tests (a menu then opens as a context menu of ours). */
namespace gio {
typedef void *(*bus_get_t)(int, void *, void **);
static void *lib;
template<class T> using P = T;
#define GF(name, ...) static P<__VA_ARGS__> name
GF(bus_get, bus_get_t);
GF(node_new, void *(*)(const char *, void **));
GF(node_iface, void *(*)(void *, const char *));
GF(reg, unsigned (*)(void *, const char *, void *, const void *, void *, void *, void **));
GF(unreg, int (*)(void *, unsigned));
GF(emit, int (*)(void *, const char *, const char *, const char *, const char *, void *, void **));
GF(call, void *(*)(void *, const char *, const char *, const char *, const char *, void *, const void *, int, int, void *, void **));
GF(call_async, void (*)(void *, const char *, const char *, const char *, const char *, void *, const void *, int, int, void *, void *, void *));
GF(ret, void (*)(void *, void *));
GF(vnew, void *(*)(const char *, ...));
GF(vget, void (*)(void *, const char *, ...));
GF(vunref, void (*)(void *));
GF(vstring, void *(*)(const char *));
GF(vbool, void *(*)(int));
GF(vint, void *(*)(int32_t));
GF(vobj, void *(*)(const char *));
GF(vbytes, void *(*)(const char *, const void *, size_t, size_t));
GF(vchild, void *(*)(void *, size_t));
GF(vnchild, size_t (*)(void *));
GF(vgetint, int32_t (*)(void *));
GF(bnew, void *(*)(const char *));
GF(badd, void (*)(void *, void *));
GF(bend, void *(*)(void *));
GF(bunref, void (*)(void *));
GF(ctx_new, void *(*)());
GF(ctx_push, void (*)(void *));
GF(loop_new, void *(*)(void *, int));
GF(loop_run, void (*)(void *));
GF(invoke, void (*)(void *, int (*)(void *), void *));
GF(watch, unsigned (*)(void *, const char *, int, void (*)(void *, const char *, const char *, void *), void *, void *, void *));
GF(unique, const char *(*)(void *));
GF(lookup, int (*)(void *, const char *, const char *, ...));
GF(sub, unsigned (*)(void *, const char *, const char *, const char *, const char *, const char *, int, void (*)(void *, const char *, const char *, const char *, const char *, void *, void *), void *, void *));
GF(unsub, void (*)(void *, unsigned));
GF(ctx_iter, int (*)(void *, int));
GF(ctx_pop, void (*)(void *));
GF(ctx_unref, void (*)(void *));
GF(vbytestr, void *(*)(const char *));
GF(from_uri, char *(*)(const char *, char **, void **));
GF(gfree, void (*)(void *));
GF(strfreev, void (*)(char **));
GF(err_free, void (*)(void *));
#undef GF
static bool load() {
    static int ok = -1;
    if (ok >= 0) return ok;
    lib = dlopen("libgio-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return (ok = 0);
    auto f = [](const char *n) { return dlsym(lib, n); };
    bus_get = (bus_get_t)f("g_bus_get_sync"); node_new = (decltype(node_new))f("g_dbus_node_info_new_for_xml");
    node_iface = (decltype(node_iface))f("g_dbus_node_info_lookup_interface"); reg = (decltype(reg))f("g_dbus_connection_register_object");
    unreg = (decltype(unreg))f("g_dbus_connection_unregister_object"); emit = (decltype(emit))f("g_dbus_connection_emit_signal");
    call = (decltype(call))f("g_dbus_connection_call_sync"); call_async = (decltype(call_async))f("g_dbus_connection_call");
    ret = (decltype(ret))f("g_dbus_method_invocation_return_value");
    vnew = (decltype(vnew))f("g_variant_new"); vget = (decltype(vget))f("g_variant_get"); vunref = (decltype(vunref))f("g_variant_unref");
    vstring = (decltype(vstring))f("g_variant_new_string"); vbool = (decltype(vbool))f("g_variant_new_boolean");
    vint = (decltype(vint))f("g_variant_new_int32"); vobj = (decltype(vobj))f("g_variant_new_object_path");
    vbytes = (decltype(vbytes))f("g_variant_new_fixed_array"); vchild = (decltype(vchild))f("g_variant_get_child_value");
    vnchild = (decltype(vnchild))f("g_variant_n_children"); vgetint = (decltype(vgetint))f("g_variant_get_int32");
    bnew = (decltype(bnew))f("g_variant_builder_new"); badd = (decltype(badd))f("g_variant_builder_add_value");
    bend = (decltype(bend))f("g_variant_builder_end"); bunref = (decltype(bunref))f("g_variant_builder_unref");
    ctx_new = (decltype(ctx_new))f("g_main_context_new"); ctx_push = (decltype(ctx_push))f("g_main_context_push_thread_default");
    loop_new = (decltype(loop_new))f("g_main_loop_new"); loop_run = (decltype(loop_run))f("g_main_loop_run");
    invoke = (decltype(invoke))f("g_main_context_invoke"); watch = (decltype(watch))f("g_bus_watch_name_on_connection");
    unique = (decltype(unique))f("g_dbus_connection_get_unique_name"); lookup = (decltype(lookup))f("g_variant_lookup");
    sub = (decltype(sub))f("g_dbus_connection_signal_subscribe"); unsub = (decltype(unsub))f("g_dbus_connection_signal_unsubscribe");
    ctx_iter = (decltype(ctx_iter))f("g_main_context_iteration"); ctx_pop = (decltype(ctx_pop))f("g_main_context_pop_thread_default");
    ctx_unref = (decltype(ctx_unref))f("g_main_context_unref"); vbytestr = (decltype(vbytestr))f("g_variant_new_bytestring");
    from_uri = (decltype(from_uri))f("g_filename_from_uri"); gfree = (decltype(gfree))f("g_free");
    strfreev = (decltype(strfreev))f("g_strfreev"); err_free = (decltype(err_free))f("g_error_free");
    void *all[] = {(void *)bus_get, (void *)node_new, (void *)node_iface, (void *)reg, (void *)unreg, (void *)emit, (void *)call, (void *)call_async, (void *)ret,
                   (void *)vnew, (void *)vget, (void *)vunref, (void *)vstring, (void *)vbool, (void *)vint, (void *)vobj, (void *)vbytes, (void *)vchild,
                   (void *)vnchild, (void *)vgetint, (void *)bnew, (void *)badd, (void *)bend, (void *)bunref, (void *)ctx_new, (void *)ctx_push,
                   (void *)loop_new, (void *)loop_run, (void *)invoke, (void *)watch, (void *)unique, (void *)lookup,
                   (void *)sub, (void *)unsub, (void *)ctx_iter, (void *)ctx_pop, (void *)ctx_unref, (void *)vbytestr, (void *)from_uri,
                   (void *)gfree, (void *)strfreev, (void *)err_free};
    for (void *p : all) if (!p) return (ok = 0);
    return (ok = 1);
}
}   /* namespace gio */

/* org.freedesktop.portal.FileChooser: OpenFile / SaveFile return a Request object, whose Response signal carries the
 * chosen URIs. False when there is no portal (no session bus, no xdg-desktop-portal, no FileChooser backend). */
static bool portal_file_dialog(const MwFileDialog *d, const std::string &parent, std::string &out) {
    using namespace gio;
    if (getenv("SCION_NO_PORTAL") || !load()) return false;
    void *bus = bus_get(2 /* G_BUS_TYPE_SESSION */, nullptr, nullptr);
    const char *me = bus ? unique(bus) : nullptr;
    if (!me) return false;
    static std::atomic<int> seq{0};
    std::string token = "scion" + std::to_string(getpid()) + "_" + std::to_string(++seq), sender = me + 1;
    for (char &c : sender) if (c == '.') c = '_';
    std::string handle = "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;
    bool save = d->flags & UI_FD_SAVE;
    auto filter = [&]() -> void * {   /* (sa(us)): the allowed extensions, as glob patterns */
        void *b = bnew("a(us)");
        std::string t = d->types, names;
        for (size_t i = 0; i <= t.size();) {
            size_t j = t.find(';', i); if (j == std::string::npos) j = t.size();
            if (j > i) { std::string e = t.substr(i, j - i); badd(b, vnew("(us)", 0u, ("*." + e).c_str())); names += (names.empty() ? "" : ", ") + e; }
            i = j + 1;
        }
        return vnew("(s@a(us))", names.c_str(), bend(b));
    };
    void *o = bnew("a{sv}");
    badd(o, vnew("{sv}", "handle_token", vstring(token.c_str())));
    badd(o, vnew("{sv}", "modal", vbool(1)));
    if (d->button && *d->button) badd(o, vnew("{sv}", "accept_label", vstring(d->button)));
    if (!save && (d->flags & UI_FD_MULTIPLE)) badd(o, vnew("{sv}", "multiple", vbool(1)));
    if (!save && (d->flags & UI_FD_DIRS) && !(d->flags & UI_FD_FILES)) badd(o, vnew("{sv}", "directory", vbool(1)));
    if (d->types && *d->types) {
        void *fs = bnew("a(sa(us))"); badd(fs, filter());
        badd(o, vnew("{sv}", "filters", bend(fs))); badd(o, vnew("{sv}", "current_filter", filter()));
    }
    if (d->directory && *d->directory) badd(o, vnew("{sv}", "current_folder", vbytestr(d->directory)));
    if (save && d->filename && *d->filename) badd(o, vnew("{sv}", "current_name", vstring(d->filename)));
    void *params = vnew("(ss@a{sv})", parent.c_str(), d->title && *d->title ? d->title : "", bend(o));
    bunref(o);
    /* the Response arrives in this thread's own main context, subscribed before the call so it cannot be missed */
    struct R { bool done = false; uint32_t code = 2; std::vector<std::string> uris; } r;
    void *ctx = ctx_new(); ctx_push(ctx);
    unsigned id = sub(bus, "org.freedesktop.portal.Desktop", "org.freedesktop.portal.Request", "Response", handle.c_str(), nullptr, 0,
        [](void *, const char *, const char *, const char *, const char *, void *v, void *u) {
            R *r = (R *)u; void *res = nullptr;
            vget(v, "(u@a{sv})", &r->code, &res);
            char **uris = nullptr;
            if (res && lookup(res, "uris", "^as", &uris) && uris) { for (char **p = uris; *p; p++) r->uris.push_back(*p); strfreev(uris); }
            if (res) vunref(res);
            r->done = true;
        }, &r, nullptr);
    void *err = nullptr;
    void *reply = call(bus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.FileChooser",
                       save ? "SaveFile" : "OpenFile", params, nullptr, 0, -1, nullptr, &err);
    if (reply) { vunref(reply); while (!r.done) ctx_iter(ctx, 1); }
    else if (err) err_free(err);
    unsub(bus, id); ctx_pop(ctx); ctx_unref(ctx);
    if (!reply) return false;
    for (const std::string &u : r.uris) if (char *f = from_uri(u.c_str(), nullptr, nullptr)) { out += f; out += '\n'; gfree(f); }
    if (r.code != 0) out.clear();
    return true;
}

/* org.freedesktop.Notifications, which a Flatpak may talk to; false without it */
static bool dbus_notify(const std::string &app, const std::string &title, const std::string &text) {
    using namespace gio;
    if (!load()) return false;
    void *bus = bus_get(2, nullptr, nullptr);
    if (!bus) return false;
    void *err = nullptr;
    static const char *none[] = {nullptr};
    void *hints = bnew("a{sv}"), *args = vnew("(susss^as@a{sv}i)", app.c_str(), 0u, "", title.c_str(), text.c_str(), none, bend(hints), -1);
    bunref(hints);
    void *reply = call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "Notify",
                       args, nullptr, 0, 5000, nullptr, &err);
    if (reply) vunref(reply); else if (err) err_free(err);
    return reply != nullptr;
}

static const char *SNI = "org.kde.StatusNotifierItem";
static const char *SNI_XML =
    "<node><interface name='org.kde.StatusNotifierItem'>"
    "<property name='Category' type='s' access='read'/><property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/><property name='Status' type='s' access='read'/>"
    "<property name='WindowId' type='i' access='read'/><property name='IconName' type='s' access='read'/>"
    "<property name='IconPixmap' type='a(iiay)' access='read'/><property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/><property name='Menu' type='o' access='read'/>"
    "<method name='Activate'><arg name='x' type='i' direction='in'/><arg name='y' type='i' direction='in'/></method>"
    "<method name='SecondaryActivate'><arg name='x' type='i' direction='in'/><arg name='y' type='i' direction='in'/></method>"
    "<method name='ContextMenu'><arg name='x' type='i' direction='in'/><arg name='y' type='i' direction='in'/></method>"
    "<method name='Scroll'><arg name='delta' type='i' direction='in'/><arg name='orientation' type='s' direction='in'/></method>"
    "<signal name='NewIcon'/><signal name='NewToolTip'/><signal name='NewTitle'/>"
    "<signal name='NewStatus'><arg name='status' type='s'/></signal>"
    "</interface></node>";
static const char *DBUSMENU = "com.canonical.dbusmenu";
static const char *DBUSMENU_XML =
    "<node><interface name='com.canonical.dbusmenu'>"
    "<property name='Version' type='u' access='read'/><property name='TextDirection' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/><property name='IconThemePath' type='as' access='read'/>"
    "<method name='GetLayout'><arg type='i' direction='in'/><arg type='i' direction='in'/><arg type='as' direction='in'/>"
    "<arg type='u' direction='out'/><arg type='(ia{sv}av)' direction='out'/></method>"
    "<method name='GetGroupProperties'><arg type='ai' direction='in'/><arg type='as' direction='in'/><arg type='a(ia{sv})' direction='out'/></method>"
    "<method name='GetProperty'><arg type='i' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='out'/></method>"
    "<method name='Event'><arg type='i' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='in'/><arg type='u' direction='in'/></method>"
    "<method name='EventGroup'><arg type='a(isvu)' direction='in'/><arg type='ai' direction='out'/></method>"
    "<method name='AboutToShow'><arg type='i' direction='in'/><arg type='b' direction='out'/></method>"
    "<method name='AboutToShowGroup'><arg type='ai' direction='in'/><arg type='ai' direction='out'/><arg type='ai' direction='out'/></method>"
    "<signal name='ItemsPropertiesUpdated'><arg type='a(ia{sv})'/><arg type='a(ias)'/></signal>"
    "<signal name='LayoutUpdated'><arg type='u'/><arg type='i'/></signal>"
    "<signal name='ItemActivationRequested'><arg type='i'/><arg type='u'/></signal>"
    "</interface></node>";
static std::map<int, unsigned> g_tray_reg, g_menu_reg;    /* GLib thread: registration ids */
static void *g_bus, *g_gctx, *g_iface, *g_menu_iface;
static std::string tray_path(int id) { return "/org/scion/StatusItem" + std::to_string(id); }

static void *tray_pixmap(int id) {   /* a(iiay): the icon, straight ARGB in network byte order */
    using namespace gio;
    void *b = bnew("a(iiay)");
    std::lock_guard<std::mutex> l(g_tray_mu);
    auto it = g_trays.find(id);
    if (it != g_trays.end() && it->second.w && it->second.h) {
        const Tray &t = it->second;
        std::vector<uint8_t> px(t.px.size() * 4);
        for (size_t i = 0; i < t.px.size(); i++) {
            uint32_t p = t.px[i], a = p >> 24;
            auto un = [&](int s) { uint32_t c = p >> s & 0xFF; return (uint8_t)(a ? std::min<uint32_t>(255, c * 255 / a) : 0); };
            px[i * 4] = (uint8_t)a; px[i * 4 + 1] = un(16); px[i * 4 + 2] = un(8); px[i * 4 + 3] = un(0);
        }
        badd(b, vnew("(ii@ay)", (int32_t)t.w, (int32_t)t.h, vbytes("y", px.data(), px.size(), 1)));
    }
    void *v = bend(b); bunref(b);
    return v;
}
static std::string tray_tip(int id) { std::lock_guard<std::mutex> l(g_tray_mu); auto it = g_trays.find(id); return it == g_trays.end() ? "" : it->second.tip; }
static int tray_id(const char *path) { return atoi(path + strlen("/org/scion/StatusItem")); }   /* also of <item>/Menu */
static bool tray_has_menu(int id) { std::lock_guard<std::mutex> l(g_tray_mu); return g_tray_menus.count(id) != 0; }
static void tray_click(int id, int x, int y, int button) {
    if (!x && !y) if (Display *d = menu_dpy()) { Window r, c; int cx, cy; unsigned m; XQueryPointer(d, DefaultRootWindow(d), &r, &c, &x, &y, &cx, &cy, &m); }
    MwEvent e{}; e.type = UI_EV_STATUS; e.a = (uint32_t)id; e.button = (uint32_t)button;
    e.x = x - 12; e.y = y - 12; e.dx = 24; e.dy = 24;   /* the icon's rect: around the click */
    push(e);
}
static void sni_method(void *, const char *, const char *path, const char *, const char *method, void *params, void *inv, void *) {
    using namespace gio;
    int32_t x = 0, y = 0;
    if (strcmp(method, "Scroll")) vget(params, "(ii)", &x, &y);
    if (!strcmp(method, "Activate") || !strcmp(method, "SecondaryActivate")) tray_click(tray_id(path), x, y, 0);
    else if (!strcmp(method, "ContextMenu")) tray_click(tray_id(path), x, y, 1);
    ret(inv, nullptr);
}
static void *sni_property(void *, const char *, const char *path, const char *, const char *prop, void **, void *) {
    using namespace gio;
    int id = tray_id(path);
    std::string tip = tray_tip(id);
    if (!strcmp(prop, "Category")) return vstring("ApplicationStatus");
    if (!strcmp(prop, "Id")) return vstring(("scion-" + std::to_string(getpid()) + "-" + std::to_string(id)).c_str());
    if (!strcmp(prop, "Title")) return vstring(tip.empty() ? "scion" : tip.c_str());
    if (!strcmp(prop, "Status")) return vstring("Active");
    if (!strcmp(prop, "WindowId")) return vint(0);
    if (!strcmp(prop, "IconName")) return vstring("");
    if (!strcmp(prop, "IconPixmap")) return tray_pixmap(id);
    if (!strcmp(prop, "ToolTip")) return vnew("(s@a(iiay)ss)", "", vnew("a(iiay)", nullptr), tip.c_str(), "");
    if (!strcmp(prop, "ItemIsMenu")) return vbool(tray_has_menu(id));   /* as on a Mac: a click opens the menu */
    if (!strcmp(prop, "Menu")) return vobj(tray_has_menu(id) ? (tray_path(id) + "/Menu").c_str() : "/NO_DBUSMENU");
    return nullptr;
}
static const void *sni_vtable[11] = {(void *)sni_method, (void *)sni_property, nullptr};
/* the menu: item ids are the guest's, 0 is the root; items at level l + 1 after an item at level l are its submenu */
static void *dm_props(const TrayMenuItem *m) {
    using namespace gio;
    void *b = bnew("a{sv}");
    if (!m) badd(b, vnew("{sv}", "children-display", vstring("submenu")));
    else if (m->flags & UI_MI_SEPARATOR) badd(b, vnew("{sv}", "type", vstring("separator")));
    else {
        std::string label;
        for (char c : m->title) { if (c == '_') label += '_'; label += c; }   /* '_' marks a mnemonic */
        badd(b, vnew("{sv}", "label", vstring(label.c_str())));
        if (m->flags & UI_MI_DISABLED) badd(b, vnew("{sv}", "enabled", vbool(0)));
        if (m->flags & UI_MI_CHECKED) { badd(b, vnew("{sv}", "toggle-type", vstring("checkmark"))); badd(b, vnew("{sv}", "toggle-state", vint(1))); }
        if (m->flags & UI_MI_SUBMENU) badd(b, vnew("{sv}", "children-display", vstring("submenu")));
    }
    void *v = bend(b); bunref(b);
    return v;
}
static void *dm_node(const std::vector<TrayMenuItem> &v, int i /* -1: the root */, int depth) {
    using namespace gio;
    int level = i < 0 ? -1 : v[(size_t)i].level;
    void *b = bnew("av");
    if (depth) for (size_t j = (size_t)(i + 1); j < v.size() && v[j].level > level; j++)
        if (v[j].level == level + 1) badd(b, vnew("v", dm_node(v, (int)j, depth - 1)));
    void *kids = bend(b); bunref(b);
    return vnew("(i@a{sv}@av)", i < 0 ? 0 : v[(size_t)i].id, dm_props(i < 0 ? nullptr : &v[(size_t)i]), kids);
}
static int dm_index(const std::vector<TrayMenuItem> &v, int id) {
    for (size_t i = 0; i < v.size(); i++) if (v[i].id == id) return (int)i;
    return -1;
}
static void dm_event(int id, int button, int item) { MwEvent e{}; e.type = UI_EV_STATUS; e.a = (uint32_t)id; e.button = (uint32_t)button; e.b = (uint32_t)item; push(e); }
static void dm_about_to_show(int id) {   /* the guest updates the menu (menuNeedsUpdate:): waits a moment for it */
    uint32_t rev;
    { std::lock_guard<std::mutex> l(g_tray_mu); auto it = g_tray_menus.find(id); if (it == g_tray_menus.end()) return; rev = it->second.rev; }
    dm_event(id, 2, 0);
    std::unique_lock<std::mutex> l(g_tray_mu);
    g_tray_cv.wait_for(l, std::chrono::milliseconds(150), [&] { auto it = g_tray_menus.find(id); return it == g_tray_menus.end() || it->second.rev != rev; });
}
static void dm_method(void *, const char *, const char *path, const char *, const char *method, void *params, void *inv, void *) {
    using namespace gio;
    int id = tray_id(path);
    if (!strcmp(method, "AboutToShow") || !strcmp(method, "AboutToShowGroup")) {
        dm_about_to_show(id);   /* the whole menu, whichever submenu is asked for */
        ret(inv, !strcmp(method, "AboutToShow") ? vnew("(b)", 0) : vnew("(@ai@ai)", vnew("ai", nullptr), vnew("ai", nullptr)));
        return;
    }
    if (!strcmp(method, "Event") || !strcmp(method, "EventGroup")) {
        auto one = [&](void *ev) {
            int32_t item; const char *what; void *data; uint32_t ts;
            vget(ev, "(i&svu)", &item, &what, &data, &ts); vunref(data);
            if (!strcmp(what, "clicked")) dm_event(id, 3, item);
            else if (!strcmp(what, "closed") && !item) dm_event(id, 4, 0);
        };
        if (!strcmp(method, "Event")) { one(params); ret(inv, nullptr); return; }
        void *list = vchild(params, 0);
        for (size_t i = 0, n = vnchild(list); i < n; i++) { void *ev = vchild(list, i); one(ev); vunref(ev); }
        vunref(list);
        ret(inv, vnew("(@ai)", vnew("ai", nullptr)));
        return;
    }
    TrayMenu m; { std::lock_guard<std::mutex> l(g_tray_mu); auto it = g_tray_menus.find(id); if (it != g_tray_menus.end()) m = it->second; }
    if (!strcmp(method, "GetLayout")) {
        int32_t parent, depth; void *names;
        vget(params, "(ii@as)", &parent, &depth, &names); vunref(names);
        int i = parent ? dm_index(m.items, parent) : -1;
        ret(inv, vnew("(u@(ia{sv}av))", m.rev, dm_node(m.items, parent && i < 0 ? -1 : i, parent && i < 0 ? 0 : depth)));
    } else if (!strcmp(method, "GetGroupProperties")) {   /* all properties, whichever are asked for */
        void *ids = vchild(params, 0), *b = bnew("a(ia{sv})");
        for (size_t k = 0, n = vnchild(ids); k < n; k++) {
            void *e = vchild(ids, k); int32_t item = vgetint(e); vunref(e);
            int i = item ? dm_index(m.items, item) : -1;
            if (!item || i >= 0) badd(b, vnew("(i@a{sv})", item, dm_props(i < 0 ? nullptr : &m.items[(size_t)i])));
        }
        vunref(ids);
        void *v = bend(b); bunref(b);
        ret(inv, vnew("(@a(ia{sv}))", v));
    } else {   /* GetProperty: the label (the rest comes from GetLayout and GetGroupProperties) */
        int32_t item; const char *name;
        vget(params, "(i&s)", &item, &name);
        int i = dm_index(m.items, item);
        ret(inv, vnew("(v)", vstring(i >= 0 ? m.items[(size_t)i].title.c_str() : "")));
    }
}
static void *dm_property(void *, const char *, const char *, const char *, const char *prop, void **, void *) {
    using namespace gio;
    if (!strcmp(prop, "Version")) return vnew("u", 3u);
    if (!strcmp(prop, "TextDirection")) return vstring("ltr");
    if (!strcmp(prop, "Status")) return vstring("normal");
    if (!strcmp(prop, "IconThemePath")) return vnew("as", nullptr);
    return nullptr;
}
static const void *dm_vtable[11] = {(void *)dm_method, (void *)dm_property, nullptr};
/* GLib thread: export, update or withdraw item id's menu. A tray reads an item's Menu when it appears and when it says
   it changed (KDE reads all the properties again on NewIcon; ponytail: other trays may keep the old one until the
   item appears again) */
static void tray_menu_sync(int id) {
    using namespace gio;
    uint32_t rev = 0; bool has;
    { std::lock_guard<std::mutex> l(g_tray_mu); auto it = g_tray_menus.find(id); has = it != g_tray_menus.end(); if (has) rev = it->second.rev; }
    auto r = g_menu_reg.find(id);
    std::string path = tray_path(id), mpath = path + "/Menu";
    bool changed = false;
    if (has && r == g_menu_reg.end()) {
        unsigned reg_id = reg(g_bus, mpath.c_str(), g_menu_iface, dm_vtable, nullptr, nullptr, nullptr);
        if (!reg_id) return;
        g_menu_reg[id] = reg_id; changed = true;
    } else if (!has && r != g_menu_reg.end()) { unreg(g_bus, r->second); g_menu_reg.erase(r); changed = true; }
    if (has) emit(g_bus, nullptr, mpath.c_str(), DBUSMENU, "LayoutUpdated", vnew("(ui)", rev, 0), nullptr);
    if (changed && g_tray_reg.count(id)) emit(g_bus, nullptr, path.c_str(), SNI, "NewIcon", nullptr, nullptr);
}
static void tray_register_with_watcher(int id) {   /* GLib thread; no answer awaited (there may be no watcher) */
    using namespace gio;
    call_async(g_bus, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem",
               vnew("(s)", tray_path(id).c_str()), nullptr, 0, 5000, nullptr, nullptr, nullptr);
}
static void watcher_appeared(void *, const char *, const char *, void *) {
    for (auto &[id, r] : g_tray_reg) tray_register_with_watcher(id);
}
static int tray_sync(void *p) {   /* GLib thread: export, update or withdraw item id */
    using namespace gio;
    int id = (int)(intptr_t)p;
    bool exists; { std::lock_guard<std::mutex> l(g_tray_mu); exists = g_trays.count(id) != 0; }
    auto r = g_tray_reg.find(id);
    if (!exists) { if (r != g_tray_reg.end()) { unreg(g_bus, r->second); g_tray_reg.erase(r); } tray_menu_sync(id); return 0; }
    std::string path = tray_path(id);
    if (r == g_tray_reg.end()) {
        unsigned reg_id = reg(g_bus, path.c_str(), g_iface, sni_vtable, nullptr, nullptr, nullptr);
        if (!reg_id) return 0;
        g_tray_reg[id] = reg_id;
        tray_register_with_watcher(id);
    } else {
        emit(g_bus, nullptr, path.c_str(), SNI, "NewIcon", nullptr, nullptr);
        emit(g_bus, nullptr, path.c_str(), SNI, "NewToolTip", nullptr, nullptr);
    }
    return 0;
}
static bool tray_start() {   /* the session bus and a thread running GLib's loop for it */
    static int ok = -1;
    if (ok >= 0) return ok;
    using namespace gio;
    if (!load() || !(g_bus = bus_get(2 /* G_BUS_TYPE_SESSION */, nullptr, nullptr))) return (ok = 0);
    void *node = node_new(SNI_XML, nullptr), *mnode = node_new(DBUSMENU_XML, nullptr);
    if (!node || !(g_iface = node_iface(node, SNI)) || !mnode || !(g_menu_iface = node_iface(mnode, DBUSMENU))) return (ok = 0);
    std::mutex m; std::condition_variable cv; bool ready = false;
    std::thread([&] {
        void *ctx = ctx_new(); ctx_push(ctx);   /* calls to our objects are dispatched here */
        void *loop = loop_new(ctx, 0);
        watch(g_bus, "org.kde.StatusNotifierWatcher", 0, watcher_appeared, nullptr, nullptr, nullptr);
        { std::lock_guard<std::mutex> l(m); g_gctx = ctx; ready = true; } cv.notify_all();
        loop_run(loop);
    }).detach();
    std::unique_lock<std::mutex> l(m); cv.wait(l, [&] { return ready; });
    return (ok = 1);
}
static void tray_update(int id) { if (tray_start()) gio::invoke(g_gctx, tray_sync, (void *)(intptr_t)id); }
static A tray_menu(int id, const MwMenuItem *items, A n) {   /* UI_STATUS_MENU */
    {
        std::lock_guard<std::mutex> l(g_tray_mu);
        if (n <= 0) g_tray_menus.erase(id);
        else {
            TrayMenu &m = g_tray_menus[id];
            m.items.clear();
            for (A i = 0; i < n; i++) m.items.push_back({items[i].id, items[i].level, items[i].flags, items[i].title ? items[i].title : ""});
            m.rev++;
        }
    }
    g_tray_cv.notify_all();
    if (!tray_start()) return 0;
    gio::invoke(g_gctx, [](void *p) { tray_menu_sync((int)(intptr_t)p); return 0; }, (void *)(intptr_t)id);
    return n > 0;
}
/* tests (UI_TEST 10): item id through D-Bus, as a tray would see it. op 0: its icon's size (w | h << 16), 1: Activate,
 * 2: ContextMenu, 3: its menu (AboutToShow, then GetLayout) as text into buf: a line per item, "id label", indented by
 * level, "-" for separators, "[x] " checked, " (off)" disabled, ">" submenu; 4: click the menu's item cap -> -1 when it
 * is not on the bus */
static A tray_test(int id, int op, char *buf, A cap) {
    using namespace gio;
    if (!tray_start()) return -1;
    std::string path = tray_path(id);
    const char *me = unique(g_bus);
    if (op == 3 || op == 4) {
        void *r = call(g_bus, me, path.c_str(), "org.freedesktop.DBus.Properties", "Get", vnew("(ss)", SNI, "Menu"), nullptr, 0, 5000, nullptr, nullptr);
        if (!r) return -1;
        void *v; const char *mp; vget(r, "(v)", &v); vget(v, "&o", &mp);
        std::string mpath = mp; vunref(v); vunref(r);
        if (op == 4) {
            r = call(g_bus, me, mpath.c_str(), DBUSMENU, "Event", vnew("(isvu)", (int32_t)cap, "clicked", vint(0), 0u), nullptr, 0, 5000, nullptr, nullptr);
            if (!r) return -1;
            vunref(r); return 1;
        }
        if (!(r = call(g_bus, me, mpath.c_str(), DBUSMENU, "AboutToShow", vnew("(i)", 0), nullptr, 0, 5000, nullptr, nullptr))) return -1;
        vunref(r);
        if (!(r = call(g_bus, me, mpath.c_str(), DBUSMENU, "GetLayout", vnew("(ii@as)", 0, -1, vnew("as", nullptr)), nullptr, 0, 5000, nullptr, nullptr))) return -1;
        std::string out;
        std::function<void(void *, int)> walk = [&](void *node, int depth) {
            void *idv = vchild(node, 0), *props = vchild(node, 1), *kids = vchild(node, 2);
            if (depth >= 0) {
                const char *s; int32_t st; int b;
                out += std::string((size_t)depth * 2, ' ') + std::to_string(vgetint(idv)) + " ";
                if (lookup(props, "type", "&s", &s) && !strcmp(s, "separator")) out += "-";
                else {
                    if (lookup(props, "toggle-state", "i", &st) && st) out += "[x] ";
                    if (lookup(props, "label", "&s", &s)) out += s;
                    if (lookup(props, "enabled", "b", &b) && !b) out += " (off)";
                    if (lookup(props, "children-display", "&s", &s)) out += ">";
                }
                out += "\n";
            }
            for (size_t k = 0, n = vnchild(kids); k < n; k++) { void *c = vchild(kids, k), *in = vchild(c, 0); walk(in, depth + 1); vunref(in); vunref(c); }
            vunref(idv); vunref(props); vunref(kids);
        };
        void *layout = vchild(r, 1);
        walk(layout, -1);
        vunref(layout); vunref(r);
        snprintf(buf, (size_t)cap, "%s", out.c_str());
        return 1;
    }
    if (op) {
        void *r = call(g_bus, me, path.c_str(), SNI, op == 1 ? "Activate" : "ContextMenu", vnew("(ii)", 0, 0), nullptr, 0, 5000, nullptr, nullptr);
        if (!r) return -1;
        vunref(r); return 1;
    }
    void *r = call(g_bus, me, path.c_str(), "org.freedesktop.DBus.Properties", "Get", vnew("(ss)", SNI, "IconPixmap"), nullptr, 0, 5000, nullptr, nullptr);
    if (!r) return -1;
    void *v = nullptr; vget(r, "(v)", &v); vunref(r);
    A out = 0;
    if (v && vnchild(v)) { void *icon = vchild(v, 0), *w = vchild(icon, 0), *h = vchild(icon, 1); out = vgetint(w) | (A)vgetint(h) << 16; vunref(w); vunref(h); vunref(icon); }
    if (v) vunref(v);
    return out;
}

/* ======================================================================= images: PNG (libpng), JPEG (libjpeg) */
static void to_premul_bgra(uint8_t *p, size_t n) {   /* straight RGBA -> premultiplied BGRA */
    for (size_t i = 0; i < n; i++, p += 4) { uint8_t r = p[0], g = p[1], b = p[2], a = p[3]; p[0] = (uint8_t)(b * a / 255); p[1] = (uint8_t)(g * a / 255); p[2] = (uint8_t)(r * a / 255); }
}
static A image_decode(const void *data, A size, MwImage *out) {
    if (!data || size < 8) return 0;
    const uint8_t *d = (const uint8_t *)data;
    if (!memcmp(d, "\x89PNG", 4)) {
        png_image im{}; im.version = PNG_IMAGE_VERSION;
        if (!png_image_begin_read_from_memory(&im, data, (size_t)size)) return 0;
        im.format = PNG_FORMAT_RGBA;
        uint8_t *px = (uint8_t *)malloc(PNG_IMAGE_SIZE(im));
        if (!px || !png_image_finish_read(&im, nullptr, px, 0, nullptr)) { free(px); png_image_free(&im); return 0; }
        to_premul_bgra(px, (size_t)im.width * im.height);
        out->w = im.width; out->h = im.height; out->pixels = px;
        return 1;
    }
    if (d[0] == 0xFF && d[1] == 0xD8) {
        jpeg_decompress_struct c; jpeg_error_mgr e; c.err = jpeg_std_error(&e);
        e.error_exit = [](j_common_ptr) { throw 1; };
        uint8_t *px = nullptr;
        try {
            jpeg_create_decompress(&c);
            jpeg_mem_src(&c, (const unsigned char *)data, (unsigned long)size);
            jpeg_read_header(&c, TRUE);
            c.out_color_space = JCS_EXT_BGRA;
            jpeg_start_decompress(&c);
            px = (uint8_t *)malloc((size_t)c.output_width * c.output_height * 4);
            while (c.output_scanline < c.output_height) { uint8_t *row = px + (size_t)c.output_scanline * c.output_width * 4; jpeg_read_scanlines(&c, &row, 1); }
            jpeg_finish_decompress(&c);
            out->w = c.output_width; out->h = c.output_height; out->pixels = px;
            jpeg_destroy_decompress(&c);
            return 1;
        } catch (int) { free(px); jpeg_destroy_decompress(&c); return 0; }
    }
    return 0;   /* ponytail: BMP, TIFF and GIF */
}
static A image_encode(const MwImage *img, A type, float quality, uint64_t *size) {
    if (!img || !img->w || !img->h) return 0;
    size_t n = (size_t)img->w * img->h;
    std::vector<uint8_t> rgba(n * 4);
    const uint8_t *s = (const uint8_t *)img->pixels;
    for (size_t i = 0; i < n; i++) {   /* premultiplied BGRA -> straight RGBA */
        uint8_t a = s[i * 4 + 3];
        for (int k = 0; k < 3; k++) rgba[i * 4 + k] = a ? (uint8_t)std::min(255, s[i * 4 + 2 - k] * 255 / a) : 0;
        rgba[i * 4 + 3] = a;
    }
    if (type == UI_IMG_JPEG) {
        jpeg_compress_struct c; jpeg_error_mgr e; c.err = jpeg_std_error(&e);
        unsigned char *buf = nullptr; unsigned long len = 0;
        jpeg_create_compress(&c); jpeg_mem_dest(&c, &buf, &len);
        c.image_width = img->w; c.image_height = img->h; c.input_components = 4; c.in_color_space = JCS_EXT_RGBA;
        jpeg_set_defaults(&c); jpeg_set_quality(&c, (int)((quality > 0 && quality <= 1 ? quality : 0.9f) * 100), TRUE);
        jpeg_start_compress(&c, TRUE);
        while (c.next_scanline < c.image_height) { uint8_t *row = &rgba[(size_t)c.next_scanline * img->w * 4]; jpeg_write_scanlines(&c, &row, 1); }
        jpeg_finish_compress(&c); jpeg_destroy_compress(&c);
        void *out = malloc(len); memcpy(out, buf, len); free(buf);
        *size = len; return (A)out;
    }
    png_image im{}; im.version = PNG_IMAGE_VERSION; im.width = img->w; im.height = img->h; im.format = PNG_FORMAT_RGBA;   /* PNG for the other types too */
    png_alloc_size_t len = 0;
    if (!png_image_write_to_memory(&im, nullptr, &len, 0, rgba.data(), 0, nullptr)) return 0;
    void *out = malloc(len);
    if (!png_image_write_to_memory(&im, out, &len, 0, rgba.data(), 0, nullptr)) { free(out); return 0; }
    *size = len; return (A)out;
}

/* ======================================================================= Metal layers: the X11 window behind an SDL window */
static void nw_size(void *ctx, uint32_t *w, uint32_t *h) {   /* the content's size: the window's, without the menu bar */
    Win *win = (Win *)ctx; int a = 0, b = 0;
    if (win->sw) SDL_GetWindowSizeInPixels(win->sw, &a, &b);
    *w = (uint32_t)a; *h = (uint32_t)std::max(1, b - win->mb);
}
static void nw_set_size(void *ctx, uint32_t w, uint32_t h) {
    Win *win = (Win *)ctx; int x = 0, y = 0;
    if (win->sw) SDL_GetWindowPosition(win->sw, &x, &y);
    on_ui(UI_WINDOW_SET, win->id, UI_W_FRAME, x, y, (A)w | (A)h << 32);
}
bool ui_native_window(uint64_t sdl_window, uint32_t w, uint32_t h, const char *title, MwNativeWindow *out) {
    Win *win = nullptr;
    bool own = !sdl_window;
    if (own) {   /* a CAMetalLayer without an AppKit window: one of its own */
        MwWindowDesc d{-32001, -32001, (int32_t)(w ? w : 640), (int32_t)(h ? h : 480), UI_STYLE_TITLED | UI_STYLE_CLOSABLE | UI_STYLE_RESIZABLE | UI_STYLE_NOMENU, 1, title};
        win = win_by_id((uint32_t)on_ui(UI_WINDOW_CREATE, (A)&d));
    } else { std::lock_guard<std::mutex> l(g_wmu); for (Win *x : g_wins) if (x->sw == (SDL_Window *)sdl_window) win = x; }
    uint64_t xw = win ? (uint64_t)on_ui(UI_PRIV_METAL, win->id) : 0;
    if (!xw) { fprintf(stderr, "scion: Metal needs an X11 window\n"); return false; }
    /* Vulkan gets a connection of its own: SDL's belongs to the UI thread */
    static Display *dpy = XOpenDisplay(nullptr);
    if (!dpy) return false;
    *out = MwNativeWindow{dpy, xw, nw_size, nullptr, own ? nw_set_size : nullptr, win};
    return true;
}

#include "gl_linux.inc"

/* ======================================================================= the hostcall */
HCABI A hc_ui(A op, A a, A b, A c, A d, A e) {
    if (op == MW_PIXEL_FILL && a) { mw_fill_pixels((const mw_pixel_fill *)a); return 1; }
    if (op == MW_PIXEL_COPY && a) { mw_copy_opaque_pixels((const mw_pixel_copy *)a); return 1; }
    switch (op) {
    case UI_NEXT_EVENT: ui_start(); return next_event((MwEvent *)a, (int64_t)b);
    case UI_WAKE: { std::lock_guard<std::mutex> l(g_qmu); g_woken = true; } g_qcv.notify_all(); return 0;
    case MW_GL_COMMAND ... MW_GL_BATCH: case MW_GL_VIEWPORT ... MW_GL_TEST: return gl_host::op(op, a, b, c, d, e);
    case MW_TRACE_LINE:
        if (!a || b <= 0 || b > 1024) return 0;
        frame_trace("%.*s", (int)b, (const char *)a);
        return 1;
    case UI_WINDOW_CREATE: case UI_WINDOW_SET: case UI_WINDOW_INFO: case UI_SCREEN: case UI_MENU: case UI_CURSOR: case UI_MOUSE_POS:
    case UI_INJECT: case UI_FILE_DIALOG: case UI_POPUP_MENU: case UI_STATUS_ITEM: case UI_CLIPBOARD:
        return on_ui((int)op, a, b, c, d, e);
    case UI_STATUS_MENU: return tray_menu((int)a, (const MwMenuItem *)b, b ? c : 0);
    case UI_WINDOW_HWND: { std::lock_guard<std::mutex> l(g_wmu); Win *w = a && (size_t)a <= g_wins.size() ? g_wins[(size_t)a - 1] : nullptr; return w ? (A)w->sw : 0; }   /* the SDL_Window, for a Linux Metal host */
    case UI_MENU_STATE: {
        const MwMenuItem *it = (const MwMenuItem *)a;
        { std::lock_guard<std::mutex> l(g_mstate_mu); g_mstate.clear(); for (A i = 0; i < b; i++) g_mstate.push_back({it[i].id, it[i].flags}); g_mstate_new = true; }
        g_mstate_cv.notify_all();
        return 0;
    }
    case UI_PAD:
        if (a < 0 || a > 3) return 0;
        if (g_virtual_on[a]) { *(MwPad *)b = g_virtual[a]; return 1; }
        return on_ui(UI_PAD, a, b);
    case UI_RUMBLE:
        if (a < 0 || a > 3) return -1;
        g_rumble_seen[a][0] = (uint16_t)b; g_rumble_seen[a][1] = (uint16_t)c;
        return g_virtual_on[a] ? 0 : on_ui(UI_RUMBLE, a, b, c);
    case UI_PAD_INJECT:
        if (a < 0 || a > 3) return -1;
        if (b) { g_virtual[a] = *(const MwPad *)b; g_virtual_on[a] = true; } else g_virtual_on[a] = false;
        return ((A)g_rumble_seen[a][0] << 16) | g_rumble_seen[a][1];   /* tests read the last rumble back */
    case UI_RAW_NEXT: {
        ui_start(); g_raw_on = true;
        std::unique_lock<std::mutex> l(g_rmu);
        auto ready = [] { return !g_raw.empty(); };
        if ((int64_t)b < 0) g_rcv.wait(l, ready); else g_rcv.wait_for(l, std::chrono::nanoseconds(b), ready);
        if (g_raw.empty()) return 0;
        *(MwRaw *)a = g_raw.front(); g_raw.pop_front();
        return 1;
    }
    case UI_RAW_INJECT: g_raw_on = true; raw_push(*(const MwRaw *)a); return 0;
    case UI_AUDIO_OPEN: return audio_open(a, b);
    case UI_AUDIO_WRITE: return audio_write(a, (const float *)b, c);
    case UI_AUDIO_CTL: return audio_ctl(a, b);
    case UI_VSYNC_WAIT: {   /* ponytail: paced by the clock at the screen's refresh rate */
        MwScreen s; A mhz = on_ui(UI_SCREEN, 0, (A)&s) > 0 ? s.refresh_mhz : 60000;
        uint64_t period = 1000000000000ull / (uint64_t)mhz, t = now_ns();
        static thread_local uint64_t last;
        uint64_t next = last && t - last < period ? last + period : t;
        if (next > t) { struct timespec ts = {0, (long)(next - t)}; nanosleep(&ts, nullptr); }
        last = now_ns();
        return mhz;
    }
    case UI_ALERT: {
        ui_start();
        SDL_MessageBoxButtonData bt[3] = {{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, d >= 3 ? "Yes" : "OK"}, {0, 1, d >= 3 ? "No" : "Cancel"}, {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 2, "Cancel"}};
        Uint32 fl = c == 2 ? SDL_MESSAGEBOX_ERROR : c == 1 ? SDL_MESSAGEBOX_WARNING : SDL_MESSAGEBOX_INFORMATION;
        SDL_MessageBoxData md{fl, nullptr, a ? (const char *)a : "", b ? (const char *)b : "", d < 1 ? 1 : d > 3 ? 3 : (int)d, bt, nullptr};
        int r = 0; SDL_ShowMessageBox(&md, &r);
        return r < 0 ? (d >= 3 ? 2 : d == 2 ? 1 : 0) : r;
    }
    case UI_FREE: free((void *)a); return 0;
    case UI_TEXT: return text_op((MwText *)a);
    case UI_FONT_ADD: return font_add((const char *)a, (char *)b, (size_t)c);
    case UI_IMAGE_DECODE: return image_decode((const void *)a, b, (MwImage *)c);
    case UI_IMAGE_ENCODE: { float q; memcpy(&q, &c, sizeof q); return image_encode((const MwImage *)a, b, q, (uint64_t *)d); }
    case UI_PRESENT: {
        Win *w = win_by_id((uint32_t)a);
        if (!w) return -1;
        { std::lock_guard<std::mutex> l(w->pmu);
          const MwImage *img = (const MwImage *)b;
          if (!img) { w->pw = w->ph = 0; w->px.clear(); return 0; }
          w->px.assign((const uint32_t *)img->pixels, (const uint32_t *)img->pixels + (size_t)img->w * img->h);
          w->pw = (int)img->w; w->ph = (int)img->h; }
        return on_ui(UI_PRESENT, a);
    }
    case UI_NOTIFY: {   /* the desktop's notification service on D-Bus, else notify-send (libnotify) when installed */
        std::string t = a ? (const char *)a : "", m = b ? (const char *)b : "", n = c ? (const char *)c : "";
        { std::lock_guard<std::mutex> l(g_test_mu); g_test_notify = t + "\n" + m; }
        if (!dbus_notify(n, t, m)) run_detached({"notify-send", "--app-name", n, t, m});
        return 1;
    }
    case UI_OPEN: {   /* xdg-open; showing a file opens its folder (ponytail: the FileManager1 D-Bus call would select it) */
        std::string t = a ? (const char *)a : "";
        {
            std::lock_guard<std::mutex> l(g_test_mu);
            g_test_open = std::to_string((int)b) + " " + t;
            if (g_test_open_dry) return 1;
        }
        if (b == 1) { size_t s = t.find_last_of('/'); t = s == std::string::npos ? "." : s ? t.substr(0, s) : "/"; }
        return run_detached({"xdg-open", t}) ? 1 : 0;
    }
    case UI_TEST: {
        if (a == 4 || a == 5 || a == 11) return on_ui(UI_TEST, a, b, c);
        if (a == 8) { std::lock_guard<std::mutex> l(g_geom_mu); auto it = g_geom.find((int)b); if (it == g_geom.end()) return 0;
                      int32_t *r = (int32_t *)c; r[0] = it->second.x; r[1] = it->second.y; r[2] = it->second.w; r[3] = it->second.h; return 1; }
        if (a == 9) return fake_pointer((int)b, (int)c, (int)d);
        if (a == 10) return tray_test((int)b, (int)c, (char *)d, e);
        std::lock_guard<std::mutex> l(g_test_mu);
        if (a == 7) { if (!b) { g_test_open_dry = true; return 1; } if (g_test_open.empty() || !c) return 0; snprintf((char *)b, (size_t)c, "%s", g_test_open.c_str()); return 1; }
        if (a == 6) { if (g_test_notify.empty() || !c) return 0; snprintf((char *)b, (size_t)c, "%s", g_test_notify.c_str()); return 1; }
        if (a == 1) { g_test_dialog = b ? (const char *)b : ""; g_test_dialog_set = true; }
        else if (a == 2) g_test_popup = (int)b;
        else if (a == 3) {   /* what window b shows (UI_PRESENT) -> MwImage *c, pixels malloc'd (UI_FREE) */
            Win *w = win_by_id((uint32_t)b);
            if (!w) return 0;
            std::lock_guard<std::mutex> lk(w->pmu);
            if (!w->pw) return 0;
            MwImage *o = (MwImage *)c; o->w = (uint32_t)w->pw; o->h = (uint32_t)w->ph; o->pixels = malloc(w->px.size() * 4);
            memcpy(o->pixels, w->px.data(), w->px.size() * 4);
            return 1;
        }
        return 0;
    }
    }
    return -38;
}
