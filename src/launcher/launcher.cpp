// Slender Online launcher (own code). GUI subsystem, no console.
// Starts the Unity game suspended, injects the mod DLL via CreateRemoteThread(LoadLibraryW),
// waits for it, and (test mode) kills it after --run-seconds.
#include "../common/log.h"
#include <shlobj.h>
#include <string>
#include <vector>
#include <cstdio>

#ifndef MOD_VERSION
#define MOD_VERSION "0.0.0-dev"
#endif

static std::wstring g_stateDir;

static std::wstring ExeDir() {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path, n);
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : p.substr(0, pos);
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
static std::wstring DocumentsDir() {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p)) && p) out = p;
    if (p) CoTaskMemFree(p);
    return out;
}
static std::wstring Quote(const std::wstring& s) {
    std::wstring r = L"\"";
    for (wchar_t c : s) { if (c == L'"') r += L'\\'; r.push_back(c); }
    r += L"\"";
    return r;
}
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

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring game, dll, logPath, stateDir, shotsDir, shotAt, res = L"1280x720";
    int runSeconds = 0;
    bool test = false, park = false, mute = false, windowed = false, fullscreen = false, d3d9ex = false, useLogFile = true;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return (i + 1 < argc) ? argv[++i] : L""; };
        if (a == L"--game") game = next();
        else if (a == L"--dll") dll = next();
        else if (a == L"--log") logPath = next();
        else if (a == L"--state") stateDir = next();
        else if (a == L"--shots") shotsDir = next();
        else if (a == L"--shot-at") shotAt = next();
        else if (a == L"--res") res = next();
        else if (a == L"--run-seconds") runSeconds = _wtoi(next().c_str());
        else if (a == L"--test") test = true;
        else if (a == L"--park") park = true;
        else if (a == L"--mute") mute = true;
        else if (a == L"--windowed") windowed = true;
        else if (a == L"--fullscreen") fullscreen = true;
        else if (a == L"--d3d9ex") d3d9ex = true;
        else if (a == L"--no-logfile") useLogFile = false;
        else if (a.rfind(L"--", 0) != 0 && game.empty()) game = a;
    }
    if (stateDir.empty()) {
        wchar_t envbuf[MAX_PATH] = {0};
        if (GetEnvironmentVariableW(L"SLENDERMOD_STATE_DIR", envbuf, MAX_PATH) > 0) stateDir = envbuf;
        else stateDir = DocumentsDir() + L"\\My Games\\Slender";
    }
    MakeDirs(stateDir + L"\\logs");
    MakeDirs(stateDir + L"\\config");
    MakeDirs(stateDir + L"\\saves");
    MakeDirs(stateDir + L"\\cache");
    if (logPath.empty()) logPath = stateDir + L"\\logs\\launcher.log";
    LogInit(logPath.c_str());
    Log("=== Slender Online launcher v" MOD_VERSION " ===");
    if (game.empty()) {
        Log("no --game <exe> given");
        LogShutdown();
        return 2;
    }
    if (dll.empty()) {
        dll = ExeDir() + L"\\slender_mod.dll";
    }
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) {
        Log("mod DLL not found: %s", WideToUtf8(dll).c_str());
        LogShutdown();
        return 3;
    }
    if (test) { park = true; mute = true; windowed = true; }
    if (windowed) fullscreen = false;
    Log("game=%s dll=%s test=%d park=%d mute=%d windowed=%d res=%s runSeconds=%d",
        WideToUtf8(game).c_str(), WideToUtf8(dll).c_str(), test, park, mute, windowed, WideToUtf8(res).c_str(), runSeconds);

    // inherited environment for the mod DLL
    SetEnvironmentVariableW(L"SLENDERMOD_LOG", (stateDir + L"\\logs\\mod.log").c_str());
    SetEnvironmentVariableW(L"SLENDERMOD_STATE_DIR", stateDir.c_str());
    SetEnvironmentVariableW(L"SLENDERMOD_PARK", park ? L"1" : L"0");
    SetEnvironmentVariableW(L"SLENDERMOD_TEST", test ? L"1" : L"0");
    SetEnvironmentVariableW(L"SLENDERMOD_MUTE", mute ? L"1" : L"0");
    SetEnvironmentVariableW(L"SLENDERMOD_D3D9EX", d3d9ex ? L"1" : L"0");
    if (!shotsDir.empty()) {
        MakeDirs(shotsDir);
        SetEnvironmentVariableW(L"SLENDERMOD_SHOT_DIR", shotsDir.c_str());
    } else {
        SetEnvironmentVariableW(L"SLENDERMOD_SHOT_DIR", L"");
    }
    SetEnvironmentVariableW(L"SLENDERMOD_SHOT_AT", shotAt.c_str());

    std::wstring cmd = Quote(game);
    if (test || windowed) {
        int w = 1280, h = 720;
        swscanf(res.c_str(), L"%dx%d", &w, &h);
        cmd += L" -screen-fullscreen 0 -screen-width " + std::to_wstring(w) + L" -screen-height " + std::to_wstring(h);
    } else if (fullscreen) {
        cmd += L" -screen-fullscreen 1";
    }
    if (useLogFile) {
        cmd += L" -logFile " + Quote(stateDir + L"\\logs\\unity_output_log.txt");
    }
    Log("cmd: %s", WideToUtf8(cmd).c_str());

    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::wstring cmdline = cmd;
    if (!CreateProcessW(game.c_str(), &cmdline[0], nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                        ExeDir().c_str(), &si, &pi)) {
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

    bool injected = Inject(pi.hProcess, dll);
    Log("injection %s", injected ? "OK" : "FAILED");
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    DWORD waitMs = runSeconds > 0 ? (DWORD)runSeconds * 1000 : INFINITE;
    DWORD wr = WaitForSingleObject(pi.hProcess, waitMs);
    DWORD exitCode = 0;
    if (wr == WAIT_TIMEOUT) {
        Log("%d seconds elapsed; terminating game pid=%lu", runSeconds, pi.dwProcessId);
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 3000);
        exitCode = 0;
    } else {
        GetExitCodeProcess(pi.hProcess, &exitCode);
        Log("game exited with code %lu", exitCode);
    }
    CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);
    Log("=== launcher done ===");
    LogShutdown();
    return (int)exitCode;
}
