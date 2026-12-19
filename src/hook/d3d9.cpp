// Direct3D 9 hooks for Slender Online (own code, pattern from rainbow-six-vegas-2).
// - learns d3d9.dll/Direct3DCreate9 from the game's own LoadLibrary/GetProcAddress calls
// - falls back to Direct3D9Ex when legacy CreateDevice fails (hidden test desktop / D3DERR_NOTAVAILABLE)
// - maps D3DPOOL_MANAGED to dynamic default pool on the Ex fallback
// - v0.2.0: chosen resolution/window mode (windowed / borderless / fullscreen), virtual ultrawide
//   modes in the adapter mode lists, QPC frame pacer (monitor refresh or fixed fps, off), DPI
// - version overlay in the corner, test-mode screenshots, present heartbeat, window parking
#include "hook.h"
#include "../common/log.h"
#include <d3d9.h>
#include <mmsystem.h>
#include <vector>
#include <string>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <algorithm>

#ifndef MOD_VERSION
#define MOD_VERSION "0.0.0-dev"
#endif

typedef IDirect3D9* (WINAPI* Direct3DCreate9_t)(UINT);
typedef HRESULT (WINAPI* Direct3DCreate9Ex_t)(UINT, IDirect3D9Ex**);
typedef HRESULT (STDMETHODCALLTYPE* CreateDevice_t)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*,
                                                    IDirect3DDevice9**);
typedef HRESULT (STDMETHODCALLTYPE* Reset_t)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
typedef HRESULT (STDMETHODCALLTYPE* Present_t)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
typedef HRESULT (STDMETHODCALLTYPE* SCPresent_t)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);

static HMODULE g_d3d9 = nullptr;
static Direct3DCreate9_t g_realCreate9 = nullptr;
static Direct3DCreate9_t oDirect3DCreate9 = nullptr;
static CreateDevice_t oCreateDevice = nullptr;
static Reset_t oReset = nullptr;
static Present_t oPresent = nullptr;
static SCPresent_t oSCPresent = nullptr;
static bool g_exFallback = false;
static IDirect3DDevice9* g_dev = nullptr;
static IDirect3D9Ex* g_ex = nullptr;
static HWND g_wnd = nullptr;
static unsigned g_presentCalls = 0;
static LARGE_INTEGER g_qpf, g_firstPresent, g_lastStat;
static unsigned g_statFrames = 0;
static int g_bbW = 0, g_bbH = 0;
static bool g_parked = false;

// --------------------------------------------------------- launch settings ----
// mode: 0 = windowed, 1 = borderless, 2 = fullscreen
static int g_mode = 0;
static int g_resW = 1280, g_resH = 720;
static bool g_hasRes = false;
// fps cap: -1 = monitor refresh, 0 = off, > 0 = fixed fps
static int g_fpsCap = -1;
static int g_activeCapFps = 0; // resolved cap for the current 500 ms window (0 = no cap)
static DWORD g_lastMonitorPoll = 0;

static void ParseResString(const wchar_t* s, int* w, int* h) {
    if (!s) return;
    int a = 0, b = 0;
    if (swscanf(s, L"%dx%d", &a, &b) == 2 && a >= 320 && b >= 200 && a <= 16384 && b <= 16384) {
        *w = a; *h = b; g_hasRes = true;
    }
}
static void ParseFpsString(const wchar_t* s) {
    if (!s || !s[0]) return;
    if (_wcsicmp(s, L"off") == 0 || _wcsicmp(s, L"0") == 0) { g_fpsCap = 0; return; }
    if (_wcsicmp(s, L"refresh") == 0 || _wcsicmp(s, L"auto") == 0) { g_fpsCap = -1; return; }
    int v = _wtoi(s);
    if (v >= 15 && v <= 1000) g_fpsCap = v;
}

static void PatchVtbl(void** vtbl, int idx, void* hook, void** orig) {
    if (vtbl[idx] == hook) return;
    DWORD old = 0;
    BOOL ok = VirtualProtect(&vtbl[idx], sizeof(void*), PAGE_EXECUTE_READWRITE, &old);
    if (orig) *orig = vtbl[idx];
    vtbl[idx] = hook;
    DWORD old2 = 0;
    VirtualProtect(&vtbl[idx], sizeof(void*), old, &old2);
    if (!ok) Log("PatchVtbl: VirtualProtect FAILED (%lu) idx=%d", GetLastError(), idx);
}

// ------------------------------------------------------------ overlay ------
// Self-drawn 5x7 bitmap text via DrawPrimitiveUP (no d3dx9_36 dependency). Draws the mod version
// small in the bottom-right corner of every presented frame (the menu lives top-left).
struct Glyph { char c; unsigned char rows[7]; };
static const Glyph kGlyphs[] = {
    {'S', {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},
    {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
    {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},
    {'N', {0x11,0x19,0x15,0x15,0x13,0x11,0x11}},
    {'D', {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}},
    {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
    {'O', {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},
    {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
    {'0', {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}},
    {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x1F}},
    {'2', {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}},
    {'3', {0x1F,0x02,0x04,0x02,0x01,0x01,0x0E}},
    {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},
    {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
    {'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}},
    {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
    {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
    {'9', {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
    {'.', {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
    {'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
    {' ', {0,0,0,0,0,0,0}},
    {0, {0}}
};
struct OverlayVertex { float x, y, z, rhw; D3DCOLOR color; };

static void DrawBitmapText(IDirect3DDevice9* dev, const char* text, int x, int y, int scale, D3DCOLOR col) {
    std::vector<OverlayVertex> verts;
    for (const char* t = text; *t; ++t) {
        const Glyph* gl = nullptr;
        for (int i = 0; kGlyphs[i].c; ++i) if (kGlyphs[i].c == *t) { gl = &kGlyphs[i]; break; }
        if (!gl) { x += 6 * scale; continue; }
        for (int r = 0; r < 7; ++r)
            for (int c = 0; c < 5; ++c)
                if (gl->rows[r] & (1 << (4 - c))) {
                    float x0 = (float)(x + c * scale), y0 = (float)(y + r * scale);
                    float x1 = x0 + scale, y1 = y0 + scale;
                    verts.push_back({x0, y0, 0, 1, col}); verts.push_back({x1, y0, 0, 1, col});
                    verts.push_back({x1, y1, 0, 1, col});
                    verts.push_back({x0, y0, 0, 1, col}); verts.push_back({x1, y1, 0, 1, col});
                    verts.push_back({x0, y1, 0, 1, col});
                }
        x += 6 * scale;
    }
    if (verts.empty()) return;
    DWORD oldAlpha, oldLight, oldZen, oldCull, oldFvf;
    dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &oldAlpha);
    dev->GetRenderState(D3DRS_LIGHTING, &oldLight);
    dev->GetRenderState(D3DRS_ZENABLE, &oldZen);
    dev->GetRenderState(D3DRS_CULLMODE, &oldCull);
    dev->GetFVF(&oldFvf);
    IDirect3DVertexShader9* oldVS = nullptr;
    IDirect3DPixelShader9* oldPS = nullptr;
    dev->GetVertexShader(&oldVS);
    dev->GetPixelShader(&oldPS);
    dev->SetVertexShader(nullptr);
    dev->SetPixelShader(nullptr);
    dev->SetTexture(0, nullptr);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, (UINT)(verts.size() / 3), verts.data(), sizeof(OverlayVertex));
    dev->SetVertexShader(oldVS);
    dev->SetPixelShader(oldPS);
    if (oldVS) oldVS->Release();
    if (oldPS) oldPS->Release();
    dev->SetFVF(oldFvf);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, oldAlpha);
    dev->SetRenderState(D3DRS_LIGHTING, oldLight);
    dev->SetRenderState(D3DRS_ZENABLE, oldZen);
    dev->SetRenderState(D3DRS_CULLMODE, oldCull);
}

static bool g_overlayLogged = false;
static void DrawOverlay(IDirect3DDevice9* dev) {
    if (g_bbW <= 0 || g_bbH <= 0) return;
    IDirect3DSurface9* oldRT = nullptr;
    IDirect3DSurface9* oldDS = nullptr;
    IDirect3DSurface9* bb = nullptr;
    dev->GetRenderTarget(0, &oldRT);
    dev->GetDepthStencilSurface(&oldDS);
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) dev->SetRenderTarget(0, bb);
    D3DVIEWPORT9 oldVp;
    bool hadVp = SUCCEEDED(dev->GetViewport(&oldVp));
    D3DVIEWPORT9 vp{0, 0, (DWORD)g_bbW, (DWORD)g_bbH, 0.0f, 1.0f};
    dev->SetViewport(&vp);
    HRESULT hb = dev->BeginScene();
    if (SUCCEEDED(hb)) {
        char txt[64];
        snprintf(txt, sizeof txt, "SLENDER MOD V%s", MOD_VERSION);
        int scale = g_bbH >= 1400 ? 4 : (g_bbH >= 900 ? 3 : 2);
        int tw = (int)strlen(txt) * 6 * scale;
        int margin = g_bbH >= 1400 ? 28 : 16;
        DrawBitmapText(dev, txt, g_bbW - tw - margin, g_bbH - 7 * scale - margin, scale, D3DCOLOR_ARGB(200, 255, 255, 255));
        dev->EndScene();
    }
    if (!g_overlayLogged) { g_overlayLogged = true; Log("overlay: BeginScene=%08X bb=%p oldRT=%p", (unsigned)hb, (void*)bb, (void*)oldRT); }
    if (hadVp) dev->SetViewport(&oldVp);
    if (oldRT) { dev->SetRenderTarget(0, oldRT); oldRT->Release(); }
    if (bb) bb->Release();
    if (oldDS) oldDS->Release();
}

// ------------------------------------------------------------ screenshot ---
static std::vector<double> g_shotTimes;
static size_t g_shotNext = 0;
static std::wstring g_shotDir;

static void ParseShotTimes() {
    wchar_t buf[128] = {0};
    if (!GetEnvironmentVariableW(L"SLENDERMOD_SHOT_AT", buf, 128)) return;
    const wchar_t* p = buf;
    while (*p) {
        wchar_t* end = nullptr;
        double v = wcstod(p, &end);
        if (end != p) g_shotTimes.push_back(v);
        p = (end && *end) ? end + 1 : p + wcslen(p);
    }
}
static double SinceFirstPresent() {
    if (!g_firstPresent.QuadPart) return 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return double(now.QuadPart - g_firstPresent.QuadPart) / double(g_qpf.QuadPart);
}
static bool SaveBmp(const std::wstring& path, int w, int h, int pitch, const BYTE* bits) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    int stride = (w * 3 + 3) & ~3;
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + stride * h;
    ih.biSize = sizeof ih;
    ih.biWidth = w;
    ih.biHeight = h;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    DWORD wr;
    WriteFile(f, &fh, sizeof fh, &wr, nullptr);
    WriteFile(f, &ih, sizeof ih, &wr, nullptr);
    std::vector<BYTE> row(stride);
    for (int y = h - 1; y >= 0; --y) {
        const BYTE* src = bits + y * pitch;
        for (int x = 0; x < w; ++x) {
            row[x * 3 + 0] = src[x * 4 + 0];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 2];
        }
        WriteFile(f, row.data(), stride, &wr, nullptr);
    }
    CloseHandle(f);
    return true;
}
static void Screenshot(IDirect3DDevice9* dev, const wchar_t* tag) {
    if (g_shotDir.empty()) return;
    IDirect3DSurface9* bb = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;
    D3DSURFACE_DESC d;
    bb->GetDesc(&d);
    IDirect3DSurface9* src = bb;
    IDirect3DSurface9* resolved = nullptr;
    if (d.MultiSampleType != D3DMULTISAMPLE_NONE) {
        if (SUCCEEDED(dev->CreateRenderTarget(d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &resolved, nullptr)) &&
            SUCCEEDED(dev->StretchRect(bb, nullptr, resolved, nullptr, D3DTEXF_NONE)))
            src = resolved;
    }
    IDirect3DSurface9* sys = nullptr;
    bool ok = false;
    if (SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
        SUCCEEDED(dev->GetRenderTargetData(src, sys))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            wchar_t name[160];
            swprintf(name, 160, L"shot_%ls_%ux%u.bmp", tag, d.Width, d.Height);
            std::wstring path = g_shotDir + L"\\" + name;
            ok = (d.Format == D3DFMT_X8R8G8B8 || d.Format == D3DFMT_A8R8G8B8) &&
                 SaveBmp(path, d.Width, d.Height, lr.Pitch, static_cast<const BYTE*>(lr.pBits));
            sys->UnlockRect();
            LogW(L"screenshot %ls: %ls (format %d)", ok ? L"saved" : L"FAILED", path.c_str(), (int)d.Format);
        }
    }
    if (sys) sys->Release();
    if (resolved) resolved->Release();
    bb->Release();
}
static void MaybeScreenshot(IDirect3DDevice9* dev) {
    if (g_shotNext >= g_shotTimes.size()) return;
    double t = SinceFirstPresent();
    if (t < g_shotTimes[g_shotNext]) return;
    wchar_t tag[32];
    swprintf(tag, 32, L"t%03d", (int)g_shotTimes[g_shotNext]);
    ++g_shotNext;
    Screenshot(dev, tag);
}

// ------------------------------------------------------------ Ex pool ------
typedef HRESULT (STDMETHODCALLTYPE* CreateTexture_t)(IDirect3DDevice9*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                                     IDirect3DTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateVolTex_t)(IDirect3DDevice9*, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                                    IDirect3DVolumeTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateCubeTex_t)(IDirect3DDevice9*, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                                     IDirect3DCubeTexture9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateVB_t)(IDirect3DDevice9*, UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9**, HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE* CreateIB_t)(IDirect3DDevice9*, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9**, HANDLE*);
static CreateTexture_t oCreateTexture = nullptr;
static CreateVolTex_t oCreateVolTex = nullptr;
static CreateCubeTex_t oCreateCubeTex = nullptr;
static CreateVB_t oCreateVB = nullptr;
static CreateIB_t oCreateIB = nullptr;

static DWORD ExUsage(DWORD usage) {
    if (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL | D3DUSAGE_QUERY_LEGACYBUMPMAP)) return usage;
    return usage | D3DUSAGE_DYNAMIC;
}
static HRESULT STDMETHODCALLTYPE hCreateTexture(IDirect3DDevice9* d, UINT w, UINT h, UINT lv, DWORD usage, D3DFORMAT fmt,
                                                D3DPOOL pool, IDirect3DTexture9** out, HANDLE* sh) {
    if (!HookActive()) return oCreateTexture(d, w, h, lv, usage, fmt, pool, out, sh);
    if (pool == D3DPOOL_MANAGED) { pool = D3DPOOL_DEFAULT; usage = ExUsage(usage); }
    HRESULT hr = oCreateTexture(d, w, h, lv, usage, fmt, pool, out, sh);
    if (FAILED(hr) && g_exFallback) Log("ExTex FAIL %08X %ux%u lv=%u usage=%X fmt=%d pool=%d", (unsigned)hr, w, h, lv, usage, (int)fmt, (int)pool);
    return hr;
}
static HRESULT STDMETHODCALLTYPE hCreateVolTex(IDirect3DDevice9* d, UINT w, UINT h, UINT dp, UINT lv, DWORD usage,
                                               D3DFORMAT fmt, D3DPOOL pool, IDirect3DVolumeTexture9** out, HANDLE* sh) {
    if (!HookActive()) return oCreateVolTex(d, w, h, dp, lv, usage, fmt, pool, out, sh);
    if (pool == D3DPOOL_MANAGED) { pool = D3DPOOL_DEFAULT; usage = ExUsage(usage); }
    HRESULT hr = oCreateVolTex(d, w, h, dp, lv, usage, fmt, pool, out, sh);
    if (FAILED(hr) && g_exFallback) Log("ExVolTex FAIL %08X", (unsigned)hr);
    return hr;
}
static HRESULT STDMETHODCALLTYPE hCreateCubeTex(IDirect3DDevice9* d, UINT edge, UINT lv, DWORD usage, D3DFORMAT fmt,
                                                D3DPOOL pool, IDirect3DCubeTexture9** out, HANDLE* sh) {
    if (!HookActive()) return oCreateCubeTex(d, edge, lv, usage, fmt, pool, out, sh);
    if (pool == D3DPOOL_MANAGED) { pool = D3DPOOL_DEFAULT; usage = ExUsage(usage); }
    HRESULT hr = oCreateCubeTex(d, edge, lv, usage, fmt, pool, out, sh);
    if (FAILED(hr) && g_exFallback) Log("ExCube FAIL %08X", (unsigned)hr);
    return hr;
}
static HRESULT STDMETHODCALLTYPE hCreateVB(IDirect3DDevice9* d, UINT len, DWORD usage, DWORD fvf, D3DPOOL pool,
                                           IDirect3DVertexBuffer9** out, HANDLE* sh) {
    if (!HookActive()) return oCreateVB(d, len, usage, fvf, pool, out, sh);
    if (pool == D3DPOOL_MANAGED) { pool = D3DPOOL_DEFAULT; usage = ExUsage(usage); }
    HRESULT hr = oCreateVB(d, len, usage, fvf, pool, out, sh);
    if (FAILED(hr) && g_exFallback) Log("ExVB FAIL %08X len=%u usage=%X fvf=%X pool=%d", (unsigned)hr, len, usage, fvf, (int)pool);
    return hr;
}
static HRESULT STDMETHODCALLTYPE hCreateIB(IDirect3DDevice9* d, UINT len, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                           IDirect3DIndexBuffer9** out, HANDLE* sh) {
    if (!HookActive()) return oCreateIB(d, len, usage, fmt, pool, out, sh);
    if (pool == D3DPOOL_MANAGED) { pool = D3DPOOL_DEFAULT; usage = ExUsage(usage); }
    HRESULT hr = oCreateIB(d, len, usage, fmt, pool, out, sh);
    if (FAILED(hr) && g_exFallback) Log("ExIB FAIL %08X len=%u usage=%X fmt=%d pool=%d", (unsigned)hr, len, usage, (int)fmt, (int)pool);
    return hr;
}

static void HookExPoolEmulation(void** vt) {
    if (!g_exFallback) return;
    PatchVtbl(vt, 23, (void*)hCreateTexture, (void**)&oCreateTexture);
    PatchVtbl(vt, 24, (void*)hCreateVolTex, (void**)&oCreateVolTex);
    PatchVtbl(vt, 25, (void*)hCreateCubeTex, (void**)&oCreateCubeTex);
    PatchVtbl(vt, 26, (void*)hCreateVB, (void**)&oCreateVB);
    PatchVtbl(vt, 27, (void*)hCreateIB, (void**)&oCreateIB);
    Log("D3D9Ex fallback: managed pool mapped to dynamic default (textures/VB/IB)");
}

// ------------------------------------------------------------ window mode ---
static void MonitorInfoFor(HWND wnd, RECT* rc, wchar_t* dev, int devLen) {
    HMONITOR mon = MonitorFromWindow(wnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    if (mon && GetMonitorInfoW(mon, &mi)) {
        *rc = mi.rcMonitor;
        if (dev && devLen > 0) wcsncpy(dev, mi.szDevice, devLen - 1), dev[devLen - 1] = 0;
        return;
    }
    SystemParametersInfoW(SPI_GETWORKAREA, 0, rc, 0);
    if (dev && devLen > 0) dev[0] = 0;
}
static int MonitorRefreshHz(HWND wnd) {
    RECT rc;
    wchar_t dev[64] = L"";
    MonitorInfoFor(wnd, &rc, dev, 64);
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    if (dev[0] && EnumDisplaySettingsW(dev, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30)
        return (int)dm.dmDisplayFrequency;
    dm = DEVMODEW{};
    dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30)
        return (int)dm.dmDisplayFrequency;
    return 60;
}

// Applies the launcher's display choice (windowed / borderless / fullscreen) to the Unity window.
// v0.3.1 note: Unity 3.5 re-applies its own window style/position after HookDevice/Reset. Window
// changes must run on the window's owner thread (the engine's render thread deadlocks on a
// cross-thread SetWindowLongPtr while the main thread waits for it), so for borderless a timer on
// the owner thread re-applies the borderless window until it sticks. See EnsureBorderless().
static void ArmBorderlessTimer(HWND wnd);

static void ApplyWindowMode(HWND wnd) {
    if (!wnd) return;
    RECT mon; wchar_t dev[64] = L"";
    MonitorInfoFor(wnd, &mon, dev, 64);
    LONG_PTR ex = GetWindowLongPtrW(wnd, GWL_EXSTYLE);
    if (g_park) {
        if (!g_parked) {
            g_parked = true;
            SetWindowLongPtrW(wnd, GWL_EXSTYLE, ex | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
            if (g_hasRes) {
                LONG_PTR st = GetWindowLongPtrW(wnd, GWL_STYLE);
                RECT r{0, 0, g_resW, g_resH};
                AdjustWindowRectEx(&r, (DWORD)st, FALSE, (DWORD)ex);
                SetWindowPos(wnd, nullptr, -32000, -32000, r.right - r.left, r.bottom - r.top,
                             SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOACTIVATE);
            } else {
                SetWindowPos(wnd, nullptr, -32000, -32000, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOREDRAW);
            }
            Log("window parked offscreen (hwnd=%p) mode=%d res=%dx%d", wnd, g_mode, g_bbW);
        }
        return;
    }
    int monW = mon.right - mon.left, monH = mon.bottom - mon.top;
    if (g_mode == 1) { // borderless: borderless window covering the monitor (no exclusive mode)
        SetWindowLongPtrW(wnd, GWL_STYLE, (GetWindowLongPtrW(wnd, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_VISIBLE);
        SetWindowPos(wnd, HWND_TOP, mon.left, mon.top, monW, monH, SWP_NOACTIVATE | SWP_FRAMECHANGED);
        Log("window: borderless %dx%d on monitor %dx%d", monW, monH, monW, monH);
        ArmBorderlessTimer(wnd);
    } else if (g_mode == 2) { // fullscreen: D3D exclusive; popup window at monitor resolution
        SetWindowLongPtrW(wnd, GWL_STYLE, (GetWindowLongPtrW(wnd, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_VISIBLE);
        SetWindowPos(wnd, HWND_TOP, mon.left, mon.top, g_resW, g_resH, SWP_NOACTIVATE | SWP_FRAMECHANGED);
        Log("window: fullscreen %dx%d", g_resW, g_resH);
    } else { // windowed: client area = chosen resolution, centred on the monitor
        LONG_PTR st = (GetWindowLongPtrW(wnd, GWL_STYLE) & ~WS_POPUP) | WS_OVERLAPPEDWINDOW | WS_VISIBLE;
        SetWindowLongPtrW(wnd, GWL_STYLE, st);
        RECT r{0, 0, g_resW, g_resH};
        AdjustWindowRectEx(&r, (DWORD)st, FALSE, (DWORD)ex);
        int w = r.right - r.left, h = r.bottom - r.top;
        int x = mon.left + (monW - w) / 2, y = mon.top + (monH - h) / 2;
        SetWindowPos(wnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        Log("window: windowed %dx%d client (outer %dx%d) at %d,%d", g_resW, g_resH, w, h, x, y);
    }
}

// Borderless keep-alive: runs on the window's owner (main) thread via a timer, because the
// Present hook runs on the render thread where SetWindowLongPtr/SetWindowPos can deadlock.
static unsigned g_borderlessFixes = 0;
static int g_borderlessTicks = 0;
static void EnsureBorderless(HWND wnd) {
    if (!wnd || g_park || g_test_mode || g_mode != 1) return;
    RECT mon; wchar_t dev[64] = L"";
    MonitorInfoFor(wnd, &mon, dev, 64);
    int monW = mon.right - mon.left, monH = mon.bottom - mon.top;
    LONG_PTR st = GetWindowLongPtrW(wnd, GWL_STYLE);
    RECT rc{};
    GetWindowRect(wnd, &rc);
    bool styleOk = (st & WS_POPUP) && !(st & WS_CAPTION) && (st & WS_VISIBLE);
    bool rectOk = rc.left == mon.left && rc.top == mon.top &&
                  (rc.right - rc.left) == monW && (rc.bottom - rc.top) == monH;
    if (styleOk && rectOk) return;
    SetWindowLongPtrW(wnd, GWL_STYLE, (st & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_VISIBLE);
    SetWindowPos(wnd, HWND_TOP, mon.left, mon.top, monW, monH, SWP_NOACTIVATE | SWP_FRAMECHANGED);
    ++g_borderlessFixes;
    if (g_borderlessFixes <= 5 || (g_borderlessFixes % 120) == 0)
        Log("window: borderless enforced (fix #%u, style %08lX -> %08lX, rect %ld,%ld %ldx%ld -> monitor %d,%d %dx%d)",
            g_borderlessFixes, (unsigned long)st, (unsigned long)GetWindowLongPtrW(wnd, GWL_STYLE),
            rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, mon.left, mon.top, monW, monH);
}
static void CALLBACK BorderlessTimerProc(HWND, UINT, UINT_PTR id, DWORD) {
    if (!g_wnd) return;
    if (++g_borderlessTicks > 60) { KillTimer(g_wnd, id); return; } // ~12 s, then stop
    EnsureBorderless(g_wnd);
}
static void ArmBorderlessTimer(HWND wnd) {
    if (!wnd || g_park || g_test_mode || g_mode != 1) return;
    g_borderlessTicks = 0;
    SetTimer(wnd, 0x5B1, 200, BorderlessTimerProc);
}

// ----------------------------------------------------------- frame pacer ----
static LARGE_INTEGER g_nextDeadline;
static bool g_hasDeadline = false;

static int ResolveCapFps(HWND wnd) {
    if (g_fpsCap > 0) return g_fpsCap;
    if (g_fpsCap == 0) return 0;
    DWORD now = GetTickCount();
    if (!g_lastMonitorPoll || now - g_lastMonitorPoll >= 500) {
        g_lastMonitorPoll = now ? now : 1;
        int hz = MonitorRefreshHz(wnd);
        if (hz != g_activeCapFps && g_fpsCap == -1) Log("pacer: monitor refresh %d Hz", hz);
        g_activeCapFps = hz;
    }
    return g_activeCapFps;
}
// Hybrid Sleep+spin to the next QPC deadline (period = 1/cap). Stable and cheap on CPU.
static void PaceFrame(HWND wnd) {
    int cap = ResolveCapFps(wnd);
    if (cap <= 0) { g_hasDeadline = false; return; }
    const double freq = double(g_qpf.QuadPart);
    const double period = 1.0 / double(cap);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!g_hasDeadline) {
        g_nextDeadline = now;
        g_hasDeadline = true;
    }
    if (now.QuadPart < g_nextDeadline.QuadPart) {
        double remaining = double(g_nextDeadline.QuadPart - now.QuadPart) / freq;
        if (remaining > 0.002) {
            DWORD ms = (DWORD)((remaining - 0.0012) * 1000.0);
            if (ms > 0) Sleep(ms);
        }
        do { QueryPerformanceCounter(&now); } while (now.QuadPart < g_nextDeadline.QuadPart);
    }
    g_nextDeadline.QuadPart += (LONGLONG)(period * freq + 0.5);
    // Fell far behind (alt-tab, screenshot, stall): resync instead of bursting frames.
    LARGE_INTEGER check;
    QueryPerformanceCounter(&check);
    if (check.QuadPart - g_nextDeadline.QuadPart > (LONGLONG)(2.0 * period * freq)) {
        g_nextDeadline = check;
    }
}

// ------------------------------------------------------------- Present -----
static void ParkWindow() {
    if (!g_park || !g_wnd) return;
    ApplyWindowMode(g_wnd);
}

typedef HRESULT (STDMETHODCALLTYPE* PresentEx_t)(IDirect3DDevice9Ex*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
static PresentEx_t oPresentEx = nullptr;

static void PresentCore(IDirect3DDevice9* dev, HWND wnd) {
    if (!HookActive()) return;
    if (g_presentCalls == 0) {
        QueryPerformanceCounter(&g_firstPresent);
        QueryPerformanceCounter(&g_lastStat);
        g_statFrames = 0;
        Log("first Present (hwnd=%p)", wnd ? wnd : g_wnd);
    }
    ++g_presentCalls;
    PaceFrame(wnd ? wnd : g_wnd);
    ++g_statFrames;
    if (!g_wnd && wnd) g_wnd = wnd;
    ParkWindow();
    DrawOverlay(dev);
    if (g_shotNext < g_shotTimes.size()) MaybeScreenshot(dev);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double el = double(now.QuadPart - g_lastStat.QuadPart) / double(g_qpf.QuadPart);
    if (el >= 5.0) {
        Log("present: %u total, %.1f fps over %.1fs, backbuffer %dx%d, mode=%d, cap=%d",
            g_presentCalls, g_statFrames / el, el, g_bbW, g_bbH, g_mode, ResolveCapFps(wnd ? wnd : g_wnd));
        g_statFrames = 0;
        g_lastStat = now;
    }
}
static HRESULT STDMETHODCALLTYPE hPresent(IDirect3DDevice9* dev, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) {
    if (!HookActive()) return oPresent(dev, src, dst, wnd, dirty);
    PresentCore(dev, wnd);
    HRESULT hr = oPresent(dev, src, dst, wnd, dirty);
    // Hidden/inactive test desktop: D3D9 reports S_PRESENT_OCCLUDED (0x08760878). Report success so
    // callers that treat it as an error keep rendering.
    if (hr == 0x08760878) hr = S_OK;
    return hr;
}
static HRESULT STDMETHODCALLTYPE hPresentEx(IDirect3DDevice9Ex* dev, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty, DWORD flags) {
    if (!HookActive()) return oPresentEx(dev, src, dst, wnd, dirty, flags);
    PresentCore(dev, wnd);
    return oPresentEx(dev, src, dst, wnd, dirty, flags);
}
static HRESULT STDMETHODCALLTYPE hSCPresent(IDirect3DSwapChain9* sc, const RECT* src, const RECT* dst, HWND wnd,
                                            const RGNDATA* dirty, DWORD flags) {
    if (!HookActive()) return oSCPresent(sc, src, dst, wnd, dirty, flags);
    ++g_presentCalls;
    HRESULT hr = oSCPresent(sc, src, dst, wnd, dirty, flags);
    if (hr == 0x08760878) hr = S_OK;
    return hr;
}

static void ApplyPresentSettings(D3DPRESENT_PARAMETERS* pp, HWND wnd) {
    if (!pp) return;
    int w = g_resW, h = g_resH;
    int mode = g_mode;
    if (g_test_mode) mode = 0;
    if (mode == 1) { // borderless: backbuffer = monitor size, window is a borderless cover
        RECT mon; wchar_t dev[64] = L"";
        MonitorInfoFor(wnd, &mon, dev, 64);
        w = mon.right - mon.left;
        h = mon.bottom - mon.top;
        pp->Windowed = TRUE;
    } else if (mode == 2) { // fullscreen
        pp->Windowed = FALSE;
    } else {
        pp->Windowed = TRUE;
    }
    pp->BackBufferWidth = (UINT)w;
    pp->BackBufferHeight = (UINT)h;
    pp->FullScreen_RefreshRateInHz = 0;
    // The pacer owns frame pacing: Present must not block on the driver's vsync.
    if (g_fpsCap != 0) pp->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    Log("display: requested mode=%d %dx%d (test=%d) -> Windowed=%d bb=%ux%u interval=%u",
        mode, g_resW, g_resH, g_test_mode ? 1 : 0, pp->Windowed, pp->BackBufferWidth, pp->BackBufferHeight,
        (unsigned)pp->PresentationInterval);
}

static HRESULT STDMETHODCALLTYPE hReset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* pp) {
    if (!HookActive()) return oReset(dev, pp);
    Log("Reset %ux%u windowed=%d fmt=%d", pp ? pp->BackBufferWidth : 0, pp ? pp->BackBufferHeight : 0,
        pp ? pp->Windowed : 0, pp ? (int)pp->BackBufferFormat : 0);
    if (pp) ApplyPresentSettings(pp, g_wnd);
    HRESULT hr = oReset(dev, pp);
    if (SUCCEEDED(hr) && pp) {
        g_bbW = pp->BackBufferWidth;
        g_bbH = pp->BackBufferHeight;
        g_hasDeadline = false;
        ApplyWindowMode(g_wnd);
    }
    Log("Reset -> %08X", (unsigned)hr);
    return hr;
}

static void HookDevice(IDirect3DDevice9* dev, HWND wnd) {
    if (!g_wnd && wnd) g_wnd = wnd;
    void** vt = *reinterpret_cast<void***>(dev);
    PatchVtbl(vt, 16, (void*)hReset, (void**)&oReset);
    PatchVtbl(vt, 17, (void*)hPresent, (void**)&oPresent);
    HookExPoolEmulation(vt);
    ApplyWindowMode(g_wnd);
    IDirect3DSwapChain9* sc = nullptr;
    if (SUCCEEDED(dev->GetSwapChain(0, &sc)) && sc) {
        void** svt = *reinterpret_cast<void***>(sc);
        PatchVtbl(svt, 3, (void*)hSCPresent, (void**)&oSCPresent);
        sc->Release();
    }
    if (!g_dev) g_dev = dev;
    if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
    Log("device hooked: Present/Reset%s (hwnd=%p)", g_exFallback ? " + Ex pool emulation" : "", wnd);
}

static DWORD WINAPI ExReapplyThread(LPVOID) {
    // On the D3D9Ex fallback the runtime restores device vtable entries shortly after
    // CreateDevice (observed in R6V2 ~70 ms after Reset); keep ours in front for the first
    // seconds only. A thread that lives until process exit would read a released device
    // during shutdown (0xC0000005 in the middle of teardown).
    DWORD start = GetTickCount();
    while (HookActive() && GetTickCount() - start < 2500) {
        if (g_dev && HookActive()) {
            void** vt = *reinterpret_cast<void***>(g_dev);
            typedef Present_t T;
            T curPresent = reinterpret_cast<T>(vt[17]);
            if (curPresent != hPresent && curPresent != nullptr) {
                oPresent = reinterpret_cast<Present_t>(vt[17]);
                PatchVtbl(vt, 17, (void*)hPresent, nullptr);
            }
            if (g_exFallback) {
                if (vt[23] != (void*)hCreateTexture) { oCreateTexture = reinterpret_cast<CreateTexture_t>(vt[23]); PatchVtbl(vt, 23, (void*)hCreateTexture, nullptr); }
                if (vt[26] != (void*)hCreateVB) { oCreateVB = reinterpret_cast<CreateVB_t>(vt[26]); PatchVtbl(vt, 26, (void*)hCreateVB, nullptr); }
                if (vt[27] != (void*)hCreateIB) { oCreateIB = reinterpret_cast<CreateIB_t>(vt[27]); PatchVtbl(vt, 27, (void*)hCreateIB, nullptr); }
            }
        }
        Sleep(2);
    }
    return 0;
}

static HRESULT STDMETHODCALLTYPE hCreateDevice(IDirect3D9* d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags,
                                               D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out) {
    if (!HookActive()) return oCreateDevice(d3d, adapter, type, focus, flags, pp, out);
    Log("CreateDevice adapter=%u type=%d focus=%p flags=%X windowed=%d bb=%ux%u fmt=%d swap=%d fs=%d ms=%d",
        adapter, (int)type, focus, flags, pp ? pp->Windowed : -1, pp ? pp->BackBufferWidth : 0, pp ? pp->BackBufferHeight : 0,
        pp ? (int)pp->BackBufferFormat : 0, pp ? (int)pp->SwapEffect : 0, pp ? (int)pp->FullScreen_RefreshRateInHz : 0,
        pp ? (int)pp->MultiSampleType : 0);
    if (pp) Log("CreateDevice pp: count=%u msq=%u depth=%d fmtdepth=%d flags=%X interval=%u devwnd=%p",
                pp->BackBufferCount, pp->MultiSampleQuality, pp->EnableAutoDepthStencil, (int)pp->AutoDepthStencilFormat,
                pp->Flags, pp->PresentationInterval, pp->hDeviceWindow);
    if (pp) ApplyPresentSettings(pp, pp->hDeviceWindow ? pp->hDeviceWindow : focus);
    if (!oCreateDevice) {
        Log("CreateDevice: original function pointer missing");
        return D3DERR_INVALIDCALL;
    }
    HRESULT hr = oCreateDevice(d3d, adapter, type, focus, flags, pp, out);
    Log("CreateDevice(%s) -> %08X", type == D3DDEVTYPE_HAL ? "HAL" : type == D3DDEVTYPE_REF ? "REF" : "other", (unsigned)hr);
    if (FAILED(hr) && pp && !pp->Windowed && !g_test_mode) {
        Log("fullscreen CreateDevice failed; retrying windowed");
        pp->Windowed = TRUE;
        hr = oCreateDevice(d3d, adapter, type, focus, flags, pp, out);
        Log("CreateDevice(%s, windowed retry) -> %08X", type == D3DDEVTYPE_HAL ? "HAL" : "other", (unsigned)hr);
    }
    if (FAILED(hr) && g_ex) {
        if (!g_exFallback) Log("legacy CreateDevice failed; retrying through Direct3D9Ex fallback");
        IDirect3DDevice9* dev = nullptr;
        hr = oCreateDevice(g_ex, adapter, D3DDEVTYPE_HAL, focus, flags, pp, &dev);
        Log("CreateDevice(D3D9Ex base, HAL) -> %08X dev=%p", (unsigned)hr, (void*)dev);
        if (SUCCEEDED(hr) && dev) {
            g_exFallback = true;
            if (out) *out = dev;
            if (pp) { g_bbW = pp->BackBufferWidth; g_bbH = pp->BackBufferHeight; }
            HookDevice(dev, pp && pp->hDeviceWindow ? pp->hDeviceWindow : focus);
            static bool started = false;
            if (!started) { started = true; HANDLE t = CreateThread(nullptr, 0, ExReapplyThread, nullptr, 0, nullptr); if (t) CloseHandle(t); }
            return hr;
        }
    }
    if (SUCCEEDED(hr) && out && *out) {
        if (pp) { g_bbW = pp->BackBufferWidth; g_bbH = pp->BackBufferHeight; }
        HookDevice(*out, pp && pp->hDeviceWindow ? pp->hDeviceWindow : focus);
    }
    return hr;
}

static IDirect3D9* CreateWithEx(UINT sdk, bool force) {
    wchar_t env[8] = {0};
    if (!force) {
        DWORD n = GetEnvironmentVariableW(L"SLENDERMOD_D3D9EX", env, 8);
        if (n == 0 || env[0] != L'1') return nullptr;
    }
    if (!g_d3d9) return nullptr;
    auto createEx = reinterpret_cast<Direct3DCreate9Ex_t>(GetProcAddress(g_d3d9, "Direct3DCreate9Ex"));
    if (!createEx) { Log("Direct3DCreate9Ex not available in d3d9.dll"); return nullptr; }
    IDirect3D9Ex* ex = nullptr;
    HRESULT hr = createEx(sdk, &ex);
    Log("Direct3DCreate9Ex(%u) -> hr=%08X ptr=%p", sdk, (unsigned)hr, (void*)ex);
    if (ex) {
        g_ex = ex;
        g_exFallback = true;
    }
    return ex ? static_cast<IDirect3D9*>(ex) : nullptr;
}

// NOTE: legacy IDirect3D9 and IDirect3D9Ex share one vtable, so retries call the saved
// original function pointer with the Ex object (never g_ex->method, which would re-enter our hook).
static bool ExRetry(const char* what, HRESULT legacy, HRESULT ex) {
    Log("%s: legacy %08X, D3D9Ex %08X", what, (unsigned)legacy, (unsigned)ex);
    if (SUCCEEDED(ex)) { g_exFallback = true; return true; }
    return false;
}

typedef HRESULT (STDMETHODCALLTYPE* GetAdapterDisplayMode_t)(IDirect3D9*, UINT, D3DDISPLAYMODE*);
static GetAdapterDisplayMode_t oGetAdapterDisplayMode = nullptr;
static HRESULT STDMETHODCALLTYPE hGetAdapterDisplayMode(IDirect3D9* d, UINT adapter, D3DDISPLAYMODE* m) {
    if (!HookActive()) return oGetAdapterDisplayMode(d, adapter, m);
    if (!oGetAdapterDisplayMode) return D3DERR_INVALIDCALL;
    HRESULT hr = oGetAdapterDisplayMode(d, adapter, m);
    if (FAILED(hr) && g_ex) {
        HRESULT ex = oGetAdapterDisplayMode(g_ex, adapter, m);
        if (ExRetry("GetAdapterDisplayMode", hr, ex)) return ex;
    }
    if (m) Log("GetAdapterDisplayMode(self=%p adapter=%u) -> %08X %ux%u", (void*)d, adapter, (unsigned)hr, m->Width, m->Height);
    return hr;
}

typedef HRESULT (STDMETHODCALLTYPE* CheckDeviceType_t)(IDirect3D9*, UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, BOOL);
static CheckDeviceType_t oCheckDeviceType = nullptr;
static HRESULT STDMETHODCALLTYPE hCheckDeviceType(IDirect3D9* d, UINT a, D3DDEVTYPE t, D3DFORMAT df, D3DFORMAT bf, BOOL win) {
    if (!HookActive()) return oCheckDeviceType(d, a, t, df, bf, win);
    if (!oCheckDeviceType) return D3DERR_INVALIDCALL;
    HRESULT hr = oCheckDeviceType(d, a, t, df, bf, win);
    if (FAILED(hr) && g_ex) {
        HRESULT ex = oCheckDeviceType(g_ex, a, t, df, bf, win);
        if (ExRetry("CheckDeviceType", hr, ex)) return ex;
    }
    return hr;
}

typedef HRESULT (STDMETHODCALLTYPE* CheckDeviceFormat_t)(IDirect3D9*, UINT, D3DDEVTYPE, D3DFORMAT, DWORD, D3DRESOURCETYPE, D3DFORMAT);
static CheckDeviceFormat_t oCheckDeviceFormat = nullptr;
static HRESULT STDMETHODCALLTYPE hCheckDeviceFormat(IDirect3D9* d, UINT a, D3DDEVTYPE t, D3DFORMAT af, DWORD usage, D3DRESOURCETYPE rt, D3DFORMAT cf) {
    if (!HookActive()) return oCheckDeviceFormat(d, a, t, af, usage, rt, cf);
    if (!oCheckDeviceFormat) return D3DERR_INVALIDCALL;
    HRESULT hr = oCheckDeviceFormat(d, a, t, af, usage, rt, cf);
    if (FAILED(hr) && g_ex) {
        HRESULT ex = oCheckDeviceFormat(g_ex, a, t, af, usage, rt, cf);
        if (ExRetry("CheckDeviceFormat", hr, ex)) return ex;
    }
    return hr;
}

typedef HRESULT (STDMETHODCALLTYPE* CheckDeviceMultiSampleType_t)(IDirect3D9*, UINT, D3DDEVTYPE, D3DFORMAT, BOOL, D3DMULTISAMPLE_TYPE, DWORD*);
static CheckDeviceMultiSampleType_t oCheckDeviceMultiSampleType = nullptr;
static HRESULT STDMETHODCALLTYPE hCheckDeviceMultiSampleType(IDirect3D9* d, UINT a, D3DDEVTYPE t, D3DFORMAT sf, BOOL win, D3DMULTISAMPLE_TYPE ms, DWORD* q) {
    if (!HookActive()) return oCheckDeviceMultiSampleType(d, a, t, sf, win, ms, q);
    if (!oCheckDeviceMultiSampleType) return D3DERR_INVALIDCALL;
    HRESULT hr = oCheckDeviceMultiSampleType(d, a, t, sf, win, ms, q);
    if (FAILED(hr) && g_ex) {
        HRESULT ex = oCheckDeviceMultiSampleType(g_ex, a, t, sf, win, ms, q);
        if (ExRetry("CheckDeviceMultiSampleType", hr, ex)) return ex;
    }
    return hr;
}

typedef HRESULT (STDMETHODCALLTYPE* CheckDepthStencilMatch_t)(IDirect3D9*, UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, D3DFORMAT);
static CheckDepthStencilMatch_t oCheckDepthStencilMatch = nullptr;
static HRESULT STDMETHODCALLTYPE hCheckDepthStencilMatch(IDirect3D9* d, UINT a, D3DDEVTYPE t, D3DFORMAT af, D3DFORMAT rt, D3DFORMAT ds) {
    if (!HookActive()) return oCheckDepthStencilMatch(d, a, t, af, rt, ds);
    if (!oCheckDepthStencilMatch) return D3DERR_INVALIDCALL;
    HRESULT hr = oCheckDepthStencilMatch(d, a, t, af, rt, ds);
    if (FAILED(hr) && g_ex) {
        HRESULT ex = oCheckDepthStencilMatch(g_ex, a, t, af, rt, ds);
        if (ExRetry("CheckDepthStencilMatch", hr, ex)) return ex;
    }
    return hr;
}

typedef HRESULT (STDMETHODCALLTYPE* GetDeviceCaps_t)(IDirect3D9*, UINT, D3DDEVTYPE, D3DCAPS9*);
static GetDeviceCaps_t oGetDeviceCaps = nullptr;
static HRESULT STDMETHODCALLTYPE hGetDeviceCaps(IDirect3D9* d, UINT a, D3DDEVTYPE t, D3DCAPS9* caps) {
    if (!HookActive()) return oGetDeviceCaps(d, a, t, caps);
    if (!oGetDeviceCaps) return D3DERR_INVALIDCALL;
    HRESULT hr = oGetDeviceCaps(d, a, t, caps);
    if (FAILED(hr) && g_ex) {
        HRESULT ex = oGetDeviceCaps(g_ex, a, t, caps);
        if (ExRetry("GetDeviceCaps", hr, ex)) return ex;
    }
    if (caps) Log("GetDeviceCaps(adapter=%u type=%d) -> %08X vs=%08X ps=%08X devCaps=%08X", a, (int)t, (unsigned)hr,
                  caps->VertexShaderVersion, caps->PixelShaderVersion, caps->DevCaps);
    return hr;
}

typedef HRESULT (STDMETHODCALLTYPE* QueryInterface_t)(IDirect3D9*, REFIID, void**);
static QueryInterface_t oQueryInterface = nullptr;
static HRESULT STDMETHODCALLTYPE hQueryInterface(IDirect3D9* self, REFIID riid, void** ppv) {
    if (!HookActive()) return oQueryInterface(self, riid, ppv);
    if (!oQueryInterface) return E_NOINTERFACE;
    HRESULT hr = oQueryInterface(self, riid, ppv);
    if (ppv && *ppv) {
        char iid[64] = {0};
        wsprintfA(iid, "%08lX-%04X-%04X-%02X%02X", (unsigned long)riid.Data1, riid.Data2, riid.Data3,
                  riid.Data4[0], riid.Data4[1]);
        void** vt = *reinterpret_cast<void***>(*ppv);
        Log("QueryInterface self=%p iid=%s -> %08X ptr=%p vt=%p", (void*)self, iid, (unsigned)hr, *ppv, (void*)vt);
    }
    return hr;
}

// ------------------------------------------------- virtual ultrawide modes ---
// The monitor of a test machine does not list 21:9/4K modes; the launcher offers them as virtual
// modes and the adapter mode lists report them too, so the engine can pick them as well.
struct VMode { int w, h; };
static const VMode kVirtualModes[] = {
    {1280, 720}, {1600, 900}, {1920, 1080}, {1920, 1200},
    {2560, 1080}, {2560, 1440}, {3440, 1440}, {3840, 1600}, {3840, 2160},
};

typedef UINT (STDMETHODCALLTYPE* GetAdapterModeCount_t)(IDirect3D9*, UINT, D3DFORMAT);
static GetAdapterModeCount_t oGetAdapterModeCount = nullptr;
typedef HRESULT (STDMETHODCALLTYPE* EnumAdapterModes_t)(IDirect3D9*, UINT, D3DFORMAT, UINT, D3DDISPLAYMODE*);
static EnumAdapterModes_t oEnumAdapterModes = nullptr;

struct ModeCountCache { IDirect3D9* d; UINT adapter; D3DFORMAT fmt; UINT valid; };
static ModeCountCache g_modeCountCache[16];
static int g_modeCountCacheN = 0;

// v0.3.1: the driver can report more modes than EnumAdapterModes actually returns (e.g. format
// X1R5G5B5: count 9 but every Enum fails). Unity 3.5 ignores the Enum result and adds the
// uninitialised D3DDISPLAYMODE to its mode list; that garbage entry later won the fullscreen
// nearest-mode search (integer overflow) and produced garbage device dimensions (1766244 x
// 1928214067) -> stretched/striped menu. Only count/enumerate the valid prefix.
static UINT RealValidModeCount(IDirect3D9* d, UINT a, D3DFORMAT fmt) {
    if (!oGetAdapterModeCount || !oEnumAdapterModes) return 0;
    for (int i = 0; i < g_modeCountCacheN; ++i)
        if (g_modeCountCache[i].d == d && g_modeCountCache[i].adapter == a && g_modeCountCache[i].fmt == fmt)
            return g_modeCountCache[i].valid;
    UINT driver = oGetAdapterModeCount(d, a, fmt);
    UINT valid = 0;
    for (UINT i = 0; i < driver; ++i) {
        D3DDISPLAYMODE m{};
        if (FAILED(oEnumAdapterModes(d, a, fmt, i, &m))) break;
        ++valid;
    }
    if (g_modeCountCacheN < 16) g_modeCountCache[g_modeCountCacheN++] = {d, a, fmt, valid};
    if (valid != driver)
        Log("GetAdapterModeCount fmt=%d adapter=%u: driver reports %u, only %u enumerate -> using %u", (int)fmt, a, driver, valid, valid);
    return valid;
}
static bool RealHasModeLegacy(IDirect3D9* d, UINT a, D3DFORMAT fmt, int w, int h) {
    if (!oGetAdapterModeCount || !oEnumAdapterModes) return false;
    UINT n = RealValidModeCount(d, a, fmt);
    for (UINT i = 0; i < n; ++i) {
        D3DDISPLAYMODE m{};
        if (SUCCEEDED(oEnumAdapterModes(d, a, fmt, i, &m)) && (int)m.Width == w && (int)m.Height == h) return true;
    }
    return false;
}
static UINT STDMETHODCALLTYPE hGetAdapterModeCount(IDirect3D9* d, UINT a, D3DFORMAT fmt) {
    if (!HookActive()) return oGetAdapterModeCount(d, a, fmt);
    if (!oGetAdapterModeCount) return 0;
    UINT real = RealValidModeCount(d, a, fmt);
    UINT extra = 0;
    for (auto& v : kVirtualModes)
        if (!RealHasModeLegacy(d, a, fmt, v.w, v.h)) ++extra;
    return real + extra;
}
static HRESULT STDMETHODCALLTYPE hEnumAdapterModes(IDirect3D9* d, UINT a, D3DFORMAT fmt, UINT idx, D3DDISPLAYMODE* out) {
    if (!HookActive()) return oEnumAdapterModes(d, a, fmt, idx, out);
    if (!oEnumAdapterModes || !oGetAdapterModeCount) return D3DERR_INVALIDCALL;
    UINT real = RealValidModeCount(d, a, fmt);
    if (idx < real) {
        HRESULT hr = oEnumAdapterModes(d, a, fmt, idx, out);
        if (FAILED(hr) && out) memset(out, 0, sizeof(*out));
        return hr;
    }
    UINT k = idx - real;
    for (auto& v : kVirtualModes) {
        if (RealHasModeLegacy(d, a, fmt, v.w, v.h)) continue;
        if (k == 0) {
            if (!out) return D3DERR_INVALIDCALL;
            out->Width = (UINT)v.w; out->Height = (UINT)v.h;
            out->RefreshRate = 60; out->Format = fmt;
            return D3D_OK;
        }
        --k;
    }
    if (out) memset(out, 0, sizeof(*out));
    return D3DERR_INVALIDCALL;
}

// IDirect3D9Ex-only methods (slots 17..21 in this header): retry through g_ex too.
typedef UINT (STDMETHODCALLTYPE* GetAdapterModeCountEx_t)(IDirect3D9Ex*, UINT, const D3DDISPLAYMODEFILTER*);
static GetAdapterModeCountEx_t oGetAdapterModeCountEx = nullptr;
typedef HRESULT (STDMETHODCALLTYPE* EnumAdapterModesEx_t)(IDirect3D9Ex*, UINT, const D3DDISPLAYMODEFILTER*, UINT, D3DDISPLAYMODEEX*);
static EnumAdapterModesEx_t oEnumAdapterModesEx = nullptr;
static bool RealHasModeEx(IDirect3D9Ex* d, UINT a, const D3DDISPLAYMODEFILTER* f, int w, int h) {
    if (!oEnumAdapterModesEx || !oGetAdapterModeCountEx) return false;
    UINT n = oGetAdapterModeCountEx(d, a, f);
    for (UINT i = 0; i < n; ++i) {
        D3DDISPLAYMODEEX m{};
        m.Size = sizeof m;
        if (SUCCEEDED(oEnumAdapterModesEx(d, a, f, i, &m)) && (int)m.Width == w && (int)m.Height == h) return true;
    }
    return false;
}
static UINT RealExCount(IDirect3D9Ex* d, UINT a, const D3DDISPLAYMODEFILTER* f) {
    if (!oGetAdapterModeCountEx) return 0;
    return oGetAdapterModeCountEx(d, a, f);
}
static UINT STDMETHODCALLTYPE hGetAdapterModeCountEx(IDirect3D9Ex* d, UINT a, const D3DDISPLAYMODEFILTER* f) {
    if (!HookActive()) return oGetAdapterModeCountEx(d, a, f);
    if (!oGetAdapterModeCountEx) return 0;
    UINT n = oGetAdapterModeCountEx(d, a, f);
    if (n == 0 && g_ex) {
        UINT ex = oGetAdapterModeCountEx(g_ex, a, f);
        Log("GetAdapterModeCountEx: legacy 0, D3D9Ex %u", ex);
        if (ex) { g_exFallback = true; d = g_ex; n = ex; }
    }
    UINT extra = 0;
    for (auto& v : kVirtualModes)
        if (!RealHasModeEx(d, a, f, v.w, v.h)) ++extra;
    return n + extra;
}
static HRESULT STDMETHODCALLTYPE hEnumAdapterModesEx(IDirect3D9Ex* d, UINT a, const D3DDISPLAYMODEFILTER* f, UINT i, D3DDISPLAYMODEEX* m) {
    if (!HookActive()) return oEnumAdapterModesEx(d, a, f, i, m);
    if (!oEnumAdapterModesEx) return D3DERR_INVALIDCALL;
    HRESULT hr = oEnumAdapterModesEx(d, a, f, i, m);
    if (FAILED(hr) && g_ex) {
        HRESULT ex = oEnumAdapterModesEx(g_ex, a, f, i, m);
        if (ExRetry("EnumAdapterModesEx", hr, ex)) { d = g_ex; hr = ex; }
    }
    if (SUCCEEDED(hr)) return hr;
    UINT real = RealExCount(d, a, f);
    if (i < real) return hr;
    UINT k = i - real;
    D3DFORMAT fmt = (f && f->Format) ? f->Format : D3DFMT_X8R8G8B8;
    for (auto& v : kVirtualModes) {
        if (RealHasModeEx(d, a, f, v.w, v.h)) continue;
        if (k == 0) {
            if (!m) return D3DERR_INVALIDCALL;
            m->Size = sizeof(*m);
            m->Width = (UINT)v.w; m->Height = (UINT)v.h;
            m->RefreshRate = 60; m->Format = fmt;
            m->ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE;
            return D3D_OK;
        }
        --k;
    }
    return D3DERR_INVALIDCALL;
}
typedef HRESULT (STDMETHODCALLTYPE* GetAdapterDisplayModeEx_t)(IDirect3D9Ex*, UINT, D3DDISPLAYMODEEX*, D3DDISPLAYROTATION*);
static GetAdapterDisplayModeEx_t oGetAdapterDisplayModeEx = nullptr;
static HRESULT STDMETHODCALLTYPE hGetAdapterDisplayModeEx(IDirect3D9Ex* d, UINT a, D3DDISPLAYMODEEX* m, D3DDISPLAYROTATION* r) {
    if (!HookActive()) return oGetAdapterDisplayModeEx(d, a, m, r);
    if (!oGetAdapterDisplayModeEx) return D3DERR_INVALIDCALL;
    HRESULT hr = oGetAdapterDisplayModeEx(d, a, m, r);
    if (FAILED(hr) && g_ex) {
        HRESULT ex = oGetAdapterDisplayModeEx(g_ex, a, m, r);
        if (ExRetry("GetAdapterDisplayModeEx", hr, ex)) return ex;
    }
    return hr;
}

typedef HRESULT (STDMETHODCALLTYPE* CreateDeviceEx_t)(IDirect3D9Ex*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, D3DDISPLAYMODEEX*, IDirect3DDevice9Ex**);
static CreateDeviceEx_t oCreateDeviceEx = nullptr;

static HRESULT STDMETHODCALLTYPE hCreateDeviceEx(IDirect3D9Ex* d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags,
                                                  D3DPRESENT_PARAMETERS* pp, D3DDISPLAYMODEEX* mode, IDirect3DDevice9Ex** out) {
    if (!HookActive()) return oCreateDeviceEx(d3d, adapter, type, focus, flags, pp, mode, out);
    Log("CreateDeviceEx adapter=%u type=%d focus=%p flags=%X windowed=%d bb=%ux%u fmt=%d swap=%d ms=%d",
        adapter, (int)type, focus, flags, pp ? pp->Windowed : -1, pp ? pp->BackBufferWidth : 0, pp ? pp->BackBufferHeight : 0,
        pp ? (int)pp->BackBufferFormat : 0, pp ? (int)pp->SwapEffect : 0, pp ? (int)pp->MultiSampleType : 0);
    if (!oCreateDeviceEx) return D3DERR_INVALIDCALL;
    if (pp) ApplyPresentSettings(pp, pp->hDeviceWindow ? pp->hDeviceWindow : focus);
    if (mode) {
        mode->Width = (UINT)g_resW; mode->Height = (UINT)g_resH;
        mode->RefreshRate = 0;
    }
    HRESULT hr = oCreateDeviceEx(d3d, adapter, type, focus, flags, pp, mode, out);
    Log("CreateDeviceEx(%s) -> %08X", type == D3DDEVTYPE_HAL ? "HAL" : type == D3DDEVTYPE_REF ? "REF" : "other", (unsigned)hr);
    if (SUCCEEDED(hr) && out && *out) {
        g_exFallback = true;
        IDirect3DDevice9* dev = *out;
        if (pp) { g_bbW = pp->BackBufferWidth; g_bbH = pp->BackBufferHeight; }
        HookDevice(dev, pp && pp->hDeviceWindow ? pp->hDeviceWindow : focus);
    }
    return hr;
}

static IDirect3D9* WINAPI hDirect3DCreate9(UINT sdk) {
    IDirect3D9* d3d = oDirect3DCreate9 ? oDirect3DCreate9(sdk) : nullptr;
    Log("Direct3DCreate9(%u) -> %p", sdk, (void*)d3d);
    if (!d3d) {
        d3d = CreateWithEx(sdk, true);
        if (d3d) Log("Direct3DCreate9 failed; using Direct3D9Ex fallback");
    } else {
        // keep an Ex object ready for a CreateDevice fallback (never used when legacy works)
        if (!g_ex && g_d3d9) {
            auto createEx = reinterpret_cast<Direct3DCreate9Ex_t>(GetProcAddress(g_d3d9, "Direct3DCreate9Ex"));
            if (createEx) {
                IDirect3D9Ex* ex = nullptr;
                if (SUCCEEDED(createEx(sdk, &ex))) g_ex = ex;
            }
        }
        IDirect3D9* forced = CreateWithEx(sdk, false); // only when SLENDERMOD_D3D9EX=1
        if (forced) { d3d->Release(); d3d = forced; Log("SLENDERMOD_D3D9EX=1: using Direct3D9Ex"); }
    }
    if (d3d) {
        void** vt = *reinterpret_cast<void***>(d3d);
        PatchVtbl(vt, 16, (void*)hCreateDevice, (void**)&oCreateDevice);
        PatchVtbl(vt, 6, (void*)hGetAdapterModeCount, (void**)&oGetAdapterModeCount);
        PatchVtbl(vt, 7, (void*)hEnumAdapterModes, (void**)&oEnumAdapterModes);
        PatchVtbl(vt, 8, (void*)hGetAdapterDisplayMode, (void**)&oGetAdapterDisplayMode);
        PatchVtbl(vt, 9, (void*)hCheckDeviceType, (void**)&oCheckDeviceType);
        PatchVtbl(vt, 10, (void*)hCheckDeviceFormat, (void**)&oCheckDeviceFormat);
        PatchVtbl(vt, 11, (void*)hCheckDeviceMultiSampleType, (void**)&oCheckDeviceMultiSampleType);
        PatchVtbl(vt, 12, (void*)hCheckDepthStencilMatch, (void**)&oCheckDepthStencilMatch);
        PatchVtbl(vt, 14, (void*)hGetDeviceCaps, (void**)&oGetDeviceCaps);
        PatchVtbl(vt, 0, (void*)hQueryInterface, (void**)&oQueryInterface);
        PatchVtbl(vt, 17, (void*)hGetAdapterModeCountEx, (void**)&oGetAdapterModeCountEx);
        PatchVtbl(vt, 18, (void*)hEnumAdapterModesEx, (void**)&oEnumAdapterModesEx);
        PatchVtbl(vt, 19, (void*)hGetAdapterDisplayModeEx, (void**)&oGetAdapterDisplayModeEx);
        PatchVtbl(vt, 20, (void*)hCreateDeviceEx, (void**)&oCreateDeviceEx);
        Log("Direct3D9 vtable hooked (CreateDevice/CreateDeviceEx + capability checks + virtual modes)");
    }
    return d3d;
}

HMODULE D3dOnLoadLibrary(const char* name, HMODULE real) {
    if (!name) return real;
    const char* base = name;
    for (const char* p = name; *p; ++p) if (*p == '\\' || *p == '/') base = p + 1;
    if (_stricmp(base, "d3d9.dll") == 0 && real) {
        g_d3d9 = real;
        if (!g_realCreate9)
            g_realCreate9 = reinterpret_cast<Direct3DCreate9_t>(GetProcAddress(real, "Direct3DCreate9"));
        Log("d3d9.dll loaded (%s), Direct3DCreate9=%p", name, (void*)g_realCreate9);
    }
    return real;
}

void* D3dOnGetProcAddress(HMODULE mod, const char* name, void* real) {
    if (g_d3d9 && mod == g_d3d9 && name && strcmp(name, "Direct3DCreate9") == 0) {
        oDirect3DCreate9 = reinterpret_cast<Direct3DCreate9_t>(real);
        Log("GetProcAddress(d3d9, Direct3DCreate9) -> hook %p (real %p)", (void*)hDirect3DCreate9, real);
        return (void*)hDirect3DCreate9;
    }
    return real;
}

void D3dInit() {
    QueryPerformanceFrequency(&g_qpf);
    wchar_t buf[MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableW(L"SLENDERMOD_SHOT_DIR", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) g_shotDir = buf;
    ParseShotTimes();

    wchar_t res[64] = L"", mode[32] = L"", fps[32] = L"";
    if (GetEnvironmentVariableW(L"SLENDERMOD_RES", res, 64) > 0) ParseResString(res, &g_resW, &g_resH);
    if (GetEnvironmentVariableW(L"SLENDERMOD_MODE", mode, 32) > 0) {
        if (_wcsicmp(mode, L"borderless") == 0) g_mode = 1;
        else if (_wcsicmp(mode, L"fullscreen") == 0) g_mode = 2;
        else g_mode = 0;
    }
    g_fpsCap = -1; // default: monitor refresh
    if (GetEnvironmentVariableW(L"SLENDERMOD_FPS", fps, 32) > 0) ParseFpsString(fps);
    timeBeginPeriod(1);
    Log("d3d hooks armed (MOD_VERSION=%s, shots=%s) display mode=%d res=%s fps=%d test=%d park=%d",
        MOD_VERSION, WideToUtf8(g_shotDir).c_str(), g_mode, WideToUtf8(res).c_str(), g_fpsCap,
        g_test_mode ? 1 : 0, g_park ? 1 : 0);
}
