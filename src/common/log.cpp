// Slender Online mod logging (own code). Uses kernel32 function pointers captured
// before any IAT hook is installed, so logging never recurses into our hooks.
#include "log.h"
#include <stdarg.h>
#include <stdio.h>

typedef HANDLE (WINAPI* CreateFileW_t)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef BOOL (WINAPI* WriteFile_t)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef BOOL (WINAPI* CloseHandle_t)(HANDLE);

static CreateFileW_t pCreateFileW;
static WriteFile_t pWriteFile;
static CloseHandle_t pCloseHandle;
static HANDLE g_logFile = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION g_logCs;
static bool g_logCsInit = false;
static thread_local bool g_inLog = false;

void LogInit(const wchar_t* path) {
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    pCreateFileW = reinterpret_cast<CreateFileW_t>(GetProcAddress(k32, "CreateFileW"));
    pWriteFile = reinterpret_cast<WriteFile_t>(GetProcAddress(k32, "WriteFile"));
    pCloseHandle = reinterpret_cast<CloseHandle_t>(GetProcAddress(k32, "CloseHandle"));
    if (!g_logCsInit) { InitializeCriticalSection(&g_logCs); g_logCsInit = true; }
    if (pCreateFileW)
        g_logFile = pCreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                 OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void LogShutdown() {
    if (g_logFile != INVALID_HANDLE_VALUE && pCloseHandle) {
        pCloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
}

bool LogActive() { return g_logFile != INVALID_HANDLE_VALUE; }

static void RawWrite(const char* utf8) {
    if (g_logFile == INVALID_HANDLE_VALUE || !pWriteFile) return;
    DWORD wr = 0;
    pWriteFile(g_logFile, utf8, (DWORD)strlen(utf8), &wr, nullptr);
}

static void Emit(const char* body) {
    if (!g_logCsInit || g_inLog) return;
    g_inLog = true;
    EnterCriticalSection(&g_logCs);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char head[80];
    int n = snprintf(head, sizeof head, "[%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu tid=%lu] ",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                     (unsigned long)GetCurrentProcessId(), (unsigned long)GetCurrentThreadId());
    RawWrite(head);
    if (n > 0) RawWrite(body);
    RawWrite("\r\n");
    LeaveCriticalSection(&g_logCs);
    g_inLog = false;
}

void Log(const char* fmt, ...) {
    if (!LogActive()) return;
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0 || buf[0] == 0) snprintf(buf, sizeof buf, "<fmt-fail '%s'>", fmt ? fmt : "(null)");
    Emit(buf);
}

void LogW(const wchar_t* fmt, ...) {
    if (!LogActive()) return;
    wchar_t wbuf[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(wbuf, sizeof(wbuf) / sizeof(wbuf[0]) - 1, fmt, ap);
    wbuf[sizeof(wbuf) / sizeof(wbuf[0]) - 1] = 0;
    va_end(ap);
    char buf[2048];
    WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, buf, sizeof buf, nullptr, nullptr);
    Emit(buf);
}

std::string WideToUtf8(const wchar_t* w) {
    if (!w) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

std::string WideToUtf8(const std::wstring& w) { return WideToUtf8(w.c_str()); }
