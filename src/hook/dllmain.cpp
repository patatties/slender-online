// Slender Online injected mod DLL entry (own code).
#include "hook.h"
#include "vfs.h"
#include "../common/log.h"
#include <shlobj.h>
#include <string>

volatile LONG g_active = 0;
static bool g_vfsFailed = false;
static HANDLE g_readyEvent = nullptr;

// Named event so the launcher can verify the hook (and VFS, when requested) is actually serving
// before the game runs.
static void MakeReadyEvent() {
    wchar_t name[96];
    swprintf(name, 96, L"Local\\SlenderHookReady_%lu", (unsigned long)GetCurrentProcessId());
    g_readyEvent = CreateEventW(nullptr, TRUE, FALSE, name);
    bool serving = true;
    wchar_t vfsExe[MAX_PATH * 2] = {0};
    if (GetEnvironmentVariableW(L"SLENDERMOD_VFS_EXE", vfsExe, MAX_PATH * 2) > 0 && vfsExe[0])
        serving = slvfs::VfsActive();
    if (g_vfsFailed) serving = false;
    if (g_readyEvent && serving) SetEvent(g_readyEvent);
    Log("hook ready event %s (serving=%d vfs=%d)", WideToUtf8(name).c_str(), serving ? 1 : 0, slvfs::VfsActive() ? 1 : 0);
}

static bool EnsureDirs(const std::wstring& base) {
    const wchar_t* subs[] = {L"", L"\\config", L"\\saves", L"\\logs", L"\\cache"};
    for (auto s : subs) {
        std::wstring p = base + s;
        CreateDirectoryW(p.c_str(), nullptr);
    }
    return true;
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

static std::wstring ExeDir() {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path, n);
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : p.substr(0, pos);
}

static LONG CALLBACK CrashVeh(EXCEPTION_POINTERS* ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == 0x80000003 || code == 0x406D1388) return EXCEPTION_CONTINUE_SEARCH; // breakpoints / MSVC thread-name exception
    uintptr_t eip = (uintptr_t)ep->ContextRecord->Eip;
    HMODULE m = nullptr;
    wchar_t modpath[MAX_PATH] = L"?";
    uintptr_t off = eip;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(eip), &m) && m) {
        GetModuleFileNameW(m, modpath, MAX_PATH);
        off = eip - reinterpret_cast<uintptr_t>(m);
    }
    Log("CRASH code=%08lX eip=%p (%ls+0x%X) esp=%p", (unsigned long)code, (void*)eip, modpath, (unsigned)off,
        (void*)(uintptr_t)ep->ContextRecord->Esp);
    Log("CRASH regs eax=%08lX ebx=%08lX ecx=%08lX edx=%08lX esi=%08lX edi=%08lX ebp=%08lX",
        (unsigned long)ep->ContextRecord->Eax, (unsigned long)ep->ContextRecord->Ebx, (unsigned long)ep->ContextRecord->Ecx,
        (unsigned long)ep->ContextRecord->Edx, (unsigned long)ep->ContextRecord->Esi, (unsigned long)ep->ContextRecord->Edi,
        (unsigned long)ep->ContextRecord->Ebp);
    return EXCEPTION_CONTINUE_SEARCH;
}

static bool EnvFlag(const wchar_t* name) {
    wchar_t buf[8] = {0};
    return GetEnvironmentVariableW(name, buf, 8) > 0 && buf[0] == L'1';
}

typedef BOOL (WINAPI* SetProcessDpiAwarenessContext_t)(DPI_AWARENESS_CONTEXT);
typedef HRESULT (WINAPI* SetProcessDpiAwareness_t)(int);
typedef BOOL (WINAPI* SetProcessDPIAware_t)(void);

// Unity 3.5 is not DPI aware: Windows bitmap-stretches the window on scaled displays (blurry).
// The DLL is injected while the process is still suspended, so setting PerMonitorV2 here runs
// before the player creates any window.
static void MakeProcessDpiAware() {
    HMODULE user = GetModuleHandleW(L"user32.dll");
    if (user) {
        auto setCtx = reinterpret_cast<SetProcessDpiAwarenessContext_t>(GetProcAddress(user, "SetProcessDpiAwarenessContext"));
        if (setCtx && setCtx(reinterpret_cast<DPI_AWARENESS_CONTEXT>(-4))) { // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
            Log("dpi: process set to PerMonitorV2");
            return;
        }
    }
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        auto setAware = reinterpret_cast<SetProcessDpiAwareness_t>(GetProcAddress(shcore, "SetProcessDpiAwareness"));
        if (setAware && SUCCEEDED(setAware(2))) { // PROCESS_PER_MONITOR_DPI_AWARE
            Log("dpi: process set to PerMonitor (shcore)");
            return;
        }
    }
    if (user) {
        auto old = reinterpret_cast<SetProcessDPIAware_t>(GetProcAddress(user, "SetProcessDPIAware"));
        if (old && old()) { Log("dpi: process set to system aware (fallback)"); return; }
    }
    Log("dpi: could not set awareness");
}

static void Init() {
    std::wstring state = std::wstring(g_stateDir);
    // log path: env SLENDERMOD_LOG, else My Games\Slender\logs\mod.log
    wchar_t envbuf[MAX_PATH * 2] = {0};
    std::wstring logPath;
    if (GetEnvironmentVariableW(L"SLENDERMOD_LOG", envbuf, MAX_PATH * 2) > 0) logPath = envbuf;
    else logPath = std::wstring(g_stateDir) + L"\\logs\\mod.log";
    LogInit(logPath.c_str());
    Log("=== Slender Online mod v" MOD_VERSION " attached (pid=%lu) ===", (unsigned long)GetCurrentProcessId());
    Log("exeDir=%s stateDir=%s log=%s", WideToUtf8(g_gameDir[0] ? g_gameDir : L"?").c_str(), WideToUtf8(g_stateDir).c_str(), WideToUtf8(logPath).c_str());
    AddVectoredExceptionHandler(1, CrashVeh);
    D3dInit();
    // Repack route: serve the vanilla files that are not in the loader subset straight from the
    // repack exe (SLENDERMOD_VFS_EXE set by the launcher from --vfs-exe).
    {
        wchar_t vfsExe[MAX_PATH * 2] = {0};
        if (GetEnvironmentVariableW(L"SLENDERMOD_VFS_EXE", vfsExe, MAX_PATH * 2) > 0 && vfsExe[0]) {
            Log("vfs: repack exe %s", WideToUtf8(vfsExe).c_str());
            if (slvfs::VfsInit(g_gameDir, vfsExe)) {
                Log("vfs: active, game files served directly from the repack exe (loader dir %s)", WideToUtf8(g_gameDir).c_str());
            } else {
                Log("vfs: INIT FAILED, normal filesystem used");
                g_vfsFailed = true;
            }
        }
    }
    InstallStateHooks(GetModuleHandleW(nullptr));
    MakeReadyEvent();
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        MakeProcessDpiAware();
        std::wstring game = ExeDir();
        wcsncpy(g_gameDir, game.c_str(), MAX_PATH - 1);
        g_gameDir[MAX_PATH - 1] = 0;
        wchar_t envbuf[MAX_PATH] = {0};
        if (GetEnvironmentVariableW(L"SLENDERMOD_STATE_DIR", envbuf, MAX_PATH) > 0) {
            wcsncpy(g_stateDir, envbuf, MAX_PATH - 1);
            g_stateDir[MAX_PATH - 1] = 0;
        } else {
            std::wstring docs = DocumentsDir();
            std::wstring st = docs + L"\\My Games\\Slender";
            wcsncpy(g_stateDir, st.c_str(), MAX_PATH - 1);
            g_stateDir[MAX_PATH - 1] = 0;
        }
        EnsureDirs(g_stateDir);
        g_park = EnvFlag(L"SLENDERMOD_PARK");
        g_mute = EnvFlag(L"SLENDERMOD_MUTE");
        g_noInput = EnvFlag(L"SLENDERMOD_NOINPUT");
        g_test_mode = EnvFlag(L"SLENDERMOD_TEST");
        g_active = 1;
        Init();
    } else if (reason == DLL_PROCESS_DETACH) {
        // Stop every hook before static state is torn down (a hook firing during exit would
        // touch destructed objects and exit with 0xC0000005).
        g_active = 0;
        Log("=== detach (hooks disabled) ===");
        LogShutdown();
    }
    return TRUE;
}
