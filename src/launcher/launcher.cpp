// Slender Online launcher v0.2.0 (own code). GUI subsystem, no console.
// - small dark config/start window (resolution incl. virtual ultrawide, windowed/borderless/
//   fullscreen, frame-rate cap, PLAY on Enter, Options overlay with "defer updates")
// - DPI aware (PerMonitorV2 manifest + SetProcessDpiAwarenessContext)
// - starts the Unity game suspended, injects slender_mod.dll, waits, passes on the exit code
// - self-updater (GitHub releases of patatties/slender-online), state in My Games\Slender
#include "update.h"
#include "../common/log.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <bcrypt.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cstring>

#ifndef MOD_VERSION
#define MOD_VERSION "0.0.0-dev"
#endif
static const wchar_t* kVanillaExe = L"Slender - The Eight Pages.exe";
static const char* kVanillaSha = "ce78bd4d359a3883eb9e3a0c75b8af2d48369269e92309f7a5bb34eb77040a7c";

// ----------------------------------------------------------------- helpers ----
static std::wstring g_selfPath, g_exeDir, g_stateDir;

static std::wstring ModulePathW() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    return std::wstring(buf, n);
}
static std::wstring DirOf(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : p.substr(0, pos);
}
static std::wstring FileNameOf(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? p : p.substr(pos + 1);
}
static void MakeDirs(const std::wstring& dir) {
    std::wstring cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if (dir[i] == L'\\' || dir[i] == L'/' || i + 1 == dir.size()) {
            if (cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
        }
    }
}
static bool FileExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static std::wstring DocumentsDir() {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p)) && p) out = p;
    if (p) CoTaskMemFree(p);
    if (out.empty()) {
        wchar_t buf[MAX_PATH];
        if (GetEnvironmentVariableW(L"USERPROFILE", buf, MAX_PATH)) out = std::wstring(buf) + L"\\Documents";
    }
    return out;
}
static std::wstring Quote(const std::wstring& s) {
    std::wstring r = L"\"";
    for (wchar_t c : s) { if (c == L'"') r += L'\\'; r.push_back(c); }
    r += L"\"";
    return r;
}
static std::string Sha256File(const std::wstring& p) {
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32] = {};
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
              BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    if (ok) {
        std::vector<unsigned char> buf(1 << 16);
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(f, buf.data(), (DWORD)buf.size(), &got, nullptr)) { ok = false; break; }
            if (!got) break;
            if (BCryptHashData(hash, buf.data(), got, 0) != 0) { ok = false; break; }
        }
        if (ok) BCryptFinishHash(hash, digest, sizeof(digest), 0);
        BCryptDestroyHash(hash);
    }
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    if (!ok) return {};
    char hex[65];
    for (int i = 0; i < 32; ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return std::string(hex, 64);
}
static bool CoreVersion(std::wstring s, int v[3]) {
    if (!s.empty() && (s[0] == L'v' || s[0] == L'V')) s = s.substr(1);
    return swscanf(s.c_str(), L"%d.%d.%d", &v[0], &v[1], &v[2]) == 3;
}
static int CompareCore(const int a[3], const int b[3]) {
    for (int i = 0; i < 3; ++i) if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    return 0;
}

// ------------------------------------------------------------------ options --
struct Args {
    std::wstring game, dll, logPath, shotsDir, shotAt, updateApi;
    std::wstring state;
    std::wstring vfsExe;    // repack route: serve vanilla files from this exe (--vfs-exe)
    int runSeconds = 0;
    int mode = -1;          // 0 windowed, 1 borderless, 2 fullscreen
    bool resGiven = false; int resW = 0, resH = 0;
    std::wstring fps;       // refresh / off / 60 / 100 / 144
    bool fpsGiven = false;
    bool test = false, park = false, mute = false, noInput = false, noLogFile = false, d3d9ex = false;
    bool noUi = false, updateOnly = false, noUpdate = false, afterUpdate = false, deferUpdate = false;
    std::wstring uiShot, uiScreen = L"main";
    bool uiPark = false;
    std::vector<std::wstring> rawArgs;
};
static bool ParseRes(const std::wstring& s, int* w, int* h) {
    int a = 0, b = 0;
    if (swscanf(s.c_str(), L"%dx%d", &a, &b) == 2 && a >= 320 && b >= 200) { *w = a; *h = b; return true; }
    return false;
}
static bool ParseArgs(int argc, wchar_t** argv, Args& a) {
    for (int i = 1; i < argc; ++i) {
        std::wstring s = argv[i];
        a.rawArgs.push_back(s);
        // The value is part of the original argv too: the updater restarts this exe with all of it.
        auto next = [&]() -> std::wstring { std::wstring v = (i + 1 < argc) ? argv[++i] : L""; a.rawArgs.push_back(v); return v; };
        if (s == L"--game") a.game = next();
        else if (s == L"--dll") a.dll = next();
        else if (s == L"--log") a.logPath = next();
        else if (s == L"--state") a.state = next();
        else if (s == L"--shots") a.shotsDir = next();
        else if (s == L"--shot-at") a.shotAt = next();
        else if (s == L"--run-seconds") a.runSeconds = _wtoi(next().c_str());
        else if (s == L"--res") { if (!ParseRes(next(), &a.resW, &a.resH)) return false; a.resGiven = true; }
        else if (s == L"--mode") { std::wstring m = next(); if (m == L"windowed") a.mode = 0; else if (m == L"borderless") a.mode = 1; else if (m == L"fullscreen") a.mode = 2; else return false; }
        else if (s == L"--windowed") a.mode = 0;
        else if (s == L"--borderless") a.mode = 1;
        else if (s == L"--fullscreen") a.mode = 2;
        else if (s == L"--fps") { a.fps = next(); a.fpsGiven = true; }
        else if (s == L"--test") a.test = true;
        else if (s == L"--park") a.park = true;
        else if (s == L"--mute") a.mute = true;
        else if (s == L"--no-input-capture") a.noInput = true;
        else if (s == L"--no-logfile") a.noLogFile = true;
        else if (s == L"--d3d9ex") a.d3d9ex = true;
        else if (s == L"--no-ui") a.noUi = true;
        else if (s == L"--update-only") a.updateOnly = true;
        else if (s == L"--no-update") a.noUpdate = true;
        else if (s == L"--after-update") a.afterUpdate = true;
        else if (s == L"--defer-update") a.deferUpdate = true;
        else if (s == L"--update-api") a.updateApi = next();
        else if (s == L"--vfs-exe") a.vfsExe = next();
        else if (s == L"--ui-shot") a.uiShot = next();
        else if (s == L"--ui-screen") a.uiScreen = next();
        else if (s == L"--ui-park") a.uiPark = true;
        else if (s.rfind(L"--", 0) != 0 && a.game.empty()) a.game = s;
    }
    return true;
}

// ----------------------------------------------------------------- settings --
struct Settings {
    int resW = 1920, resH = 1080;
    int mode = 0;                 // 0 windowed, 1 borderless, 2 fullscreen
    std::wstring fps = L"refresh"; // refresh / 60 / 100 / 144 / off
    bool deferUpdates = false;
};
static std::wstring IniPath() { return g_stateDir + L"\\config\\launcher.ini"; }
static Settings LoadSettings() {
    Settings s;
    wchar_t buf[64] = L"";
    GetPrivateProfileStringW(L"display", L"res", L"", buf, 64, IniPath().c_str());
    int w = 0, h = 0;
    if (buf[0] && ParseRes(buf, &w, &h)) { s.resW = w; s.resH = h; } else {
        DEVMODEW dm{}; dm.dmSize = sizeof dm;
        if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth >= 320) {
            s.resW = (int)dm.dmPelsWidth;
            s.resH = (int)dm.dmPelsHeight;
        }
    }
    GetPrivateProfileStringW(L"display", L"mode", L"windowed", buf, 64, IniPath().c_str());
    if (_wcsicmp(buf, L"borderless") == 0) s.mode = 1;
    else if (_wcsicmp(buf, L"fullscreen") == 0) s.mode = 2;
    else s.mode = 0;
    GetPrivateProfileStringW(L"display", L"fps", L"refresh", buf, 64, IniPath().c_str());
    s.fps = buf[0] ? buf : L"refresh";
    s.deferUpdates = GetPrivateProfileIntW(L"update", L"defer", 0, IniPath().c_str()) != 0;
    return s;
}
static void SaveSettings(const Settings& s) {
    MakeDirs(DirOf(IniPath()));
    wchar_t buf[64];
    swprintf(buf, 64, L"%dx%d", s.resW, s.resH);
    WritePrivateProfileStringW(L"display", L"res", buf, IniPath().c_str());
    const wchar_t* m = s.mode == 1 ? L"borderless" : s.mode == 2 ? L"fullscreen" : L"windowed";
    WritePrivateProfileStringW(L"display", L"mode", m, IniPath().c_str());
    WritePrivateProfileStringW(L"display", L"fps", s.fps.c_str(), IniPath().c_str());
    WritePrivateProfileStringW(L"update", L"defer", s.deferUpdates ? L"1" : L"0", IniPath().c_str());
    Log("settings saved: res=%ls mode=%ls fps=%ls defer=%d", buf, m, s.fps.c_str(), s.deferUpdates ? 1 : 0);
}

// -------------------------------------------------------------------- GUI ----
namespace gui {

struct ResItem { int w, h; bool virtualMode; };

static const wchar_t* kClass = L"SlenderModLauncherWnd";
static HWND g_hwnd = nullptr;
static int g_screen = 0; // 0 main, 1 options, 2 resolution list
static Settings g_set;
static std::vector<ResItem> g_modes;
static int g_resIdx = 0;
static int g_fpsIdx = 0;
static const wchar_t* kFpsVals[] = {L"refresh", L"60", L"100", L"144", L"off"};
static int g_focus = 0;
static int g_hover = 0;
static bool g_play = false;
static int g_dpi = 96;
static int g_hoverMode = -1;

enum {
    ID_NONE = 0, ID_PLAY = 1, ID_OPTIONS = 2, ID_CLOSE = 3,
    ID_RES_PREV = 4, ID_RES_NEXT = 5,
    ID_MODE0 = 6, ID_MODE1 = 7, ID_MODE2 = 8,
    ID_FPS_PREV = 9, ID_FPS_NEXT = 10,
    ID_OPT_DEFER = 11, ID_OPT_BACK = 12,
    ID_RESLIST_BASE = 100
};
struct Hit { RECT r; int id; };
static std::vector<Hit> g_hits;

static int S(int px) { return MulDiv(px, g_dpi, 96); }
// PerMonitorV2: the process owns its scaling, so query the real DPI (200% = 192 on Peter's 4K laptop)
// and lay the 520x360 logical window out in device pixels (crisp, not bitmap-stretched).
static int SystemDpi() {
    HMODULE user = GetModuleHandleW(L"user32.dll");
    if (user) {
        typedef UINT (WINAPI* GetDpiForSystem_t)(void);
        auto g = reinterpret_cast<GetDpiForSystem_t>(GetProcAddress(user, "GetDpiForSystem"));
        if (g) { UINT d = g(); if (d >= 96) return (int)d; }
    }
    HDC dc = GetDC(nullptr);
    int d = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(nullptr, dc);
    return d >= 96 ? d : 96;
}
static int WindowDpi(HWND h) {
    HMODULE user = GetModuleHandleW(L"user32.dll");
    if (user) {
        typedef UINT (WINAPI* GetDpiForWindow_t)(HWND);
        auto g = reinterpret_cast<GetDpiForWindow_t>(GetProcAddress(user, "GetDpiForWindow"));
        if (g && h) { UINT d = g(h); if (d >= 96) return (int)d; }
    }
    return SystemDpi();
}
static bool g_parkUi = false;
static void AddHit(int x, int y, int w, int h, int id) {
    Hit hit;
    hit.r = {S(x), S(y), S(x + w), S(y + h)};
    hit.id = id;
    g_hits.push_back(hit);
}
static int HitTest(POINT pt) {
    for (auto it = g_hits.rbegin(); it != g_hits.rend(); ++it)
        if (PtInRect(&it->r, pt)) return it->id;
    return ID_NONE;
}
static int RefreshHz() {
    DEVMODEW dm{}; dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30)
        return (int)dm.dmDisplayFrequency;
    return 60;
}
static void BuildModeList(const Settings& s) {
    g_modes.clear();
    // Which of the curated modes the monitor really supports.
    std::vector<std::pair<int, int>> supported;
    DEVMODEW dm{};
    for (int i = 0;; ++i) {
        dm = DEVMODEW{};
        dm.dmSize = sizeof dm;
        if (!EnumDisplaySettingsW(nullptr, (DWORD)i, &dm)) break;
        if (dm.dmBitsPerPel >= 16) supported.push_back({(int)dm.dmPelsWidth, (int)dm.dmPelsHeight});
    }
    auto isSupported = [&](int w, int h) {
        for (auto& p : supported) if (p.first == w && p.second == h) return true;
        return false;
    };
    static const int curated[][2] = {{1280, 720}, {1600, 900}, {1920, 1080}, {1920, 1200}, {2560, 1080},
                                     {2560, 1440}, {3440, 1440}, {3840, 1600}, {3840, 2160}};
    for (auto& c : curated) g_modes.push_back({c[0], c[1], !isSupported(c[0], c[1])});
    // Add the current desktop resolution when it is not one of the curated modes.
    DEVMODEW dmCur{};
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dmCur) && dmCur.dmPelsWidth >= 320) {
        bool found = false;
        for (auto& m : g_modes) if (m.w == (int)dmCur.dmPelsWidth && m.h == (int)dmCur.dmPelsHeight) found = true;
        if (!found) g_modes.push_back({(int)dmCur.dmPelsWidth, (int)dmCur.dmPelsHeight, false});
    }
    std::sort(g_modes.begin(), g_modes.end(), [](const ResItem& a, const ResItem& b) {
        long long aa = (long long)a.w * a.h, bb = (long long)b.w * b.h;
        return aa != bb ? aa < bb : a.w < b.w;
    });
    g_resIdx = 0;
    bool foundRes = false;
    for (size_t i = 0; i < g_modes.size(); ++i)
        if (g_modes[i].w == s.resW && g_modes[i].h == s.resH) { g_resIdx = (int)i; foundRes = true; break; }
    if (!foundRes) {
        g_modes.push_back({s.resW, s.resH, false});
        g_resIdx = (int)g_modes.size() - 1;
        std::sort(g_modes.begin(), g_modes.end(), [](const ResItem& a, const ResItem& b) {
            long long aa = (long long)a.w * a.h, bb = (long long)b.w * b.h;
            return aa != bb ? aa < bb : a.w < b.w;
        });
        for (size_t i = 0; i < g_modes.size(); ++i)
            if (g_modes[i].w == s.resW && g_modes[i].h == s.resH) { g_resIdx = (int)i; break; }
    }
    g_fpsIdx = 0;
    for (int i = 0; i < 5; ++i) if (s.fps == kFpsVals[i]) g_fpsIdx = i;
}

struct Fonts { HFONT title, sub, label, value, small, play; } g_f;
static void DestroyFonts() {
    for (HFONT* f : {&g_f.title, &g_f.sub, &g_f.label, &g_f.value, &g_f.small, &g_f.play}) if (*f) { DeleteObject(*f); *f = nullptr; }
}
static void CreateFonts() {
    DestroyFonts();
    g_f.title = CreateFontW(-S(38), 0, 0, 0, FW_NORMAL, FALSE, TRUE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Georgia");
    g_f.sub = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                          ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_f.label = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_f.value = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_f.small = CreateFontW(-S(10), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                            ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_f.play = CreateFontW(-S(17), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                           ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

static COLORREF C_BG = RGB(6, 6, 7), C_TXT = RGB(232, 232, 232), C_DIM = RGB(118, 118, 120), C_LINE = RGB(38, 38, 41), C_BOX = RGB(74, 74, 78);

static void Txt(HDC dc, const std::wstring& s, int x, int y, int w, int h, HFONT f, COLORREF c, UINT align = DT_LEFT | DT_SINGLELINE | DT_VCENTER) {
    HGDIOBJ old = SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    RECT r{S(x), S(y), S(x + w), S(y + h)};
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, align);
    SelectObject(dc, old);
}
static void Frame(HDC dc, int x, int y, int w, int h, COLORREF c, int bw = 1) {
    HPEN pen = CreatePen(PS_SOLID, S(bw), c);
    HGDIOBJ old = SelectObject(dc, pen);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, S(x), S(y), S(x + w), S(y + h));
    SelectObject(dc, old); SelectObject(dc, ob);
    DeleteObject(pen);
}
static std::wstring ResText(const ResItem& r) {
    wchar_t b[48];
    swprintf(b, 48, L"%d \u00D7 %d", r.w, r.h);
    return b;
}
static std::wstring FpsText(int idx) {
    if (idx == 0) { wchar_t b[64]; swprintf(b, 64, L"MONITOR REFRESH (%d HZ)", RefreshHz()); return b; }
    if (idx == 4) return L"OFF";
    return std::wstring(kFpsVals[idx]) + L" FPS";
}

static void Paint(HDC dc, int cw, int ch) {
    g_hits.clear();
    HBRUSH bg = CreateSolidBrush(C_BG);
    RECT full{0, 0, cw, ch};
    FillRect(dc, &full, bg);
    DeleteObject(bg);
    Frame(dc, 0, 0, 520, 360, RGB(26, 26, 29));
    SetBkMode(dc, TRANSPARENT);

    if (g_screen == 2) { // resolution list
        Txt(dc, L"RESOLUTION", 42, 26, 300, 24, g_f.label, C_DIM);
        int y = 62;
        for (size_t i = 0; i < g_modes.size(); ++i) {
            bool hov = g_hoverMode == (int)(ID_RESLIST_BASE + i);
            bool sel = (int)i == g_resIdx;
            if (hov) Frame(dc, 34, y - 3, 452, 27, C_LINE);
            Txt(dc, ResText(g_modes[i]), 46, y, 240, 22, g_f.value, sel || hov ? C_TXT : C_DIM);
            if (g_modes[i].virtualMode) Txt(dc, L"virtual", 380, y, 100, 22, g_f.small, RGB(70, 70, 74), DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
            if (sel) Txt(dc, L"\u2022", 34, y, 12, 22, g_f.value, C_TXT);
            AddHit(30, y - 3, 460, 27, (int)(ID_RESLIST_BASE + i));
            y += 29;
            if (y > 322) break;
        }
        Txt(dc, L"ESC  BACK", 42, 328, 200, 20, g_f.small, C_DIM);
        AddHit(30, 322, 460, 30, ID_OPT_BACK);
        return;
    }

    Txt(dc, L"SLENDER", 42, 26, 300, 46, g_f.title, C_TXT);
    {
        wchar_t sub[96];
        swprintf(sub, 96, L"THE EIGHT PAGES   \u00B7   MOD V%hs", MOD_VERSION);
        Txt(dc, sub, 45, 74, 400, 18, g_f.sub, C_DIM);
    }
    // thin separator
    {
        HPEN pen = CreatePen(PS_SOLID, 1, C_LINE);
        HGDIOBJ old = SelectObject(dc, pen);
        MoveToEx(dc, S(42), S(102), nullptr);
        LineTo(dc, S(478), S(102));
        SelectObject(dc, old);
        DeleteObject(pen);
    }
    // close X
    Txt(dc, L"\u00D7", 478, 14, 26, 26, g_f.value, g_hover == ID_CLOSE ? C_TXT : C_DIM, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    AddHit(476, 12, 30, 30, ID_CLOSE);

    if (g_screen == 1) { // options overlay
        Txt(dc, L"OPTIONS", 42, 122, 300, 24, g_f.label, C_DIM);
        Txt(dc, L"Defer updates", 42, 170, 220, 28, g_f.value, C_TXT);
        {
            bool on = g_set.deferUpdates;
            Frame(dc, 366, 170, 112, 28, g_hover == ID_OPT_DEFER ? C_TXT : C_BOX);
            Txt(dc, on ? L"ON" : L"OFF", 366, 170, 112, 28, g_f.value, on ? C_TXT : C_DIM, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
            AddHit(366, 170, 112, 28, ID_OPT_DEFER);
        }
        Txt(dc, L"skip GitHub check at start", 42, 200, 300, 20, g_f.small, C_DIM);
        {
            std::wstring cfg = L"Config: " + IniPath();
            Txt(dc, cfg, 42, 240, 436, 20, g_f.small, RGB(74, 74, 78));
        }
        Frame(dc, 180, 286, 160, 36, g_hover == ID_OPT_BACK ? C_TXT : C_BOX);
        Txt(dc, L"BACK", 180, 286, 160, 36, g_f.value, C_TXT, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        AddHit(180, 286, 160, 36, ID_OPT_BACK);
        Txt(dc, L"ENTER = PLAY   \u00B7   ESC = CLOSE", 42, 330, 436, 18, g_f.small, RGB(70, 70, 72), DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        return;
    }

    // main screen rows
    Txt(dc, L"RESOLUTION", 42, 126, 150, 34, g_f.label, C_DIM);
    Frame(dc, 196, 126, 282, 34, g_hover == ID_RES_PREV || g_hover == ID_RES_NEXT ? C_TXT : C_BOX);
    Txt(dc, L"\u2039", 196, 126, 30, 34, g_f.value, g_hover == ID_RES_PREV ? C_TXT : C_DIM, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    Txt(dc, ResText(g_modes[g_resIdx]), 226, 126, 222, 34, g_f.value, C_TXT, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    Txt(dc, L"\u203A", 448, 126, 30, 34, g_f.value, g_hover == ID_RES_NEXT ? C_TXT : C_DIM, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    AddHit(196, 126, 34, 34, ID_RES_PREV);
    AddHit(230, 126, 214, 34, ID_RES_NEXT);
    AddHit(444, 126, 34, 34, ID_RES_NEXT);

    Txt(dc, L"DISPLAY", 42, 174, 150, 34, g_f.label, C_DIM);
    {
        const wchar_t* names[3] = {L"WINDOWED", L"BORDERLESS", L"FULLSCREEN"};
        for (int i = 0; i < 3; ++i) {
            int x = 196 + i * 94;
            bool sel = g_set.mode == i;
            Frame(dc, x, 174, 94, 34, sel ? C_TXT : (g_hover == ID_MODE0 + i ? RGB(130, 130, 134) : C_BOX));
            Txt(dc, names[i], x, 174, 94, 34, g_f.small, sel ? C_TXT : C_DIM, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
            AddHit(x, 174, 94, 34, ID_MODE0 + i);
        }
    }

    Txt(dc, L"FRAME RATE", 42, 222, 150, 34, g_f.label, C_DIM);
    Frame(dc, 196, 222, 282, 34, g_hover == ID_FPS_PREV || g_hover == ID_FPS_NEXT ? C_TXT : C_BOX);
    Txt(dc, L"\u2039", 196, 222, 30, 34, g_f.value, g_hover == ID_FPS_PREV ? C_TXT : C_DIM, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    Txt(dc, FpsText(g_fpsIdx), 226, 222, 222, 34, g_f.value, C_TXT, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    Txt(dc, L"\u203A", 448, 222, 30, 34, g_f.value, g_hover == ID_FPS_NEXT ? C_TXT : C_DIM, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    AddHit(196, 222, 34, 34, ID_FPS_PREV);
    AddHit(230, 222, 214, 34, ID_FPS_NEXT);
    AddHit(444, 222, 34, 34, ID_FPS_NEXT);

    // PLAY
    {
        bool hov = g_hover == ID_PLAY;
        if (hov) {
            HBRUSH b = CreateSolidBrush(RGB(20, 20, 22));
            RECT pr{S(150), S(274), S(370), S(318)};
            FillRect(dc, &pr, b);
            DeleteObject(b);
        }
        Frame(dc, 150, 274, 220, 44, hov ? C_TXT : RGB(170, 170, 174));
        Txt(dc, L"P L A Y", 150, 274, 220, 44, g_f.play, C_TXT, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        AddHit(150, 274, 220, 44, ID_PLAY);
    }
    Txt(dc, L"OPTIONS", 210, 330, 100, 20, g_f.small, g_hover == ID_OPTIONS ? C_TXT : C_DIM, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    AddHit(200, 326, 120, 26, ID_OPTIONS);
}

static void SyncFromUi() {
    g_set.resW = g_modes[g_resIdx].w;
    g_set.resH = g_modes[g_resIdx].h;
    g_set.fps = kFpsVals[g_fpsIdx];
}
static void Activate(int id) {
    if (id != ID_NONE) Log("ui click id=%d screen=%d resIdx=%d mode=%d fpsIdx=%d", id, g_screen, g_resIdx, g_set.mode, g_fpsIdx);
    if (id == ID_CLOSE) { PostMessageW(g_hwnd, WM_CLOSE, 0, 0); return; }
    if (g_screen == 2) {
        if (id >= ID_RESLIST_BASE) { g_resIdx = id - ID_RESLIST_BASE; g_screen = 0; }
        else if (id == ID_OPT_BACK) g_screen = 0;
        return;
    }
    if (g_screen == 1) {
        if (id == ID_OPT_DEFER) g_set.deferUpdates = !g_set.deferUpdates;
        else if (id == ID_OPT_BACK) g_screen = 0;
        else if (id == ID_PLAY) { SyncFromUi(); g_play = true; }
        return;
    }
    switch (id) {
        case ID_PLAY: SyncFromUi(); g_play = true; break;
        case ID_OPTIONS: g_screen = 1; break;
        case ID_RES_PREV: g_resIdx = (g_resIdx + (int)g_modes.size() - 1) % (int)g_modes.size(); break;
        case ID_RES_NEXT: g_resIdx = (g_resIdx + 1) % (int)g_modes.size(); break;
        case ID_MODE0: case ID_MODE1: case ID_MODE2: g_set.mode = id - ID_MODE0; break;
        case ID_FPS_PREV: g_fpsIdx = (g_fpsIdx + 4) % 5; break;
        case ID_FPS_NEXT: g_fpsIdx = (g_fpsIdx + 1) % 5; break;
        default: break;
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_DPICHANGED: { // 0x02E0, moved to a monitor with another scale
            g_dpi = (int)HIWORD(wp);
            if (g_dpi < 96) g_dpi = 96;
            CreateFonts();
            const RECT* pr = reinterpret_cast<const RECT*>(lp);
            if (pr && !g_parkUi)
                SetWindowPos(hwnd, nullptr, pr->left, pr->top, pr->right - pr->left, pr->bottom - pr->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc; GetClientRect(hwnd, &rc);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
            HGDIOBJ old = SelectObject(mem, bmp);
            Paint(mem, rc.right, rc.bottom);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
            ScreenToClient(hwnd, &pt);
            return HitTest(pt) != ID_NONE ? HTCLIENT : HTCAPTION;
        }
        case WM_MOUSEMOVE: {
            POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
            int id = HitTest(pt);
            int hm = id >= ID_RESLIST_BASE ? id : -1;
            if (hm != g_hoverMode) { g_hoverMode = hm; InvalidateRect(hwnd, nullptr, FALSE); }
            if (id != g_hover) { g_hover = id; InvalidateRect(hwnd, nullptr, FALSE); }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
            int id = HitTest(pt);
            Log("ui mouse down at %ld,%ld -> id=%d (hits=%zu)", pt.x, pt.y, id, g_hits.size());
            Activate(id);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_KEYDOWN: {
            if (wp == VK_ESCAPE) {
                if (g_screen != 0) g_screen = 0;
                else PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
            } else if (wp == VK_RETURN) {
                if (g_screen == 0) { SyncFromUi(); g_play = true; }
                else if (g_screen == 1) g_screen = 0;
                else g_screen = 0;
            } else if (wp == VK_LEFT || wp == VK_RIGHT) {
                int d = wp == VK_LEFT ? -1 : 1;
                if (g_screen == 2) {
                    g_resIdx = (g_resIdx + d + (int)g_modes.size()) % (int)g_modes.size();
                } else if (g_screen == 0) {
                    if (g_focus == 0) g_resIdx = (g_resIdx + d + (int)g_modes.size()) % (int)g_modes.size();
                    else if (g_focus == 1) g_set.mode = (g_set.mode + d + 3) % 3;
                    else if (g_focus == 2) g_fpsIdx = (g_fpsIdx + d + 5) % 5;
                }
            } else if (wp == VK_TAB || wp == VK_DOWN || wp == VK_UP) {
                if (g_screen == 0) {
                    int d = wp == VK_UP ? -1 : 1;
                    g_focus = (g_focus + d + 3) % 3;
                }
            } else if (wp == VK_SPACE) {
                if (g_screen == 1) g_set.deferUpdates = !g_set.deferUpdates;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool SaveClientBmp(HDC dc, HBITMAP bmp, int w, int h, const std::wstring& path) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = h; // bottom-up
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;
    int stride = (w * 3 + 3) & ~3;
    std::vector<BYTE> bits(stride * h);
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(mem, bmp);
    GetDIBits(mem, bmp, 0, h, bits.data(), &bi, DIB_RGB_COLORS);
    SelectObject(mem, old);
    DeleteDC(mem);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    BITMAPFILEHEADER fh{};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof(BITMAPINFOHEADER);
    fh.bfSize = fh.bfOffBits + (DWORD)bits.size();
    DWORD wr = 0;
    WriteFile(f, &fh, sizeof fh, &wr, nullptr);
    WriteFile(f, &bi.bmiHeader, sizeof(BITMAPINFOHEADER), &wr, nullptr);
    WriteFile(f, bits.data(), (DWORD)bits.size(), &wr, nullptr);
    CloseHandle(f);
    return true;
}

// Test hook: paints the real UI offscreen to a BMP (no window on screen, no focus stolen).
static bool RenderToBmp(const Settings& s, int screen, const std::wstring& path) {
    g_dpi = SystemDpi();
    g_set = s;
    g_hover = 0; g_hoverMode = -1;
    g_screen = screen;
    BuildModeList(s);
    g_set.resW = g_modes[g_resIdx].w; g_set.resH = g_modes[g_resIdx].h;
    CreateFonts();
    int cw = S(520), ch = S(360);
    HDC dc = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, cw, ch);
    HGDIOBJ old = SelectObject(mem, bmp);
    Paint(mem, cw, ch);
    bool ok = SaveClientBmp(mem, bmp, cw, ch, path);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, dc);
    DestroyFonts();
    return ok;
}

static bool Run(const Settings& initial, HICON icon, bool parkUi, Settings* out) {
    g_set = initial;
    g_screen = 0; g_play = false; g_hover = 0; g_hoverMode = -1; g_focus = 0;
    BuildModeList(g_set);
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    g_parkUi = parkUi;
    g_dpi = SystemDpi();
    g_hwnd = CreateWindowExW(parkUi ? (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW) : 0, kClass, L"Slender: The Eight Pages", WS_POPUP,
                             0, 0, S(520), S(360), nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return false;
    g_dpi = WindowDpi(g_hwnd);
    RECT rc{0, 0, S(520), S(360)};
    AdjustWindowRectEx(&rc, WS_POPUP, FALSE, 0);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int x = wa.left + ((wa.right - wa.left) - w) / 2;
    int y = wa.top + ((wa.bottom - wa.top) - h) / 2;
    if (parkUi) { x = -32000; y = -32000; }
    SetWindowPos(g_hwnd, nullptr, x, y, w, h, parkUi ? (SWP_NOZORDER | SWP_NOACTIVATE) : SWP_NOZORDER);
    if (icon) {
        SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)icon);
        SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)icon);
    }
    CreateFonts();
    ShowWindow(g_hwnd, parkUi ? SW_SHOWNOACTIVATE : SW_SHOW);
    UpdateWindow(g_hwnd);
    if (!parkUi) SetForegroundWindow(g_hwnd);
    {
        RECT cr; GetClientRect(g_hwnd, &cr);
        RECT wr; GetWindowRect(g_hwnd, &wr);
        Log("launcher window hwnd=%p dpi=%d client=%ldx%ld window=%ld,%ld %ldx%ld park=%d", g_hwnd, g_dpi,
            cr.right - cr.left, cr.bottom - cr.top, wr.left, wr.top, wr.right - wr.left, wr.bottom - wr.top, parkUi ? 1 : 0);
    }
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (g_play) break;
    }
    if (g_hwnd) { DestroyWindow(g_hwnd); g_hwnd = nullptr; }
    DestroyFonts();
    g_hwnd = nullptr;
    if (g_play) { SyncFromUi(); *out = g_set; return true; }
    return false;
}

} // namespace gui

// ---------------------------------------------------------------- injection --
static bool Inject(HANDLE proc, const std::wstring& dll) {
    SIZE_T len = (dll.size() + 1) * sizeof(wchar_t);
    void* mem = VirtualAllocEx(proc, nullptr, len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) { Log("Inject: VirtualAllocEx failed (%lu)", GetLastError()); return false; }
    if (!WriteProcessMemory(proc, mem, dll.c_str(), len, nullptr)) {
        Log("Inject: WriteProcessMemory failed (%lu)", GetLastError());
        VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
        return false;
    }
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    LPTHREAD_START_ROUTINE loadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(k32, "LoadLibraryW"));
    for (int attempt = 1; attempt <= 3; ++attempt) {
        HANDLE th = CreateRemoteThread(proc, nullptr, 0, loadLib, mem, 0, nullptr);
        if (!th) { Log("Inject: CreateRemoteThread failed (%lu)", GetLastError()); continue; }
        DWORD wr = WaitForSingleObject(th, 10000);
        DWORD code = 0;
        GetExitCodeThread(th, &code);
        CloseHandle(th);
        Log("Inject: attempt %d wait=%lu LoadLibraryW -> %lu", attempt, wr, code);
        if (wr == WAIT_OBJECT_0 && code != 0) {
            VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
            return true;
        }
        Sleep(150);
    }
    VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
    return false;
}

static std::wstring FindGame(const Args& a) {
    if (!a.game.empty() && FileExistsW(a.game)) return a.game;
    wchar_t env[MAX_PATH] = L"";
    if (GetEnvironmentVariableW(L"SLENDER_GAME", env, MAX_PATH) > 0 && FileExistsW(env)) return env;
    std::vector<std::wstring> dirs = {g_exeDir, DirOf(g_exeDir), DirOf(DirOf(g_exeDir))};
    for (auto& d : dirs) {
        std::wstring p = d + L"\\" + kVanillaExe;
        if (FileExistsW(p)) return p;
    }
    return L"";
}

static std::wstring NewestCachedModDir(int own[3]) {
    std::wstring base = g_stateDir + L"\\cache\\mod\\";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((base + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return L"";
    std::wstring best;
    int bestV[3] = {-1, -1, -1};
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        std::wstring dir = base + name;
        if (!FileExistsW(dir + L"\\launcher\\slender_mod.dll") && !FileExistsW(dir + L"\\slender_mod.dll")) continue;
        int v[3];
        if (!CoreVersion(name, v)) continue;
        if (CompareCore(v, own) <= 0) continue;
        if (CompareCore(v, bestV) > 0) { bestV[0] = v[0]; bestV[1] = v[1]; bestV[2] = v[2]; best = dir; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return best;
}

static void SetEnv(const wchar_t* k, const std::wstring& v) { SetEnvironmentVariableW(k, v.c_str()); }
static void SetEnvFlag(const wchar_t* k, bool on) { SetEnvironmentVariableW(k, on ? L"1" : L"0"); }

static int RunGame(const Args& a, const Settings& s, const std::wstring& gameExe, bool test, bool park, bool mute, bool noInput) {
    std::wstring modLog = g_stateDir + L"\\logs\\mod.log";
    std::wstring unityLog = g_stateDir + L"\\logs\\unity_output_log.txt";
    // pick DLL: explicit, newest cached mod dir, else next to launcher
    std::wstring dll = a.dll;
    if (dll.empty()) {
        int own[3];
        if (CoreVersion(std::wstring(L"" MOD_VERSION), own)) {
            std::wstring cacheDir = NewestCachedModDir(own);
            if (!cacheDir.empty()) {
                dll = FileExistsW(cacheDir + L"\\launcher\\slender_mod.dll") ? cacheDir + L"\\launcher\\slender_mod.dll" : cacheDir + L"\\slender_mod.dll";
                Log("using cached newer mod: %s", WideToUtf8(dll).c_str());
            }
        }
        if (dll.empty()) dll = g_exeDir + L"\\slender_mod.dll";
    }
    bool haveDll = FileExistsW(dll);
    if (!haveDll && a.dll.empty()) {
        Log("mod DLL not found: %s", WideToUtf8(dll).c_str());
        LogShutdown();
        return 3;
    }
    std::string hash = Sha256File(gameExe);
    bool hashOk = hash == kVanillaSha;
    Log("game=%s sha256=%s (%s) dll=%s", WideToUtf8(gameExe).c_str(), hash.c_str(), hashOk ? "OK" : "MISMATCH", WideToUtf8(dll).c_str());
    bool injectMod = haveDll && hashOk;
    if (!hashOk) Log("vanilla sha256 mismatch: starting without mod (unsupported game build)");

    SetEnv(L"SLENDERMOD_LOG", modLog);
    SetEnv(L"SLENDERMOD_STATE_DIR", g_stateDir);
    SetEnvFlag(L"SLENDERMOD_TEST", test);
    SetEnvFlag(L"SLENDERMOD_PARK", park);
    SetEnvFlag(L"SLENDERMOD_MUTE", mute);
    SetEnvFlag(L"SLENDERMOD_NOINPUT", noInput);
    SetEnvFlag(L"SLENDERMOD_D3D9EX", a.d3d9ex);
    const wchar_t* modes[3] = {L"windowed", L"borderless", L"fullscreen"};
    SetEnv(L"SLENDERMOD_MODE", modes[test ? 0 : s.mode]);
    {
        wchar_t b[64];
        swprintf(b, 64, L"%dx%d", s.resW, s.resH);
        SetEnv(L"SLENDERMOD_RES", b);
    }
    SetEnv(L"SLENDERMOD_FPS", s.fps);
    if (!a.shotsDir.empty()) { MakeDirs(a.shotsDir); SetEnv(L"SLENDERMOD_SHOT_DIR", a.shotsDir); }
    else SetEnv(L"SLENDERMOD_SHOT_DIR", L"");
    SetEnv(L"SLENDERMOD_SHOT_AT", a.shotAt);
    if (!a.vfsExe.empty()) {
        wchar_t full[MAX_PATH * 2];
        DWORD n = GetFullPathNameW(a.vfsExe.c_str(), MAX_PATH * 2, full, nullptr);
        SetEnv(L"SLENDERMOD_VFS_EXE", n > 0 && n < MAX_PATH * 2 ? std::wstring(full) : a.vfsExe);
        Log("vfs exe: %s", WideToUtf8(a.vfsExe).c_str());
    } else {
        SetEnvironmentVariableW(L"SLENDERMOD_VFS_EXE", nullptr);
    }

    std::wstring cmd = Quote(gameExe);
    int m = test ? 0 : s.mode;
    if (m == 2) cmd += L" -screen-fullscreen 1";
    else cmd += L" -screen-fullscreen 0";
    cmd += L" -screen-width " + std::to_wstring(s.resW) + L" -screen-height " + std::to_wstring(s.resH);
    if (!a.noLogFile) cmd += L" -logFile " + Quote(unityLog);
    Log("cmd: %s", WideToUtf8(cmd).c_str());

    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::wstring cmdline = cmd;
    if (!CreateProcessW(gameExe.c_str(), &cmdline[0], nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                        DirOf(gameExe).c_str(), &si, &pi)) {
        Log("CreateProcessW failed (%lu)", GetLastError());
        LogShutdown();
        return 4;
    }
    Log("CreateProcess: pid=%lu", pi.dwProcessId);
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof jeli);
        AssignProcessToJobObject(job, pi.hProcess);
    }
    bool injected = false;
    if (injectMod) {
        injected = Inject(pi.hProcess, dll);
        Log("injection %s", injected ? "OK" : "FAILED");
    } else {
        Log("injection skipped");
    }
    // Repack route: gate on the injected hook actually serving (VFS open and active) before the
    // game runs; otherwise the engine dies with a cryptic missing-asset error.
    if (injected && !a.vfsExe.empty()) {
        wchar_t evName[96];
        swprintf(evName, 96, L"Local\\SlenderHookReady_%lu", (unsigned long)pi.dwProcessId);
        HANDLE ev = nullptr;
        bool ready = false;
        for (int i = 0; i < 60 && !ready; ++i) { // up to 3 s
            ev = OpenEventW(SYNCHRONIZE, FALSE, evName);
            if (ev) { ready = WaitForSingleObject(ev, 50) == WAIT_OBJECT_0; if (ready) break; CloseHandle(ev); ev = nullptr; }
            else Sleep(50);
        }
        if (ev) CloseHandle(ev);
        Log("hook ready event %ls -> %s", evName, ready ? "signalled" : "TIMEOUT");
        if (!ready) {
            TerminateProcess(pi.hProcess, 7);
            WaitForSingleObject(pi.hProcess, 3000);
            CloseHandle(pi.hProcess);
            if (job) CloseHandle(job);
            Log("VFS hook did not initialise: game terminated (see mod.log in %s)", WideToUtf8(g_stateDir).c_str());
            if (!test && !a.noUi)
                MessageBoxW(nullptr, L"The game mod (VFS) could not be initialised.\n\nCheck the log in Documents\\My Games\\Slender\\logs\\mod.log.",
                            L"Slender: The Eight Pages", MB_ICONERROR | MB_OK);
            LogShutdown();
            return 7;
        }
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    DWORD waitMs = a.runSeconds > 0 ? (DWORD)a.runSeconds * 1000 : INFINITE;
    DWORD wr = WaitForSingleObject(pi.hProcess, waitMs);
    DWORD exitCode = 0;
    if (wr == WAIT_TIMEOUT) {
        Log("%d seconds elapsed; terminating game pid=%lu", a.runSeconds, pi.dwProcessId);
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 3000);
        exitCode = 0;
    } else {
        GetExitCodeProcess(pi.hProcess, &exitCode);
        Log("game exited with code %lu", exitCode);
    }
    CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);
    Log("=== launcher done (exit %lu) ===", exitCode);
    LogShutdown();
    return (int)exitCode;
}

// ------------------------------------------------------------------ WinMain --
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    // DPI awareness: the manifest already declares PerMonitorV2; call it too as a backup.
    {
        HMODULE user = GetModuleHandleW(L"user32.dll");
        if (user) {
            typedef BOOL (WINAPI* SetCtx_t)(HANDLE);
            auto setCtx = reinterpret_cast<SetCtx_t>(GetProcAddress(user, "SetProcessDpiAwarenessContext"));
            if (setCtx) setCtx(reinterpret_cast<HANDLE>(-4));
        }
    }
    g_selfPath = ModulePathW();
    g_exeDir = DirOf(g_selfPath);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    Args a;
    if (!ParseArgs(argc, argv, a)) { LogInit((g_exeDir + L"\\launcher_error.log").c_str()); Log("bad command line"); LogShutdown(); return 2; }
    LocalFree(argv);

    if (!a.state.empty()) g_stateDir = a.state;
    else {
        wchar_t env[MAX_PATH] = L"";
        if (GetEnvironmentVariableW(L"SLENDERMOD_STATE_DIR", env, MAX_PATH) > 0) g_stateDir = env;
        else g_stateDir = DocumentsDir() + L"\\My Games\\Slender";
    }
    MakeDirs(g_stateDir + L"\\logs");
    MakeDirs(g_stateDir + L"\\config");
    MakeDirs(g_stateDir + L"\\saves");
    MakeDirs(g_stateDir + L"\\cache");
    std::wstring logPath = a.logPath.empty() ? g_stateDir + L"\\logs\\launcher.log" : a.logPath;
    LogInit(logPath.c_str());
    Log("=== Slender Online launcher v%s ===", MOD_VERSION);
    UpdateLogInit(g_stateDir + L"\\logs\\update.log");

    CleanupOldFiles(g_selfPath);

    Settings s = LoadSettings();
    // CLI overrides
    if (a.resGiven) { s.resW = a.resW; s.resH = a.resH; }
    if (a.mode >= 0) s.mode = a.mode;
    if (a.fpsGiven) s.fps = a.fps;
    if (a.deferUpdate) s.deferUpdates = true;
    bool test = a.test;
    bool park = a.park || test;
    bool mute = a.mute || test;
    bool noInput = a.noInput || test;
    if (test) {
        s.mode = 0;
        s.fps = a.fpsGiven ? a.fps : L"refresh";
        if (!a.resGiven) { s.resW = 1280; s.resH = 720; }
        s.deferUpdates = false;
    }

    if (!a.uiShot.empty()) {
        int screen = 0;
        if (a.uiScreen == L"options") screen = 1;
        else if (a.uiScreen == L"reslist") screen = 2;
        Settings shotSettings = s;
        if (!a.resGiven) {
            DEVMODEW dm{}; dm.dmSize = sizeof dm;
            if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth >= 320) {
                shotSettings.resW = (int)dm.dmPelsWidth; shotSettings.resH = (int)dm.dmPelsHeight;
            }
        }
        bool ok = gui::RenderToBmp(shotSettings, screen, a.uiShot);
        Log("ui-shot %s -> %ls", ok ? "saved" : "FAILED", a.uiShot.c_str());
        LogShutdown();
        return ok ? 0 : 1;
    }

    // ---- self-update (AGENTS 6) ----
    UpdateOptions uo;
    uo.stateDir = g_stateDir;
    uo.exeDir = g_exeDir;
    uo.selfPath = g_selfPath;
    uo.updateOnly = a.updateOnly;
    uo.afterUpdate = a.afterUpdate;
    uo.apiBase = a.updateApi;
    if (uo.apiBase.empty()) {
        wchar_t env[512] = L"";
        if (GetEnvironmentVariableW(L"SLENDER_UPDATE_API", env, 512) > 0) uo.apiBase = env;
    }
    if (uo.apiBase.empty()) uo.apiBase = L"https://api.github.com";
    uo.args = a.rawArgs;
    bool testSkipsUpdate = test && a.updateApi.empty() && !a.updateOnly;
    if (testSkipsUpdate) {
        Log("update check skipped in --test (pass --update-api or --update-only to exercise it)");
    } else if (a.noUpdate) {
        Log("update check disabled (--no-update)");
        if (a.updateOnly) {
            Log("--update-only with --no-update: updates off (exit 2)");
            LogShutdown();
            return 2;
        }
    } else {
        uo.enabled = !s.deferUpdates;
        UpdateResult ur = RunUpdater(uo);
        if (ur.status == UpdateStatus::Restarted) {
            Log("launcher restarted by updater (exit %d)", ur.exitCode);
            LogShutdown();
            return ur.exitCode;
        }
        if (a.updateOnly) {
            int code = 0;
            switch (ur.status) {
                case UpdateStatus::UpToDate: case UpdateStatus::Updated: case UpdateStatus::Offline: code = 0; break;
                case UpdateStatus::Disabled: code = 2; break;
                default: code = 1; break;
            }
            Log("--update-only result status=%d exit=%d", (int)ur.status, code);
            LogShutdown();
            return code;
        }
    }

    // ---- locate game ----
    std::wstring gameExe = FindGame(a);
    if (gameExe.empty()) {
        Log("game exe not found (%ls). Pass --game <exe>", kVanillaExe);
        if (!test && !a.noUi && !a.updateOnly) {
            MessageBoxW(nullptr, L"Slender: The Eight Pages.exe was not found next to the launcher or its parent folder.\n\nStart the launcher from the game folder (or pass --game).",
                        L"Slender: The Eight Pages", MB_ICONERROR | MB_OK);
        }
        LogShutdown();
        return 4;
    }
    Log("game exe: %s", WideToUtf8(gameExe).c_str());

    // icon from the user's own vanilla exe for the launcher window (never shipped in the repo)
    HICON icon = nullptr;
    {
        HICON big = nullptr, small = nullptr;
        if (ExtractIconExW(gameExe.c_str(), 0, &big, &small, 1) > 0) icon = big ? big : small;
    }

    // ---- UI ----
    bool showUi = !test && !a.noUi && !a.updateOnly;
    if (showUi) {
        Settings chosen = s;
        if (!gui::Run(s, icon, a.uiPark, &chosen)) {
            Log("launcher window closed without play");
            LogShutdown();
            return 0;
        }
        s = chosen;
        SaveSettings(s);
    } else {
        Log("starting without launcher UI (%s): res=%dx%d mode=%d fps=%ls", test ? "test" : "no-ui", s.resW, s.resH, s.mode, s.fps.c_str());
    }

    int code = RunGame(a, s, gameExe, test, park, mute, noInput);
    if (icon) DestroyIcon(icon);
    return code;
}
