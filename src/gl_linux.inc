/* gl_linux.inc: OpenGL views on the native Linux host (MW_GL_*, uibridge.h), the counterpart of ui.cpp's WGL part. Part
 * of ui_linux.cpp. EGL gives the desktop-OpenGL contexts; it and the gl* functions are looked up when first used, so
 * programs without OpenGL never load a driver and the host needs no more libraries to start.
 * A context draws into a pbuffer, which the guest reads back to composite the view with its siblings. In a window pass
 * (an opaque view as wide as the window) it draws into a child window under the menu bar, as Metal layers do, and swaps
 * buffers there: SDL's own GL contexts need windows made for them. Where the driver has no such surface for the window,
 * the host reads the pbuffer and shows the pixels itself.
 * ponytail: without a compositing manager (or XWayland) a child window uncovered by another one stays blank until the
 * guest's next frame, as with Metal layers; swaps do not wait for the screen's refresh (swap interval 0, Apple's default). */
#define SDL_USE_BUILTIN_OPENGL_DEFINITIONS
#include <SDL2/SDL_egl.h>
#include <SDL2/SDL_opengl.h>
#include "glcalls.h"

/* called from GL threads. The child window for GL frames: how 1 shows it at the content's size, 0 hides it -> its X window */
static A gl_child(Win *w, int how) { return on_ui(UI_PRIV_GL, w->id, how); }

namespace gl_host {
#define GL_FUNCTIONS(X) X(glBegin) X(glBlendFunc) X(glClear) X(glClearColor) X(glColor3f) X(glColorPointer) X(glDisable) \
    X(glDisableClientState) X(glDrawArrays) X(glDrawElements) X(glEnable) X(glEnableClientState) X(glEnd) X(glLoadIdentity) \
    X(glMatrixMode) X(glMultMatrixd) X(glPopMatrix) X(glPushMatrix) X(glScalef) X(glTranslatef) X(glVertex2f) X(glVertex3f) \
    X(glVertexPointer) X(glViewport) X(glBindTexture) X(glGenTextures) X(glGetError) X(glGetIntegerv) X(glGetString) \
    X(glPixelStorei) X(glPopAttrib) X(glPopClientAttrib) X(glPushAttrib) X(glPushClientAttrib) X(glReadPixels) X(glTexCoord2f) \
    X(glTexEnvi) X(glTexImage2D) X(glTexParameteri) X(glDeleteTextures) X(glFlush) X(glRotatef)
#define EGL_FUNCTIONS(X) X(eglBindAPI) X(eglChooseConfig) X(eglCreateContext) X(eglCreatePbufferSurface) X(eglCreateWindowSurface) \
    X(eglDestroyContext) X(eglDestroySurface) X(eglGetConfigAttrib) X(eglGetCurrentContext) X(eglGetCurrentSurface) X(eglGetDisplay) \
    X(eglGetError) X(eglInitialize) X(eglMakeCurrent) X(eglSwapBuffers) X(eglSwapInterval)
#define X(f) static decltype(&::f) f;   /* the names below find these before the headers' declarations */
GL_FUNCTIONS(X)
EGL_FUNCTIONS(X)
#undef X
static void gluPerspective(double fovy, double aspect, double n, double f) {   /* GLU's, which needs no library for this */
    double h = 1 / tan(fovy * M_PI / 360);
    if (!aspect || n == f || !std::isfinite(h)) return;
    double m[16] = {h / aspect, 0, 0, 0, 0, h, 0, 0, 0, 0, (f + n) / (n - f), -1, 0, 0, 2 * f * n / (n - f), 0};
    glMultMatrixd(m);
}
static void gluBuild2DMipmaps(GLenum target, GLint internal, GLsizei w, GLsizei h, GLenum format, GLenum type, const void *data) {
    glTexParameteri(target, GL_GENERATE_MIPMAP, GL_TRUE);   /* ponytail: the driver makes the levels; GLU also scales to powers of two */
    glTexImage2D(target, 0, internal, w, h, 0, format, type, data);
    glTexParameteri(target, GL_GENERATE_MIPMAP, GL_FALSE);
}
struct Context {
    EGLContext egl = EGL_NO_CONTEXT;
    EGLSurface pbuffer = EGL_NO_SURFACE, window = EGL_NO_SURFACE;
    int pw = 0, ph = 0;          /* the pbuffer's size */
    Win *win = nullptr;          /* where it shows */
    bool bound = false, no_window = false;
    GLuint strip = 0;            /* the texture of the view below the drawable, kept until its content changes */
};
typedef Context *GLContextRef;
typedef Win *GLWindowRef;
#include "glhost.inc"

static EGLDisplay g_egl;
static EGLConfig g_config;
static bool g_window_config;     /* g_config can draw into the windows' visual */
static bool start() {
    static std::once_flag once;
    static bool ok;
    std::call_once(once, [] {
        auto fail = [](const char *why) { fprintf(stderr, "scion: OpenGL is not available: %s\n", why); };
        void *lib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!lib) return fail(dlerror());
        auto get = (void *(*)(const char *))dlsym(lib, "eglGetProcAddress");
        void *gl = dlopen("libOpenGL.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!gl) gl = dlopen("libGL.so.1", RTLD_NOW | RTLD_LOCAL);
        const char *missing = nullptr;
        auto find = [&](const char *name) {
            void *p = dlsym(lib, name);
            if (!p && gl) p = dlsym(gl, name);
            if (!p && get) p = get(name);
            if (!p) missing = name;
            return p;
        };
#define X(f) f = (decltype(f))find(#f);
        GL_FUNCTIONS(X)
        EGL_FUNCTIONS(X)
#undef X
        if (missing) return fail((std::string(missing) + " is missing").c_str());
        /* a connection of its own: SDL's belongs to the UI thread */
        Display *x = XOpenDisplay(nullptr);
        if (!x) return fail("no X display");
        g_egl = eglGetDisplay((EGLNativeDisplayType)x);
        if (!g_egl || !eglInitialize(g_egl, nullptr, nullptr)) return fail("EGL does not start on this display");
        if (!eglBindAPI(EGL_OPENGL_API)) return fail("the driver has no desktop OpenGL");
        EGLint want[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT | EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                         EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_NONE};
        std::vector<EGLConfig> all(256);
        EGLint n = 0, visual = (EGLint)XVisualIDFromVisual(DefaultVisual(x, DefaultScreen(x)));
        if (!eglChooseConfig(g_egl, want, all.data(), (EGLint)all.size(), &n)) n = 0;
        for (EGLint i = 0, v; i < n && !g_window_config; i++)
            if (eglGetConfigAttrib(g_egl, all[(size_t)i], EGL_NATIVE_VISUAL_ID, &v) && v == visual) { g_config = all[(size_t)i]; g_window_config = true; }
        if (!g_window_config) {
            want[1] = EGL_PBUFFER_BIT;
            if (!eglChooseConfig(g_egl, want, &g_config, 1, &n) || n < 1) return fail("no EGL configuration with 8-bit colors and a depth buffer");
        }
        ok = true;
    });
    return ok;
}

static thread_local Context *t_context;
static thread_local GLWindowPass t_pass;
static thread_local bool t_pass_window;      /* the pass draws into the window's surface, not the pbuffer */
static thread_local uint64_t t_batch_ns;
static thread_local bool t_test;
static thread_local unsigned t_test_pixels;

static bool use(Context *c, EGLSurface s) {
    if (eglGetCurrentContext() == c->egl && eglGetCurrentSurface(EGL_DRAW) == s) return true;
    eglBindAPI(EGL_OPENGL_API);   /* per thread */
    return eglMakeCurrent(g_egl, s, s, c->egl);
}
/* the pbuffer, at least w x h; what it showed is lost when it grows */
static bool grow(Context *c, int w, int h) {
    if (c->pbuffer && w <= c->pw && h <= c->ph) return true;
    w = std::max((w + 63) & ~63, c->pw); h = std::max((h + 63) & ~63, c->ph);
    EGLint size[] = {EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE};
    EGLSurface s = eglCreatePbufferSurface(g_egl, g_config, size), old = c->pbuffer;
    if (!s) { frame_trace("scion: no %d x %d OpenGL surface (EGL error 0x%x)\n", w, h, (unsigned)eglGetError()); return false; }
    c->pbuffer = s; c->pw = w; c->ph = h;
    if (old) {
        if (eglGetCurrentSurface(EGL_DRAW) == old) use(c, s);
        eglDestroySurface(g_egl, old);
    }
    return true;
}
static void content_size(Win *w, int &cw, int &ch) { uint32_t a, b; nw_size(w, &a, &b); cw = (int)std::max(1u, a); ch = (int)b; }
static bool use_offscreen(Context *c) { return c->pbuffer && use(c, c->pbuffer); }
/* outside a pass, commands draw offscreen */
static bool ready() { return t_context && (t_pass.context ? true : use_offscreen(t_context)); }

/* the current surface's w x h pixels, shown in the window as UI_PRESENT's are */
static bool show_pixels(Win *win, int w, int h) {
    static thread_local std::vector<uint32_t> up;
    up.resize((size_t)w * h);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, up.data());
    glPopClientAttrib();
    {
        std::lock_guard<std::mutex> l(win->pmu);
        win->px.resize(up.size());
        for (int y = 0; y < h; y++) memcpy(&win->px[(size_t)y * w], &up[(size_t)(h - 1 - y) * w], (size_t)w * 4);
        win->pw = w; win->ph = h;
    }
    return on_ui(UI_PRESENT, win->id) == 0;
}
static Win *window_of(A sdl) {
    std::lock_guard<std::mutex> l(g_wmu);
    for (Win *w : g_wins) if (sdl && w->sw == (SDL_Window *)sdl) return w;
    return nullptr;
}

static A context_op(A what, A arg) {
    if (what == 0) {   /* a context for a window */
        Win *w = window_of(arg);
        if (!w || !start()) return 0;
        eglBindAPI(EGL_OPENGL_API);
        auto *c = new Context;
        c->win = w;
        c->egl = eglCreateContext(g_egl, g_config, EGL_NO_CONTEXT, nullptr);   /* no attributes: the compatibility profile */
        int cw, ch; content_size(w, cw, ch);
        if (!c->egl || !grow(c, cw, ch)) {
            fprintf(stderr, "scion: no OpenGL context (EGL error 0x%x)\n", (unsigned)eglGetError());
            if (c->egl) eglDestroyContext(g_egl, c->egl);
            delete c;
            return 0;
        }
        if (getenv("SCION_TRACE_GL")) frame_trace("scion: GL context %p window %u %s\n", (void *)c, w->id, g_window_config ? "direct" : "offscreen");
        return (A)c;
    }
    if (what == 2) {
        auto *c = (Context *)arg;
        if (!c) return 0;
        if (t_context == c) {
            eglMakeCurrent(g_egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            t_context = nullptr; t_pass = {};
        }
        if (c->window) { gl_child(c->win, 0); eglDestroySurface(g_egl, c->window); }
        if (c->pbuffer) eglDestroySurface(g_egl, c->pbuffer);
        eglDestroyContext(g_egl, c->egl);
        delete c;
        return 1;
    }
    return 0;
}
static A bind(A sdl, Context *c) {
    if (!c) {
        if (t_context) eglMakeCurrent(g_egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        t_context = nullptr; t_pass = {};
        return 1;
    }
    Win *w = window_of(sdl);
    if (!w || w != c->win) return 0;
    if (t_context == c && t_pass.context) return 1;
    int cw, ch; content_size(w, cw, ch);
    if (!grow(c, cw, ch)) return 0;
    if (t_context != c && !use_offscreen(c)) return 0;   /* else ready() switches back when something draws offscreen */
    t_context = c;
    if (!c->bound) {
        c->bound = true;
        glViewport(0, 0, cw, ch);
        if (getenv("SCION_TRACE_GL"))
            frame_trace("scion: GL vendor=%s renderer=%s version=%s\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));
    }
    return 1;
}
/* the window's surface, its child window shown at the content's size; false: draw offscreen */
static bool window_surface(Context *c, int w, int h) {
    if (!g_window_config || c->no_window) return false;
    Win *win = c->win;
    if (c->window && win->gl_shown && win->gl_w == w && win->gl_h == h) return true;
    unsigned long x = (unsigned long)gl_child(win, 1);
    if (x && !c->window) c->window = eglCreateWindowSurface(g_egl, g_config, (EGLNativeWindowType)x, nullptr);
    if (c->window) return true;
    c->no_window = true;
    if (getenv("SCION_TRACE_GL")) frame_trace("scion: GL window surface error=0x%x, reading frames back\n", (unsigned)eglGetError());
    gl_child(win, 0);
    return false;
}
static A begin_window(A sdl, Context *c, A w, A h, A inset) {
    if (t_pass.context || !c || c != t_context || c->win != window_of(sdl) || w <= 0 || h <= 0 || inset < 0 || w > 16384 || h > 16384 ||
        inset > 16384) return 0;
    bool direct = window_surface(c, (int)w, (int)(h + inset));
    if (direct && !use(c, c->window)) { c->no_window = true; gl_child(c->win, 0); direct = false; }
    if (!direct && (!grow(c, (int)w, (int)(h + inset)) || !use_offscreen(c))) return 0;
    if (direct) eglSwapInterval(g_egl, 0);
    t_pass = {c, c->win, (int)w, (int)h, (int)inset, {}};
    t_pass_window = direct;
    glGetIntegerv(GL_VIEWPORT, t_pass.viewport);
    glViewport(0, (int)inset, (int)w, (int)h);
    return 1;
}
static A end_window(Context *c, const MwImage *strip, bool flushed) {
    GLWindowPass pass = t_pass;
    t_pass = {};
    if (!pass.context || pass.context != c || t_context != c) return 0;
    uint64_t t0 = now_ns();
    GLint v[4];
    glGetIntegerv(GL_VIEWPORT, v);
    glViewport(pass.viewport[0], pass.viewport[1], pass.viewport[2], pass.viewport[3]);
    if (!flushed || v[0] || v[1] != pass.inset || v[2] != pass.width || v[3] != pass.height) {
        if (getenv("SCION_TRACE_GL")) frame_trace("scion: GL fallback flush=%d viewport=%d,%d %dx%d\n", flushed, v[0], v[1], v[2], v[3]);
        return 0;
    }
    if (strip) {
        if ((!c->strip && !strip->pixels) || !strip->h || strip->w != (unsigned)pass.width || strip->h < (unsigned)pass.inset ||
            strip->h > (unsigned)(pass.height + pass.inset)) return 0;
        draw_gl_strip(*strip, c->strip);
    } else if (pass.inset) return 0;
    if (t_test) { t_test_pixels = gl_test_pixels(pass, t_test_pixels); t_test = false; }
    if (getenv("SCION_GL_VERIFY")) gl_verify(pass, strip);
    bool ok;
    if (t_pass_window) {
        ok = eglSwapBuffers(g_egl, c->window);
        if (ok) { std::lock_guard<std::mutex> l(pass.window->pmu); pass.window->pw = pass.window->ph = 0; pass.window->px.clear(); }
        else c->no_window = true;   /* the guest composites this frame; the next ones are read back */
    } else ok = show_pixels(pass.window, pass.width, pass.height + pass.inset);
    if (ok && getenv("SCION_TRACE_GL")) trace_gl_swap(pass, t_batch_ns, t0, strip && strip->pixels);
    t_batch_ns = 0;
    return ok;
}
static A op(A op, A a, A b, A c, A d, A e) {
    switch (op) {
    case MW_GL_TEST:
        if (a) return t_test_pixels;
        t_test = true; t_test_pixels = 0;
        return 1;
    case MW_GL_CONTEXT: return context_op(a, b);
    case MW_GL_BIND: return bind(a, (Context *)b);
    case MW_GL_COMMAND: return ready() ? gl_command_run((unsigned)a, b) : 0;
    case MW_GL_BATCH: {
        if (!a || b < 0 || b > 4096 || !ready()) return 0;
        uint64_t t0 = now_ns();
        auto *cmd = (const struct gl_command *)a;
        if (!t_pass.context) for (A i = 0; i < b; i++) if (cmd[i].op == 23) {   /* a view larger than its window's content */
            gl_Viewport v; memcpy(&v, cmd[i].data, sizeof v);
            int64_t w = (int64_t)v.a0 + v.a2, h = (int64_t)v.a1 + v.a3;
            if (w > 0 && h > 0 && w <= 16384 && h <= 16384) grow(t_context, (int)w, (int)h);
        }
        gl_run_batch(cmd, (size_t)b, t_pass.context ? t_pass.inset : 0);
        t_batch_ns += now_ns() - t0;
        return 0;
    }
    case MW_GL_BEGIN_WINDOW: return begin_window(a, (Context *)b, c, d, e);
    case MW_GL_END_WINDOW: return end_window((Context *)a, (const MwImage *)b, c != 0);
    case MW_GL_READ:
        if (a <= 0 || b <= 0 || a > 16384 || b > 16384 || !c || !ready()) return 0;
        gl_read_rgba((GLsizei)a, (GLsizei)b, (unsigned char *)c, t_batch_ns);
        t_batch_ns = 0;
        return 1;
    case MW_GL_SWAP: {   /* a frame drawn outside drawRect: the whole content, as on Windows */
        if (t_pass.context || !ready()) return 0;
        int cw, ch; content_size(t_context->win, cw, ch);
        return grow(t_context, cw, ch) && show_pixels(t_context->win, cw, ch);
    }
    case MW_GL_VIEWPORT:
        if (!a || !ready()) return 0;
        glGetIntegerv(GL_VIEWPORT, (GLint *)a);
        return 1;
    }
    return -38;
}
}   /* namespace gl_host */
