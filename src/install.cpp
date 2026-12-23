/* install.cpp — macOS apps as apps of the host system.
 *   scion install App.app       Start menu shortcut with the app's icon, "Open with" for its document types, and an entry in
 *                                Windows' installed apps (its uninstaller is `scion uninstall`). Under Wine, Wine turns the
 *                                shortcut and the types into a .desktop file and MIME entries, so Linux desktops get the same.
 *   scion uninstall App.app    (or its bundle identifier) undoes it.
 *   scion App.app [args]       runs the bundle's executable.
 * A small reader for Info.plist (XML and binary) lives here: the host needs it before any guest code runs. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>
#include <propkey.h>
#include <string>
#include <vector>
#include <map>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include <io.h>
#include <commctrl.h>
#include <shellapi.h>
#include <cctype>
#include "scion.h"

std::string g_bundle_id;      /* the bundle being run, if any */
std::wstring g_app_icon;      /* its installed icon (.ico), for windows and the taskbar */

static std::wstring widen(const std::string &s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0); std::wstring w(n ? n - 1 : 0, 0);
    if (n) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}
static std::string utf8(const std::wstring &w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr); std::string s(n ? n - 1 : 0, 0);
    if (n) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}
static bool read_file(const std::wstring &p, std::string &out) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz; GetFileSizeEx(h, &sz);
    if (sz.QuadPart > (64 << 20)) { CloseHandle(h); return false; }
    out.resize((size_t)sz.QuadPart); DWORD got = 0;
    bool ok = ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
    CloseHandle(h);
    return ok;
}
static bool write_file(const std::wstring &p, const std::string &data) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0; bool ok = WriteFile(h, data.data(), (DWORD)data.size(), &put, nullptr) && put == data.size();
    CloseHandle(h);
    return ok;
}
static bool is_dir(const std::wstring &p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }

/* Strict whitelist for CFBundleIdentifier: [A-Za-z0-9._-]+, no "..", no path/registry separators or control chars */
static bool valid_bundle_id(const std::string &id) {
    if (id.empty() || id.size() > 256 || id.find("..") != std::string::npos) return false;
    for (unsigned char c : id) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return false;
    }
    return true;
}
static bool safe_rel_path(const std::string &rel) {
    if (rel.empty() || rel[0] == '/' || rel[0] == '\\') return false;
    for (unsigned char c : rel) if (c < 0x20 || c == 0x7f || c == ':') return false;
    size_t p = 0;
    while (p < rel.size()) {
        size_t q = rel.find_first_of("/\\", p);
        if (q == std::string::npos) q = rel.size();
        if (q - p == 2 && rel[p] == '.' && rel[p + 1] == '.') return false;
        p = q + 1;
    }
    return true;
}
static bool prefix_inside_w(const std::wstring &base, const std::wstring &target) {
    if (target.size() <= base.size()) return false;
    if (_wcsnicmp(target.c_str(), base.c_str(), base.size()) != 0) return false;
    return target[base.size()] == L'\\' || target[base.size()] == L'/';
}
static std::wstring final_path_w(const std::wstring &p, bool dir) {
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, dir ? FILE_FLAG_BACKUP_SEMANTICS : 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetFinalPathNameByHandleW(h, buf, MAX_PATH * 4, FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (!n || n >= MAX_PATH * 4) return L"";
    std::wstring r(buf, n);
    while (r.size() > 1 && (r.back() == L'\\' || r.back() == L'/')) r.pop_back();
    return r;
}
/* Resolve base_dir + "\" + rel and verify the target stays strictly inside base_dir */
static bool resolve_inside_dir(const std::wstring &base_dir, const std::string &rel, std::wstring &out) {
    if (!safe_rel_path(rel)) return false;
    wchar_t base_full[MAX_PATH * 2], cand_full[MAX_PATH * 2];
    if (!GetFullPathNameW(base_dir.c_str(), MAX_PATH * 2, base_full, nullptr)) return false;
    std::wstring bf = base_full;
    while (bf.size() > 1 && (bf.back() == L'\\' || bf.back() == L'/')) bf.pop_back();
    std::wstring wrel = widen(rel);
    for (wchar_t &c : wrel) if (c == L'/') c = L'\\';
    std::wstring joined = bf + L"\\" + wrel;
    if (!GetFullPathNameW(joined.c_str(), MAX_PATH * 2, cand_full, nullptr)) return false;
    std::wstring cf = cand_full;
    if (!prefix_inside_w(bf, cf)) return false;
    if (GetFileAttributesW(cf.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    std::wstring br = final_path_w(bf, true), tr = final_path_w(cf, false);
    if (!br.empty() && !tr.empty() && !prefix_inside_w(br, tr)) return false;
    out = cf;
    return true;
}

#include "bundle.h"
#include "makebundle.h"
#include "doctor.h"
#include "explain.h"
#include "unpack.h"
#include "i18n.h"
using i18n::tr; using i18n::trf;
#if __has_include("version.h")
#include "version.h"
#endif
#ifndef SCION_VERSION
#define SCION_VERSION "dev"
#endif
#include <winhttp.h>
static bool read_plist(const std::wstring &path, PVal &out) { std::string f; return read_file(path, f) && parse_plist(f, out); }

/* ======================================================================= the bundle */
struct App {
    std::wstring path;   /* ...\X.app */
    PVal info;
    std::string id, name, exe, version;
};
static bool load_app(const std::wstring &arg, App &a) {
    wchar_t full[MAX_PATH * 2];
    if (!GetFullPathNameW(arg.c_str(), MAX_PATH * 2, full, nullptr)) return false;
    a.path = full;
    while (!a.path.empty() && (a.path.back() == L'\\' || a.path.back() == L'/')) a.path.pop_back();
    if (!is_dir(a.path) || !read_plist(a.path + L"\\Contents\\Info.plist", a.info) || a.info.t != PVal::DICT) return false;
    std::wstring leaf = a.path.substr(a.path.find_last_of(L"\\/") + 1);
    for (const wchar_t *e : {L".app", L".saver"}) if (size_t n = wcslen(e); leaf.size() > n && !_wcsicmp(leaf.c_str() + leaf.size() - n, e)) leaf.resize(leaf.size() - n);
    a.id = a.info.str("CFBundleIdentifier"); if (a.id.empty()) a.id = utf8(leaf);
    a.name = a.info.str("CFBundleDisplayName"); if (a.name.empty()) a.name = a.info.str("CFBundleName"); if (a.name.empty()) a.name = utf8(leaf);
    a.exe = a.info.str("CFBundleExecutable"); if (a.exe.empty()) a.exe = utf8(leaf);
    a.version = a.info.str("CFBundleShortVersionString");
    return true;
}
static std::wstring data_dir(const wchar_t *sub) { /* %LOCALAPPDATA%\scion\<sub> */
    wchar_t *la = nullptr; std::wstring d;
    if (SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &la) == S_OK) d = la;
    CoTaskMemFree(la);
    d += L"\\scion"; CreateDirectoryW(d.c_str(), nullptr);
    d += L"\\"; d += sub; CreateDirectoryW(d.c_str(), nullptr);
    return d;
}
static std::wstring safe_name(std::string s) {
    for (char &c : s) if ((unsigned char)c < 0x20 || c == 0x7f || strchr("<>:\"/\\|?*", c)) c = '_';
    return widen(s);
}

/* scion Foo.zip / Foo.pkg: unpacked once into %LOCALAPPDATA%\scion\apps\<name>-<size>, and the App.app inside is what runs.
 * 0 when path is not an archive, 1 with app set, -1 with err set. */
int mw_unpack_archive(const std::string &path, std::string &app, std::string &err) {
    if (!unpack::is_archive(path)) return 0;
    std::error_code ec;
    uint64_t size = unpack::fs::file_size(unpack::upath(path), ec);
    if (ec) { err = "cannot read " + path; return -1; }
    std::string leaf = path.substr(path.find_last_of("\\/") + 1);
    for (char &c : leaf) if (strchr("<>:\"/\\|?*", c)) c = '_';
    std::string dest = utf8(data_dir(L"apps")) + "\\" + leaf + "-" + std::to_string(size);
    const std::string marker = dest + "\\.scion-ok";
    if (!unpack::fs::exists(unpack::upath(marker), ec)) {
        fprintf(stderr, "scion: unpacking %s (once)...\n", leaf.c_str());
        unpack::fs::remove_all(unpack::upath(dest), ec);
        if (!unpack::extract(path, dest, app, err)) { unpack::fs::remove_all(unpack::upath(dest), ec); err = path + ": " + err; return -1; }
        std::ofstream(unpack::upath(marker)) << "ok\n";
    }
    app = unpack::find_app(dest);
    if (app.empty()) { err = path + ": there is no App.app inside"; return -1; }
    return 1;
}

/* scion App.app: the executable to run, and what the run needs from the bundle */
std::string mw_bundle_executable(const std::string &arg) {
    App a;
    if (!load_app(widen(arg), a)) return "";
    std::wstring exe;
    if (!resolve_inside_dir(a.path + L"\\Contents\\MacOS", a.exe, exe)) return "";
    if (valid_bundle_id(a.id)) {
        g_bundle_id = a.id;
        std::wstring ico = data_dir(L"icons") + L"\\" + safe_name(a.id) + L".ico";
        if (GetFileAttributesW(ico.c_str()) != INVALID_FILE_ATTRIBUTES) g_app_icon = ico;
        /* one taskbar button and the pinned shortcut's icon for this app, not for scion */
        SetCurrentProcessExplicitAppUserModelID(widen("scion." + a.id).c_str());
    } else {
        g_bundle_id.clear();
    }
    return utf8(exe);
}

/* ======================================================================= icon: .icns -> .ico (the PNG images it carries) */
static std::string icns_to_ico(const std::string &icns) {
    std::vector<IcnsPng> imgs;
    for (auto &i : icns_pngs(icns)) if (i.w <= 256) imgs.push_back(i);
    if (imgs.empty()) return "";
    std::string ico(6, 0); ico[2] = 1; ico[4] = (char)imgs.size();
    size_t off = 6 + 16 * imgs.size();
    for (auto &i : imgs) {
        uint8_t e[16] = {(uint8_t)(i.w >= 256 ? 0 : i.w), (uint8_t)(i.w >= 256 ? 0 : i.w), 0, 0, 1, 0, 32, 0};
        uint32_t sz = (uint32_t)i.png.size(), o = (uint32_t)off;
        memcpy(e + 8, &sz, 4); memcpy(e + 12, &o, 4);
        ico.append((const char *)e, 16); off += sz;
    }
    for (auto &i : imgs) ico += i.png;
    return ico;
}
static std::wstring install_icon(const App &a) {
    std::string name = a.info.str("CFBundleIconFile");
    if (name.empty()) name = a.info.str("CFBundleIconName");
    if (name.empty()) return L"";
    if (name.size() < 5 || _stricmp(name.c_str() + name.size() - 5, ".icns")) name += ".icns";
    std::wstring icon_path;
    std::string icns;
    if (!resolve_inside_dir(a.path + L"\\Contents\\Resources", name, icon_path) || !read_file(icon_path, icns)) return L"";
    std::string ico = icns_to_ico(icns); if (ico.empty()) return L"";
    std::wstring out = data_dir(L"icons") + L"\\" + safe_name(a.id) + L".ico";
    return write_file(out, ico) ? out : L"";
}

/* ======================================================================= registry (current user only) */
static void reg_set(HKEY root, const std::wstring &key, const wchar_t *name, const std::wstring &val) {
    HKEY h; if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr)) return;
    RegSetValueExW(h, name, 0, REG_SZ, (const BYTE *)val.c_str(), (DWORD)((val.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
}
static void reg_dword(HKEY root, const std::wstring &key, const wchar_t *name, DWORD v) {
    HKEY h; if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr)) return;
    RegSetValueExW(h, name, 0, REG_DWORD, (const BYTE *)&v, sizeof v); RegCloseKey(h);
}
static std::wstring reg_get(HKEY root, const std::wstring &key, const wchar_t *name) {
    wchar_t buf[4096]; DWORD sz = sizeof buf;
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ, nullptr, buf, &sz)) return L"";
    return buf;
}
static std::wstring exe_path() { wchar_t b[MAX_PATH * 2]; GetModuleFileNameW(nullptr, b, MAX_PATH * 2); return b; }
static std::wstring launcher() { /* scionw.exe (no console window) next to scion.exe */
    std::wstring e = exe_path(), w = e.substr(0, e.find_last_of(L'\\')) + L"\\scionw.exe";
    return GetFileAttributesW(w.c_str()) != INVALID_FILE_ATTRIBUTES ? w : e;
}
static std::vector<std::string> document_extensions(const App &a) {
    std::vector<std::string> out;
    const PVal *types = a.info.get("CFBundleDocumentTypes");
    if (!types || types->t != PVal::ARR) return out;
    for (auto &t : types->a) {
        const PVal *exts = t.get("CFBundleTypeExtensions");
        if (!exts || exts->t != PVal::ARR) continue;
        for (auto &e : exts->a) {
            if (e.t != PVal::STR || e.s.empty() || e.s == "*") continue;
            bool ok = true;
            for (unsigned char c : e.s) if (!isalnum(c) && c != '-' && c != '_' && c != '+') { ok = false; break; }
            if (!ok) continue;
            bool have = false; for (auto &o : out) have |= !_stricmp(o.c_str(), e.s.c_str());
            if (!have) out.push_back(e.s);
        }
    }
    return out;
}
static std::wstring shortcut_path(const std::string &name) {
    wchar_t *pr = nullptr; std::wstring d;
    if (SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &pr) == S_OK) d = pr;
    CoTaskMemFree(pr);
    return d + L"\\" + safe_name(name) + L".lnk";
}
static bool make_shortcut(const std::wstring &lnk, const App &a, const std::wstring &icon) {
    IShellLinkW *sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void **)&sl))) return false;
    sl->SetPath(launcher().c_str());
    sl->SetArguments((L"\"" + a.path + L"\"").c_str());
    sl->SetWorkingDirectory(a.path.substr(0, a.path.find_last_of(L'\\')).c_str());
    sl->SetDescription(widen(a.name).c_str());
    if (!icon.empty()) sl->SetIconLocation(icon.c_str(), 0);
    IPropertyStore *ps = nullptr; /* AppUserModelID: the running app's taskbar button belongs to this shortcut */
    if (SUCCEEDED(sl->QueryInterface(IID_IPropertyStore, (void **)&ps))) {
        std::wstring aumid = widen("scion." + a.id);
        PROPVARIANT pv{}; pv.vt = VT_LPWSTR; pv.pwszVal = aumid.data();
        ps->SetValue(PKEY_AppUserModel_ID, pv); ps->Commit(); ps->Release();
    }
    IPersistFile *pf = nullptr; bool ok = false;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void **)&pf))) { ok = SUCCEEDED(pf->Save(lnk.c_str(), TRUE)); pf->Release(); }
    sl->Release();
    return ok;
}

static int install(const std::wstring &arg) {
    App a;
    if (!load_app(arg, a)) { fprintf(stderr, "scion: %s is not a macOS app (Contents/Info.plist is missing)\n", utf8(arg).c_str()); return 1; }
    if (!valid_bundle_id(a.id)) { fprintf(stderr, "scion: invalid CFBundleIdentifier: %s\n", a.id.c_str()); return 1; }
    std::wstring exe;
    if (!resolve_inside_dir(a.path + L"\\Contents\\MacOS", a.exe, exe)) {
        fprintf(stderr, "scion: invalid or missing executable Contents/MacOS/%s\n", a.exe.c_str()); return 1;
    }
    std::wstring icon = install_icon(a), lnk = shortcut_path(a.name), progid = widen("scion." + a.id);
    std::wstring run = L"\"" + launcher() + L"\" \"" + a.path + L"\"";
    if (!make_shortcut(lnk, a, icon)) { fprintf(stderr, "scion: could not create the shortcut\n"); return 1; }
    /* document types: offered in "Open with", the user's defaults are left alone */
    std::vector<std::string> exts = document_extensions(a);
    std::wstring cls = L"Software\\Classes\\" + progid, list;
    if (!exts.empty()) {
        reg_set(HKEY_CURRENT_USER, cls, nullptr, widen(a.name));
        reg_set(HKEY_CURRENT_USER, cls + L"\\shell\\open\\command", nullptr, run + L" \"%1\"");
        if (!icon.empty()) reg_set(HKEY_CURRENT_USER, cls + L"\\DefaultIcon", nullptr, icon);
        for (auto &e : exts) {
            reg_set(HKEY_CURRENT_USER, L"Software\\Classes\\." + widen(e) + L"\\OpenWithProgids", progid.c_str(), L"");
            list += widen(e) + L";";
        }
    }
    /* Windows' installed apps */
    std::wstring un = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" + progid;
    reg_set(HKEY_CURRENT_USER, un, L"DisplayName", widen(a.name));
    reg_set(HKEY_CURRENT_USER, un, L"DisplayVersion", widen(a.version));
    reg_set(HKEY_CURRENT_USER, un, L"Publisher", L"scion");
    reg_set(HKEY_CURRENT_USER, un, L"InstallLocation", a.path);
    reg_set(HKEY_CURRENT_USER, un, L"UninstallString", L"\"" + exe_path() + L"\" uninstall " + widen(a.id));
    if (!icon.empty()) reg_set(HKEY_CURRENT_USER, un, L"DisplayIcon", icon);
    reg_dword(HKEY_CURRENT_USER, un, L"NoModify", 1); reg_dword(HKEY_CURRENT_USER, un, L"NoRepair", 1);
    /* what uninstall needs */
    std::wstring rec = L"Software\\scion\\Apps\\" + widen(a.id);
    reg_set(HKEY_CURRENT_USER, rec, L"Path", a.path); reg_set(HKEY_CURRENT_USER, rec, L"Shortcut", lnk);
    reg_set(HKEY_CURRENT_USER, rec, L"Icon", icon); reg_set(HKEY_CURRENT_USER, rec, L"Extensions", list);
    reg_set(HKEY_CURRENT_USER, rec, L"Name", safe_name(a.name));
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    printf("%s installed (%s)\n  shortcut: %s\n  icon: %s\n", a.name.c_str(), a.id.c_str(), utf8(lnk).c_str(), icon.empty() ? "(no .icns with PNG images)" : utf8(icon).c_str());
    if (!exts.empty()) { printf("  opens: "); for (auto &e : exts) printf(".%s ", e.c_str()); printf("\n"); }
    return 0;
}
static int uninstall(const std::wstring &arg) {
    std::wstring id = arg;
    App a; if (load_app(arg, a)) id = widen(a.id);
    std::string id_u8 = utf8(id);
    if (!valid_bundle_id(id_u8)) { fprintf(stderr, "scion: invalid CFBundleIdentifier: %s\n", id_u8.c_str()); return 1; }
    std::wstring rec = L"Software\\scion\\Apps\\" + id, progid = L"scion." + id;
    std::wstring lnk = reg_get(HKEY_CURRENT_USER, rec, L"Shortcut");
    if (lnk.empty()) { fprintf(stderr, "scion: %s is not installed\n", id_u8.c_str()); return 1; }
    DeleteFileW(lnk.c_str());
    /* under Wine the shortcut became a .desktop file (winemenubuilder), which Wine leaves behind: remove it too */
    if (GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) {
        std::wstring base; /* Wine hides HOME but gives it as WINEHOMEDIR (\??\Z:\home\user) */
        if (const wchar_t *x = _wgetenv(L"XDG_DATA_HOME")) { base = std::wstring(L"Z:") + x; for (auto &c : base) if (c == L'/') c = L'\\'; }
        else if (const wchar_t *h = _wgetenv(L"WINEHOMEDIR")) { base = h; if (base.rfind(L"\\??\\", 0) == 0) base = base.substr(4); base += L"\\.local\\share"; }
        if (!base.empty()) DeleteFileW((base + L"\\applications\\wine\\Programs\\" + reg_get(HKEY_CURRENT_USER, rec, L"Name") + L".desktop").c_str());
    }
    std::wstring icon = reg_get(HKEY_CURRENT_USER, rec, L"Icon"); if (!icon.empty()) DeleteFileW(icon.c_str());
    std::wstring list = reg_get(HKEY_CURRENT_USER, rec, L"Extensions");
    for (size_t p = 0, q; (q = list.find(L';', p)) != std::wstring::npos; p = q + 1) {
        HKEY h;
        if (!RegOpenKeyExW(HKEY_CURRENT_USER, (L"Software\\Classes\\." + list.substr(p, q - p) + L"\\OpenWithProgids").c_str(), 0, KEY_SET_VALUE, &h)) {
            RegDeleteValueW(h, progid.c_str()); RegCloseKey(h);
        }
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, (L"Software\\Classes\\" + progid).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, (L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" + progid).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, rec.c_str());
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    printf("%s uninstalled (the app itself stays in its folder)\n", id_u8.c_str());
    return 0;
}

/* ======================================================================= scion library: the installed apps, in a window */
#define WIDEN2(s) L##s
#define WIDEN(s) WIDEN2(s)
struct LibEntry { std::wstring id, name, version, path, icon; };
static std::vector<LibEntry> lib_apps() {
    std::vector<LibEntry> out; HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\scion\\Apps", 0, KEY_READ, &h)) return out;
    wchar_t id[512];
    for (DWORD i = 0, n = 512; !RegEnumKeyExW(h, i, id, &n, nullptr, nullptr, nullptr, nullptr); i++, n = 512) {
        std::wstring rec = L"Software\\scion\\Apps\\" + std::wstring(id), un = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\scion." + std::wstring(id);
        LibEntry e; e.id = id; e.path = reg_get(HKEY_CURRENT_USER, rec, L"Path"); e.icon = reg_get(HKEY_CURRENT_USER, rec, L"Icon");
        e.name = reg_get(HKEY_CURRENT_USER, un, L"DisplayName"); if (e.name.empty()) e.name = e.id;
        e.version = reg_get(HKEY_CURRENT_USER, un, L"DisplayVersion");
        out.push_back(e);
    }
    RegCloseKey(h);
    std::sort(out.begin(), out.end(), [](const LibEntry &a, const LibEntry &b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    return out;
}
static int lib_list() {   /* scion library --list: "Name (bundle id)" per line, for scripts and tests */
    for (auto &e : lib_apps()) printf("%s (%s)\n", utf8(e.name).c_str(), utf8(e.id).c_str());
    return 0;
}
/* ======================================================================= scion report: what a bug report needs, in one file */
static std::wstring make_report() {   /* returns the path of the report, saved in the temp folder and also copied to the clipboard */
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    std::wstring path = std::wstring(tmp) + L"scion-report.txt";
    std::string dir = utf8(exe_path()); dir.resize(dir.find_last_of("\\/"));
    fflush(stdout);
    int saved = _dup(1);
    if (!_wfreopen(path.c_str(), L"wb", stdout)) return L"";   /* doctor::run prints: into the report */
    printf("Scion %s\n\n", SCION_VERSION);
    doctor::run(dir);
    printf("\n== Installed apps\n");
    lib_list();
    printf("\n== Latest logs (%%LOCALAPPDATA%%\\scion\\logs, the last 4 KB of each)\n");
    std::wstring logs = data_dir(L"logs"); WIN32_FIND_DATAW fd;
    std::vector<std::pair<FILETIME, std::wstring>> files;
    if (HANDLE h = FindFirstFileW((logs + L"\\*.log").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
        do files.push_back({fd.ftLastWriteTime, fd.cFileName}); while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(files.begin(), files.end(), [](auto &a, auto &b) { return CompareFileTime(&a.first, &b.first) > 0; });
    for (size_t i = 0; i < files.size() && i < 3; i++) {
        std::string t; read_file(logs + L"\\" + files[i].second, t);
        if (t.size() > 4096) t = t.substr(t.size() - 4096);
        printf("\n-- %s\n%s\n", utf8(files[i].second).c_str(), t.c_str());
    }
    fflush(stdout); _dup2(saved, 1); _close(saved);   /* stdout is the console (or pipe) again */
    std::string all; read_file(path, all);
    std::wstring w = widen(all);
    if (OpenClipboard(nullptr)) {
        EmptyClipboard();
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
        if (g) { memcpy(GlobalLock(g), w.c_str(), (w.size() + 1) * sizeof(wchar_t)); GlobalUnlock(g); SetClipboardData(CF_UNICODETEXT, g); }
        CloseClipboard();
    }
    return path;
}

/* the tag of the newest release ("0.4.2"), from GitHub's API; "" when it cannot be read. Only on the user's click. */
static std::string latest_release() {
    std::string body;
    HINTERNET s = WinHttpOpen(L"Scion", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", L"/repos/inigo99/scion/releases/latest", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
        DWORD n; char buf[4096];
        while (WinHttpReadData(r, buf, sizeof buf, &n) && n && body.size() < (1 << 20)) body.append(buf, n);
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    size_t p = body.find("\"tag_name\""); if (p == std::string::npos) return "";
    p = body.find('"', body.find(':', p) + 1); if (p == std::string::npos) return "";
    size_t q = body.find('"', p + 1); if (q == std::string::npos) return "";
    std::string tag = body.substr(p + 1, q - p - 1);
    return !tag.empty() && tag[0] == 'v' ? tag.substr(1) : tag;
}
/* "0.4.10" > "0.4.9": numbers, not text */
static bool version_newer(const std::string &a, const std::string &b) {
    for (size_t i = 0, j = 0; i < a.size() || j < b.size();) {
        long x = 0, y = 0;
        while (i < a.size() && a[i] != '.') x = x * 10 + (isdigit((unsigned char)a[i]) ? a[i] - '0' : 0), i++;
        while (j < b.size() && b[j] != '.') y = y * 10 + (isdigit((unsigned char)b[j]) ? b[j] - '0' : 0), j++;
        i++; j++;
        if (x != y) return x > y;
    }
    return false;
}
namespace lib {
enum { ID_LIST = 1, ID_RUN, ID_ADD, ID_FILE, ID_REMOVE, ID_UPDATE, ID_REPORT };
static HWND list, btn[6], hint;
static HIMAGELIST images;
static std::vector<LibEntry> apps;

static void fill(const std::wstring &select = L"") {
    ListView_DeleteAllItems(list);
    if (images) ImageList_Destroy(images);
    images = ImageList_Create(32, 32, ILC_COLOR32 | ILC_MASK, 8, 8);
    ListView_SetImageList(list, images, LVSIL_NORMAL);
    apps = lib_apps();
    int sel = 0;
    for (size_t i = 0; i < apps.size(); i++) {
        HICON ic = apps[i].icon.empty() ? nullptr : (HICON)LoadImageW(nullptr, apps[i].icon.c_str(), IMAGE_ICON, 32, 32, LR_LOADFROMFILE);
        int img = ImageList_AddIcon(images, ic ? ic : LoadIconW(nullptr, MAKEINTRESOURCEW(32512)));
        if (ic) DestroyIcon(ic);
        LVITEMW it{}; it.mask = LVIF_TEXT | LVIF_IMAGE; it.iItem = (int)i; it.iImage = img; it.pszText = (wchar_t *)apps[i].name.c_str();
        ListView_InsertItem(list, &it);
        if (apps[i].id == select) sel = (int)i;
    }
    if (!apps.empty()) ListView_SetItemState(list, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ShowWindow(hint, apps.empty() ? SW_SHOW : SW_HIDE);
    ShowWindow(list, apps.empty() ? SW_HIDE : SW_SHOW);
}
static int selected() { return ListView_GetNextItem(list, -1, LVNI_SELECTED); }
static void run(const std::wstring &path) {
    std::wstring cmd = L"\"" + launcher() + L"\" \"" + path + L"\"";
    STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    else MessageBoxW(nullptr, tr(L"Scion could not start the app.").c_str(), L"Scion", MB_ICONERROR);
}
static std::wstring browse(HWND w, const wchar_t *title, bool files) {
    wchar_t name[MAX_PATH] = L"", path[MAX_PATH * 2] = L"";
    BROWSEINFOW bi{}; bi.hwndOwner = w; bi.pszDisplayName = name; bi.lpszTitle = title;
    bi.ulFlags = BIF_NEWDIALOGSTYLE | (files ? BIF_BROWSEINCLUDEFILES : 0);
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return L"";
    bool ok = SHGetPathFromIDListW(pidl, path); CoTaskMemFree(pidl);
    return ok ? path : L"";
}
static void on_run() { int i = selected(); if (i >= 0 && i < (int)apps.size()) run(apps[i].path); }
static void on_add(HWND w) {
    std::wstring p = browse(w, tr(L"Choose an App.app folder, or a .zip or .pkg that has one, to add to your apps").c_str(), true);
    if (p.empty()) return;
    {   /* a .zip or .pkg: unpack it, and add the App.app inside */
        std::string app, err; int u = mw_unpack_archive(utf8(p), app, err);
        if (u < 0) { MessageBoxW(w, (tr(L"Scion could not add it:\n\n") + widen(err)).c_str(), L"Scion", MB_ICONERROR); return; }
        if (u > 0) p = widen(app);
    }
    App a;
    if (!load_app(p, a) || install(p)) {
        std::string why = mw_why_not(utf8(p));
        MessageBoxW(w, (tr(L"Scion could not add it:\n\n") + widen(why)).c_str(), L"Scion", MB_ICONERROR);
        return;
    }
    fill(widen(a.id));
}
static void on_remove(HWND w) {
    int i = selected(); if (i < 0 || i >= (int)apps.size()) return;
    if (MessageBoxW(w, trf(L"Remove %s from the Start menu and Windows' installed apps?\n\nThe app itself stays in its folder.", {apps[i].name}).c_str(),
                    L"Scion", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    uninstall(apps[i].id);
    fill();
}
static void on_update(HWND w) {
    SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32514)));   /* the hourglass while GitHub answers */
    std::string v = latest_release();
    if (v.empty()) { MessageBoxW(w, tr(L"Could not reach GitHub to look for a new version. Check your connection and try again.").c_str(), L"Scion", MB_ICONWARNING); return; }
    if (!version_newer(v, SCION_VERSION)) { MessageBoxW(w, trf(L"Scion %s is up to date (the newest release is %s).", {WIDEN(SCION_VERSION), widen(v)}).c_str(), L"Scion", MB_ICONINFORMATION); return; }
    if (MessageBoxW(w, trf(L"Scion %s is out (you have %s).\n\nOpen the download page? Download only from there, and check the file against SHA256SUMS.", {widen(v), WIDEN(SCION_VERSION)}).c_str(),
                    L"Scion", MB_YESNO | MB_ICONINFORMATION) == IDYES)
        ShellExecuteW(w, L"open", L"https://github.com/inigo99/scion/releases/latest", nullptr, nullptr, SW_SHOWNORMAL);
}
static void on_report(HWND w) {
    std::wstring p = make_report();
    if (p.empty()) { MessageBoxW(w, tr(L"Could not write the report.").c_str(), L"Scion", MB_ICONERROR); return; }
    if (MessageBoxW(w, trf(L"A report with Scion's version, the checks of \"scion doctor\", your apps and the latest logs is copied to the clipboard and saved as\n%s"
                            L"\n\nIt includes folder paths (and so your Windows user name): read it before you post it.\n\nOpen the page to report a problem, to paste it there?", {p}).c_str(),
                    L"Scion", MB_YESNO | MB_ICONINFORMATION) == IDYES)
        ShellExecuteW(w, L"open", L"https://github.com/inigo99/scion/issues/new/choose", nullptr, nullptr, SW_SHOWNORMAL);
}
static void layout(HWND w) {
    RECT r; GetClientRect(w, &r);
    int m = 10, bh = 28, bw = (r.right - 7 * m) / 6, y = r.bottom - m - bh;
    MoveWindow(list, m, m, r.right - 2 * m, y - 2 * m, TRUE);
    MoveWindow(hint, m, m, r.right - 2 * m, y - 2 * m, TRUE);
    for (int k = 0; k < 6; k++) MoveWindow(btn[k], m + k * (bw + m), y, bw, bh, TRUE);
}
static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_RUN: on_run(); return 0;
        case ID_ADD: on_add(w); return 0;
        case ID_FILE: { std::wstring p = browse(w, tr(L"Choose a macOS program or App.app to run once").c_str(), true); if (!p.empty()) run(p); return 0; }
        case ID_REMOVE: on_remove(w); return 0;
        case ID_UPDATE: on_update(w); return 0;
        case ID_REPORT: on_report(w); return 0;
        }
        break;
    case WM_NOTIFY:
        if (((NMHDR *)lp)->idFrom == ID_LIST && ((NMHDR *)lp)->code == NM_DBLCLK) { on_run(); return 0; }
        break;
    case WM_SIZE: layout(w); return 0;
    case WM_DROPFILES: {   /* an App.app or a program dropped on the window runs */
        wchar_t f[MAX_PATH * 2]; if (DragQueryFileW((HDROP)wp, 0, f, MAX_PATH * 2)) run(f);
        DragFinish((HDROP)wp); return 0; }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}
}  // namespace lib

/* the window: Run, Add an app..., Run a file once..., Remove; double click runs; an App.app dropped on it runs */
int mw_library() {
    DWORD pid[2];
    if (GetConsoleProcessList(pid, 2) <= 1) FreeConsole();   /* double-clicked: no console window behind it */
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX cc{sizeof cc, ICC_LISTVIEW_CLASSES}; InitCommonControlsEx(&cc);
    WNDCLASSW wc{}; wc.lpfnWndProc = lib::proc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"ScionLibrary";
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(WS_EX_ACCEPTFILES, L"ScionLibrary", (std::wstring(L"Scion " WIDEN(SCION_VERSION)) + tr(L" - your macOS apps")).c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 860, 460,
                             nullptr, nullptr, wc.hInstance, nullptr);
    lib::list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_ICON | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, 0, 0, 0, 0, w, (HMENU)lib::ID_LIST, wc.hInstance, nullptr);
    lib::hint = CreateWindowExW(0, L"STATIC", tr(L"No apps yet.\n\nChoose \"Add an app...\" and pick an App.app folder: it gets a Start menu entry and shows up here.\n"
                                L"Or \"Run a file once...\" to run a program without adding it.\nYou can also drop an App.app on this window.").c_str(), WS_CHILD, 0, 0, 0, 0, w, nullptr, wc.hInstance, nullptr);
    const wchar_t *labels[6] = {L"Run", L"Add an app...", L"Run a file once...", L"Remove", L"Check for updates", L"Report a problem"};
    const int ids[6] = {lib::ID_RUN, lib::ID_ADD, lib::ID_FILE, lib::ID_REMOVE, lib::ID_UPDATE, lib::ID_REPORT};
    for (int k = 0; k < 6; k++) lib::btn[k] = CreateWindowExW(0, L"BUTTON", tr(labels[k]).c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | (k == 0 ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON), 0, 0, 0, 0, w, (HMENU)(INT_PTR)ids[k], wc.hInstance, nullptr);
    HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    for (HWND c : {lib::list, lib::hint, lib::btn[0], lib::btn[1], lib::btn[2], lib::btn[3], lib::btn[4], lib::btn[5]}) SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
    lib::layout(w); lib::fill();
    ShowWindow(w, SW_SHOW);
    { /* the first words a new user hears: what is missing, and (once) what only Metal apps need */
        std::string dir = utf8(exe_path()); dir.resize(dir.find_last_of("\\/"));
        std::string p = doctor::first_run_problem(dir);
        if (!p.empty()) MessageBoxW(w, tr(widen(p)).c_str(), L"Scion", MB_ICONWARNING);
        else if (reg_get(HKEY_CURRENT_USER, L"Software\\scion\\Notices", L"vulkan").empty()) {
            std::string n = doctor::first_run_vulkan_note();
            if (!n.empty()) MessageBoxW(w, tr(widen(n)).c_str(), L"Scion", MB_ICONINFORMATION);
            reg_set(HKEY_CURRENT_USER, L"Software\\scion\\Notices", L"vulkan", L"1");
        }
    }
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { if (!IsDialogMessageW(w, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); } }
    return 0;
}

/* scion install|uninstall ...: handled here, before any guest is loaded */
bool mw_subcommand(int argc, wchar_t **argv, int *rc) {
    if (!wcscmp(argv[1], L"doctor")) {   /* what Scion needs on this machine */
        wchar_t w[MAX_PATH]; GetModuleFileNameW(nullptr, w, MAX_PATH);
        std::string s = utf8(w);
        *rc = doctor::run(s.substr(0, s.find_last_of("\\/")));
        return true;
    }
    if (!wcscmp(argv[1], L"version") || !wcscmp(argv[1], L"--version")) { printf("scion %s\n", SCION_VERSION); *rc = 0; return true; }
    if (!wcscmp(argv[1], L"report")) {   /* a bug report's facts, in a file and on the clipboard */
        std::wstring p = make_report();
        if (p.empty()) { fprintf(stderr, "scion: could not write the report\n"); *rc = 1; return true; }
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        printf("Report saved as %s and copied to the clipboard. It includes folder paths (and your Windows user name): read it before you post it.\n", utf8(p).c_str());
        *rc = 0; return true;
    }
    if (!wcscmp(argv[1], L"library")) { *rc = argc > 2 && !wcscmp(argv[2], L"--list") ? lib_list() : mw_library(); return true; }
    if (!wcscmp(argv[1], L"bundle")) {
        std::vector<std::string> args; for (int i = 2; i < argc; i++) args.push_back(utf8(argv[i]));
        *rc = mw_make_bundle(args); return true;
    }
    bool ins = !wcscmp(argv[1], L"install");
    bool des = !wcscmp(argv[1], L"uninstall");
    if (!ins && !des) return false;
    if (argc < 3) { fprintf(stderr, "usage: scion %s <App.app>%s\n", ins ? "install" : "uninstall", ins ? "" : " | <bundle id>"); *rc = 2; return true; }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    *rc = ins ? install(argv[2]) : uninstall(argv[2]);
    CoUninitialize();
    return true;
}
