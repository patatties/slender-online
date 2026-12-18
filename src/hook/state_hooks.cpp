// File / registry / audio hooks for Slender Online (own code).
// - logs every file and registry call the Unity player makes
// - redirects writes (output_log.txt, anything written next to the exe) to
//   Documents\My Games\Slender\{logs,cache}
// - redirects HKCU\Software\Parsec Productions\Slender (Unity PlayerPrefs) to
//   Documents\My Games\Slender\config\playerprefs.txt
// - mutes audio (waveOut/waveIn return an error) in test mode
#include "hook.h"
#include "iat.h"
#include "../common/log.h"
#include <shlobj.h>
#include <mmsystem.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <cstdio>
#include <cstring>

wchar_t g_gameDir[MAX_PATH];
wchar_t g_stateDir[MAX_PATH];
bool g_park = false;
bool g_mute = false;
bool g_test_mode = false;
bool g_noInput = false;

// ---------------------------------------------------------------- helpers ----
static bool StartsWithCI(const std::wstring& s, const std::wstring& p) {
    if (s.size() < p.size()) return false;
    return _wcsnicmp(s.c_str(), p.c_str(), p.size()) == 0;
}
static std::wstring Utf8ToWide(const char* s) {
    if (!s) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

typedef HANDLE (WINAPI* CreateFileW_t)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef HANDLE (WINAPI* CreateFileA_t)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef BOOL (WINAPI* CreateDirectoryW_t)(LPCWSTR, LPSECURITY_ATTRIBUTES);
typedef DWORD (WINAPI* GetFileAttributesW_t)(LPCWSTR);
typedef BOOL (WINAPI* DeleteFileW_t)(LPCWSTR);
typedef BOOL (WINAPI* MoveFileExW_t)(LPCWSTR, LPCWSTR, DWORD);
typedef BOOL (WINAPI* CopyFileW_t)(LPCWSTR, LPCWSTR, BOOL);
typedef HANDLE (WINAPI* FindFirstFileW_t)(LPCWSTR, LPWIN32_FIND_DATAW);
typedef HANDLE (WINAPI* FindFirstFileA_t)(LPCSTR, LPWIN32_FIND_DATAA);
typedef HMODULE (WINAPI* LoadLibraryA_t)(LPCSTR);
typedef HMODULE (WINAPI* LoadLibraryW_t)(LPCWSTR);
typedef FARPROC (WINAPI* GetProcAddress_t)(HMODULE, LPCSTR);
typedef MMRESULT (WINAPI* WaveOutOpen_t)(HWAVEOUT*, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
typedef MMRESULT (WINAPI* WaveInOpen_t)(HWAVEIN*, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);

static CreateFileW_t oCreateFileW;
static CreateFileA_t oCreateFileA;
static CreateDirectoryW_t oCreateDirectoryW;
static GetFileAttributesW_t oGetFileAttributesW;
static DeleteFileW_t oDeleteFileW;
static MoveFileExW_t oMoveFileExW;
static CopyFileW_t oCopyFileW;
static FindFirstFileW_t oFindFirstFileW;
static FindFirstFileA_t oFindFirstFileA;
static LoadLibraryA_t oLoadLibraryA;
static LoadLibraryW_t oLoadLibraryW;
static GetProcAddress_t oGetProcAddress;
static WaveOutOpen_t oWaveOutOpen;
static WaveInOpen_t oWaveInOpen;

static void MakeDirs(const std::wstring& dir) {
    if (!oCreateDirectoryW) return;
    std::wstring cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if (dir[i] == L'\\' || dir[i] == L'/' || i + 1 == dir.size()) {
            if (cur.size() > 3) oCreateDirectoryW(cur.c_str(), nullptr);
        }
    }
}
static std::wstring ParentDir(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"" : p.substr(0, pos);
}

// Maps a write-intent path inside the game folder to My Games\Slender. Returns empty when unchanged.
static std::wstring MapWritePath(const wchar_t* path) {
    if (!path || !path[0] || !g_gameDir[0]) return L"";
    wchar_t full[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(path, MAX_PATH * 2, full, nullptr);
    if (n == 0 || n >= MAX_PATH * 2) return L"";
    std::wstring f(full);
    std::wstring root(g_gameDir);
    if (!StartsWithCI(f, root)) return L"";
    if (f.size() <= root.size() + 1) return L"";
    if (f[root.size()] != L'\\' && f[root.size()] != L'/') return L"";
    std::wstring rel = f.substr(root.size() + 1);
    std::wstring lower = rel;
    for (auto& c : lower) c = towlower(c);
    size_t slash = lower.find_last_of(L"\\/");
    std::wstring base = slash == std::wstring::npos ? lower : lower.substr(slash + 1);
    std::wstring target;
    if (base == L"output_log.txt" || base == L"player_log.txt")
        target = std::wstring(g_stateDir) + L"\\logs\\unity_output_log.txt";
    else
        target = std::wstring(g_stateDir) + L"\\cache\\" + rel;
    MakeDirs(ParentDir(target));
    return target;
}

// ---------------------------------------------------------------- files ----
static HANDLE WINAPI hCreateFileW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa,
                                  DWORD disp, DWORD flags, HANDLE tmpl) {
    if (!HookActive()) return oCreateFileW(name, access, share, sa, disp, flags, tmpl);
    std::wstring redirect;
    bool writeIntent = (access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0 ||
                       disp == CREATE_ALWAYS || disp == CREATE_NEW || disp == OPEN_ALWAYS || disp == TRUNCATE_EXISTING;
    if (writeIntent) {
        redirect = MapWritePath(name);
        if (!redirect.empty())
            Log("CreateFileW WRITE %s [access=%X disp=%d] -> REDIRECT %s", WideToUtf8(name ? name : L"(null)").c_str(), access, disp, WideToUtf8(redirect).c_str());
    }
    if (redirect.empty())
        Log("CreateFileW %s [access=%X disp=%d]", WideToUtf8(name ? name : L"(null)").c_str(), access, disp);
    if (!redirect.empty())
        return oCreateFileW(redirect.c_str(), access, share, sa, disp, flags, tmpl);
    return oCreateFileW(name, access, share, sa, disp, flags, tmpl);
}

static HANDLE WINAPI hCreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa,
                                  DWORD disp, DWORD flags, HANDLE tmpl) {
    if (!HookActive()) return oCreateFileA(name, access, share, sa, disp, flags, tmpl);
    std::wstring w = Utf8ToWide(name);
    bool writeIntent = (access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0 ||
                       disp == CREATE_ALWAYS || disp == CREATE_NEW || disp == OPEN_ALWAYS || disp == TRUNCATE_EXISTING;
    std::wstring redirect;
    if (writeIntent) redirect = MapWritePath(w.c_str());
    if (!redirect.empty()) {
        Log("CreateFileA WRITE %s [access=%X disp=%d] -> REDIRECT %s", name ? name : "(null)", access, disp, WideToUtf8(redirect).c_str());
        return oCreateFileW(redirect.c_str(), access, share, sa, disp, flags, tmpl);
    }
    Log("CreateFileA %s [access=%X disp=%d]", name ? name : "(null)", access, disp);
    return oCreateFileA(name, access, share, sa, disp, flags, tmpl);
}

static BOOL WINAPI hCreateDirectoryW(LPCWSTR name, LPSECURITY_ATTRIBUTES sa) {
    if (!HookActive()) return oCreateDirectoryW(name, sa);
    std::wstring redirect;
    if (g_gameDir[0] && name) {
        wchar_t full[MAX_PATH * 2];
        if (GetFullPathNameW(name, MAX_PATH * 2, full, nullptr) > 0) {
            std::wstring f(full);
            if (StartsWithCI(f, g_gameDir)) {
                redirect = std::wstring(g_stateDir) + L"\\cache\\" + f.substr(wcslen(g_gameDir) + 1);
                MakeDirs(redirect);
                Log("CreateDirectoryW %s -> REDIRECT %s", WideToUtf8(name).c_str(), WideToUtf8(redirect).c_str());
                return oCreateDirectoryW(redirect.c_str(), sa);
            }
        }
    }
    Log("CreateDirectoryW %s", WideToUtf8(name ? name : L"(null)").c_str());
    return oCreateDirectoryW(name, sa);
}

static DWORD WINAPI hGetFileAttributesW(LPCWSTR name) {
    if (!HookActive()) return oGetFileAttributesW(name);
    DWORD r = oGetFileAttributesW(name);
    Log("GetFileAttributesW %s -> %s(%08lX)", WideToUtf8(name ? name : L"(null)").c_str(), r == INVALID_FILE_ATTRIBUTES ? "missing" : "ok", r);
    return r;
}
static BOOL WINAPI hDeleteFileW(LPCWSTR name) {
    if (!HookActive()) return oDeleteFileW(name);
    std::wstring redirect = MapWritePath(name);
    if (!redirect.empty()) {
        Log("DeleteFileW %s -> REDIRECT %s", WideToUtf8(name && wcslen(name) ? name : L"(null)").c_str(), WideToUtf8(redirect).c_str());
        oDeleteFileW(redirect.c_str());
        return TRUE; // never delete inside the game folder
    }
    Log("DeleteFileW %s", WideToUtf8(name && wcslen(name) ? name : L"(null)").c_str());
    return oDeleteFileW(name);
}
static BOOL WINAPI hMoveFileExW(LPCWSTR a, LPCWSTR b, DWORD flags) {
    if (!HookActive()) return oMoveFileExW(a, b, flags);
    Log("MoveFileExW %s -> %s", WideToUtf8(a ? a : L"(null)").c_str(), WideToUtf8(b ? b : L"(null)").c_str());
    return oMoveFileExW(a, b, flags);
}
static BOOL WINAPI hCopyFileW(LPCWSTR a, LPCWSTR b, BOOL fail) {
    if (!HookActive()) return oCopyFileW(a, b, fail);
    Log("CopyFileW %s -> %s", WideToUtf8(a ? a : L"(null)").c_str(), WideToUtf8(b ? b : L"(null)").c_str());
    return oCopyFileW(a, b, fail);
}
static HANDLE WINAPI hFindFirstFileW(LPCWSTR name, LPWIN32_FIND_DATAW fd) {
    if (!HookActive()) return oFindFirstFileW(name, fd);
    HANDLE h = oFindFirstFileW(name, fd);
    Log("FindFirstFileW %s -> %p", WideToUtf8(name ? name : L"(null)").c_str(), h);
    return h;
}
static HANDLE WINAPI hFindFirstFileA(LPCSTR name, LPWIN32_FIND_DATAA fd) {
    if (!HookActive()) return oFindFirstFileA(name, fd);
    HANDLE h = oFindFirstFileA(name, fd);
    Log("FindFirstFileA %s -> %p", name ? name : "(null)", h);
    return h;
}

// ------------------------------------------------------------- lib loading ----
static HMODULE WINAPI hLoadLibraryA(LPCSTR name) {
    if (!HookActive()) return oLoadLibraryA(name);
    HMODULE h = oLoadLibraryA(name);
    Log("LoadLibraryA %s -> %p", name ? name : "(null)", h);
    if (name) return D3dOnLoadLibrary(name, h);
    return h;
}
static HMODULE WINAPI hLoadLibraryW(LPCWSTR name) {
    if (!HookActive()) return oLoadLibraryW(name);
    HMODULE h = oLoadLibraryW(name);
    Log("LoadLibraryW %s -> %p", WideToUtf8(name ? name : L"(null)").c_str(), h);
    if (name) {
        std::string a = WideToUtf8(name);
        return D3dOnLoadLibrary(a.c_str(), h);
    }
    return h;
}
static bool NameInteresting(const char* n) {
    if (!n) return false;
    return strstr(n, "Direct3D") || strstr(n, "CreateDXGI") || strstr(n, "XInput") || strstr(n, "d3d");
}
static FARPROC WINAPI hGetProcAddress(HMODULE mod, LPCSTR name) {
    if (!HookActive()) return oGetProcAddress(mod, name);
    FARPROC p = oGetProcAddress(mod, name);
    if (NameInteresting(name)) Log("GetProcAddress %p %s -> %p", mod, name ? name : "(null)", (void*)p);
    return reinterpret_cast<FARPROC>(D3dOnGetProcAddress(mod, name ? name : "", reinterpret_cast<void*>(p)));
}

// --------------------------------------------------------------- dialogs ----
// Unity 3.5 shows the "Slender Configuration" ScreenSelector dialog (#32770) on start.
typedef INT_PTR (WINAPI* DialogBoxParamW_t)(HINSTANCE, LPCWSTR, HWND, DLGPROC, LPARAM);
typedef INT_PTR (WINAPI* DialogBoxParamA_t)(HINSTANCE, LPCSTR, HWND, DLGPROC, LPARAM);
typedef HWND (WINAPI* CreateDialogParamW_t)(HINSTANCE, LPCWSTR, HWND, DLGPROC, LPARAM);
typedef HWND (WINAPI* CreateDialogParamA_t)(HINSTANCE, LPCSTR, HWND, DLGPROC, LPARAM);
static DialogBoxParamW_t oDialogBoxParamW;
static DialogBoxParamA_t oDialogBoxParamA;
static CreateDialogParamW_t oCreateDialogParamW;
static CreateDialogParamA_t oCreateDialogParamA;
// Unity 3.5's "Slender Configuration" ScreenSelector dialog always blocks the start. In v0.2.0
// the launcher owns resolution/mode/fps, so the dialog is skipped on every launch path
// (production and test, also when TwoFly starts the launcher).
static INT_PTR WINAPI hDialogBoxParamW(HINSTANCE h, LPCWSTR tpl, HWND owner, DLGPROC proc, LPARAM lp) {
    if (!HookActive()) return oDialogBoxParamW(h, tpl, owner, proc, lp);
    Log("DialogBoxParamW tpl=%p owner=%p -> SKIPPED (IDOK, launcher owns display settings)", (const void*)tpl, owner);
    return IDOK;
}
static INT_PTR WINAPI hDialogBoxParamA(HINSTANCE h, LPCSTR tpl, HWND owner, DLGPROC proc, LPARAM lp) {
    if (!HookActive()) return oDialogBoxParamA(h, tpl, owner, proc, lp);
    Log("DialogBoxParamA tpl=%p owner=%p -> SKIPPED (IDOK, launcher owns display settings)", (const void*)tpl, owner);
    return IDOK;
}
static HWND WINAPI hCreateDialogParamW(HINSTANCE h, LPCWSTR tpl, HWND owner, DLGPROC proc, LPARAM lp) {
    Log("CreateDialogParamW tpl=%p owner=%p", (const void*)tpl, owner);
    return oCreateDialogParamW(h, tpl, owner, proc, lp);
}
static HWND WINAPI hCreateDialogParamA(HINSTANCE h, LPCSTR tpl, HWND owner, DLGPROC proc, LPARAM lp) {
    Log("CreateDialogParamA tpl=%s owner=%p", tpl && ((uintptr_t)tpl > 0x10000) ? tpl : "(int)", owner);
    return oCreateDialogParamA(h, tpl, owner, proc, lp);
}

// ---------------------------------------------------------------- registry ----
typedef LONG (WINAPI* RegOpenKeyExW_t)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
typedef LONG (WINAPI* RegCreateKeyExW_t)(HKEY, LPCWSTR, DWORD, LPWSTR, DWORD, REGSAM, LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD);
typedef LONG (WINAPI* RegQueryValueExW_t)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG (WINAPI* RegSetValueExW_t)(HKEY, LPCWSTR, DWORD, DWORD, const BYTE*, DWORD);
typedef LONG (WINAPI* RegDeleteValueW_t)(HKEY, LPCWSTR);
typedef LONG (WINAPI* RegDeleteValueA_t)(HKEY, LPCSTR);
typedef LONG (WINAPI* RegCloseKey_t)(HKEY);
typedef LONG (WINAPI* RegCreateKeyA_t)(HKEY, LPCSTR, PHKEY);
typedef LONG (WINAPI* RegOpenKeyExA_t)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
typedef LONG (WINAPI* RegQueryValueExA_t)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG (WINAPI* RegSetValueExA_t)(HKEY, LPCSTR, DWORD, DWORD, const BYTE*, DWORD);

static RegOpenKeyExW_t oRegOpenKeyExW;
static RegCreateKeyExW_t oRegCreateKeyExW;
static RegQueryValueExW_t oRegQueryValueExW;
static RegSetValueExW_t oRegSetValueExW;
static RegDeleteValueW_t oRegDeleteValueW;
static RegDeleteValueA_t oRegDeleteValueA;
static RegCloseKey_t oRegCloseKey;
static RegCreateKeyA_t oRegCreateKeyA;
static RegOpenKeyExA_t oRegOpenKeyExA;
static RegQueryValueExA_t oRegQueryValueExA;
static RegSetValueExA_t oRegSetValueExA;

static const wchar_t* kRegRoot = L"Software\\Parsec Productions\\Slender";
struct FakeKey { DWORD magic; std::wstring path; };
static const DWORD kFakeMagic = 0x534C4E44; // 'SLND'

struct RegVal {
    std::wstring name;      // original case
    DWORD type = REG_SZ;
    std::vector<BYTE> data;
};
struct RegKey {
    std::wstring orig;      // lower-case key path -> original path
    std::map<std::wstring, RegVal> values; // lower-case value name -> value
};
static std::map<std::wstring, RegKey> g_reg;
static CRITICAL_SECTION g_regCs;

static std::wstring RegPrefsPath() {
    return std::wstring(g_stateDir) + L"\\config\\playerprefs.txt";
}
static std::string HexEncode(const std::vector<BYTE>& d) {
    static const char* h = "0123456789abcdef";
    std::string s;
    s.reserve(d.size() * 2);
    for (BYTE b : d) { s.push_back(h[b >> 4]); s.push_back(h[b & 15]); }
    return s;
}
static std::vector<BYTE> HexDecode(const std::string& s) {
    std::vector<BYTE> d;
    for (size_t i = 0; i + 1 < s.size(); i += 2) {
        auto v = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0; };
        d.push_back((BYTE)((v(s[i]) << 4) | v(s[i + 1])));
    }
    return d;
}
static void RegLoad() {
    FILE* f = nullptr;
    _wfopen_s(&f, RegPrefsPath().c_str(), L"rb");
    if (!f) return;
    std::string content;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) content.append(buf, n);
    fclose(f);
    size_t pos = 0;
    while (pos < content.size()) {
        size_t eol = content.find('\n', pos);
        if (eol == std::string::npos) eol = content.size();
        std::string line = content.substr(pos, eol - pos);
        pos = eol + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::vector<std::string> parts;
        size_t p = 0;
        while (true) {
            size_t t = line.find('\t', p);
            if (t == std::string::npos) { parts.push_back(line.substr(p)); break; }
            parts.push_back(line.substr(p, t - p));
            p = t + 1;
        }
        if (parts[0] == "K" && parts.size() >= 2) {
            std::wstring k = Utf8ToWide(parts[1].c_str());
            std::wstring kl = k;
            for (auto& c : kl) c = towlower(c);
            g_reg[kl].orig = k;
        } else if (parts[0] == "V" && parts.size() >= 5) {
            std::wstring k = Utf8ToWide(parts[1].c_str());
            std::wstring kl = k;
            for (auto& c : kl) c = towlower(c);
            RegKey& rk = g_reg[kl];
            if (rk.orig.empty()) rk.orig = k;
            RegVal v;
            v.name = Utf8ToWide(parts[2].c_str());
            v.type = (DWORD)strtoul(parts[3].c_str(), nullptr, 10);
            v.data = HexDecode(parts[4]);
            std::wstring nl = v.name;
            for (auto& c : nl) c = towlower(c);
            rk.values[nl] = v;
        }
    }
}
static void RegSave() {
    MakeDirs(ParentDir(RegPrefsPath()));
    FILE* f = nullptr;
    _wfopen_s(&f, RegPrefsPath().c_str(), L"wb");
    if (!f) return;
    for (auto& kv : g_reg) {
        std::string k = WideToUtf8(kv.second.orig);
        fprintf(f, "K\t%s\n", k.c_str());
        for (auto& vv : kv.second.values) {
            const RegVal& v = vv.second;
            std::string nm = WideToUtf8(v.name);
            fprintf(f, "V\t%s\t%s\t%lu\t%s\n", k.c_str(), nm.c_str(), (unsigned long)v.type, HexEncode(v.data).c_str());
        }
    }
    fclose(f);
}
static std::set<HKEY>& LiveFakes() { static std::set<HKEY> s; return s; }
static bool IsFake(HKEY h) { return LiveFakes().count(h) != 0; }

static bool RegPathW(HKEY parent, LPCWSTR sub, std::wstring& full) {
    if (IsFake(parent)) {
        FakeKey* fk = reinterpret_cast<FakeKey*>(parent);
        full = fk->path;
        if (sub && sub[0]) { if (!full.empty()) full += L"\\"; full += sub; }
        return true;
    }
    if (parent == HKEY_CURRENT_USER) { full = sub ? sub : L""; return true; }
    return false;
}
static bool InOurReg(const std::wstring& full) {
    return StartsWithCI(full, kRegRoot);
}
static HKEY MakeFake(const std::wstring& path) {
    std::wstring l = path;
    for (auto& c : l) c = towlower(c);
    RegKey& rk = g_reg[l];
    if (rk.orig.empty()) rk.orig = path;
    auto* fk = new FakeKey{kFakeMagic, rk.orig};
    LiveFakes().insert(reinterpret_cast<HKEY>(fk));
    return reinterpret_cast<HKEY>(fk);
}
static void DropFake(HKEY h) {
    if (!IsFake(h)) return;
    LiveFakes().erase(h);
    delete reinterpret_cast<FakeKey*>(h);
}

static LONG WINAPI hRegOpenKeyExW(HKEY parent, LPCWSTR sub, DWORD opts, REGSAM sam, PHKEY outKey) {
    if (!HookActive()) return oRegOpenKeyExW(parent, sub, opts, sam, outKey);
    std::wstring full;
    if (RegPathW(parent, sub, full) && InOurReg(full)) {
        Log("RegOpenKeyExW %s -> FAKE (My Games config)", WideToUtf8(full).c_str());
        if (outKey) *outKey = MakeFake(full);
        return ERROR_SUCCESS;
    }
    LONG r = oRegOpenKeyExW(parent, sub, opts, sam, outKey);
    Log("RegOpenKeyExW %s -> %ld", WideToUtf8(sub ? sub : L"(null)").c_str(), r);
    return r;
}
static LONG WINAPI hRegCreateKeyExW(HKEY parent, LPCWSTR sub, DWORD reserved, LPWSTR cls, DWORD opts, REGSAM sam,
                                    LPSECURITY_ATTRIBUTES sa, PHKEY outKey, LPDWORD disp) {
    if (!HookActive()) return oRegCreateKeyExW(parent, sub, reserved, cls, opts, sam, sa, outKey, disp);
    std::wstring full;
    if (RegPathW(parent, sub, full) && InOurReg(full)) {
        Log("RegCreateKeyExW %s -> FAKE", WideToUtf8(full).c_str());
        if (outKey) *outKey = MakeFake(full);
        if (disp) *disp = REG_CREATED_NEW_KEY;
        return ERROR_SUCCESS;
    }
    LONG r = oRegCreateKeyExW(parent, sub, reserved, cls, opts, sam, sa, outKey, disp);
    Log("RegCreateKeyExW %s -> %ld", WideToUtf8(sub ? sub : L"(null)").c_str(), r);
    return r;
}
static LONG WINAPI hRegCreateKeyA(HKEY parent, LPCSTR sub, PHKEY outKey) {
    if (!HookActive()) return oRegCreateKeyA(parent, sub, outKey);
    std::wstring full;
    if (RegPathW(parent, Utf8ToWide(sub).c_str(), full) && InOurReg(full)) {
        Log("RegCreateKeyA %s -> FAKE", WideToUtf8(full).c_str());
        if (outKey) *outKey = MakeFake(full);
        return ERROR_SUCCESS;
    }
    LONG r = oRegCreateKeyA(parent, sub, outKey);
    Log("RegCreateKeyA %s -> %ld", sub ? sub : "(null)", r);
    return r;
}
static LONG WINAPI hRegOpenKeyExA(HKEY parent, LPCSTR sub, DWORD opts, REGSAM sam, PHKEY outKey) {
    if (!HookActive()) return oRegOpenKeyExA(parent, sub, opts, sam, outKey);
    return hRegOpenKeyExW(parent, Utf8ToWide(sub).c_str(), opts, sam, outKey);
}
static LONG WINAPI hRegQueryValueExW(HKEY h, LPCWSTR name, LPDWORD res, LPDWORD type, LPBYTE data, LPDWORD cb) {
    if (!HookActive()) return oRegQueryValueExW(h, name, res, type, data, cb);
    if (IsFake(h)) {
        FakeKey* fk = reinterpret_cast<FakeKey*>(h);
        std::wstring kl = fk->path;
        for (auto& c : kl) c = towlower(c);
        auto it = g_reg.find(kl);
        std::wstring nl = name ? name : L"";
        for (auto& c : nl) c = towlower(c);
        if (it != g_reg.end()) {
            auto vit = it->second.values.find(nl);
            if (vit != it->second.values.end()) {
                const RegVal& v = vit->second;
                if (type) *type = v.type;
                if (cb) {
                    DWORD need = (DWORD)v.data.size();
                    if (!data) { *cb = need; }
                    else if (*cb < need) { *cb = need; return ERROR_MORE_DATA; }
                    else { memcpy(data, v.data.data(), need); *cb = need; }
                }
                if (v.type == REG_DWORD && v.data.size() >= 4) {
                    DWORD dv = 0; memcpy(&dv, v.data.data(), 4);
                    Log("RegQueryValueExW %s\\%s -> HIT %lu bytes (fake) dword=%lu", WideToUtf8(fk->path).c_str(), WideToUtf8(name ? name : L"(default)").c_str(), (unsigned long)v.data.size(), (unsigned long)dv);
                } else {
                    Log("RegQueryValueExW %s\\%s -> HIT %lu bytes (fake)", WideToUtf8(fk->path).c_str(), WideToUtf8(name ? name : L"(default)").c_str(), (unsigned long)v.data.size());
                }
                return ERROR_SUCCESS;
            }
        }
        if (cb) *cb = 0;
        Log("RegQueryValueExW %s\\%s -> MISS (fake)", WideToUtf8(fk->path).c_str(), WideToUtf8(name ? name : L"(default)").c_str());
        return ERROR_FILE_NOT_FOUND;
    }
    LONG r = oRegQueryValueExW(h, name, res, type, data, cb);
    Log("RegQueryValueExW %s -> %ld", WideToUtf8(name ? name : L"(default)").c_str(), r);
    return r;
}
static LONG WINAPI hRegQueryValueExA(HKEY h, LPCSTR name, LPDWORD res, LPDWORD type, LPBYTE data, LPDWORD cb) {
    if (!HookActive()) return oRegQueryValueExA(h, name, res, type, data, cb);
    if (IsFake(h)) return hRegQueryValueExW(h, Utf8ToWide(name).c_str(), res, type, data, cb);
    LONG r = oRegQueryValueExA(h, name, res, type, data, cb);
    Log("RegQueryValueExA %s -> %ld", name ? name : "(default)", r);
    return r;
}
static LONG WINAPI hRegSetValueExW(HKEY h, LPCWSTR name, DWORD reserved, DWORD type, const BYTE* data, DWORD cb) {
    if (!HookActive()) return oRegSetValueExW(h, name, reserved, type, data, cb);
    if (IsFake(h)) {
        FakeKey* fk = reinterpret_cast<FakeKey*>(h);
        std::wstring kl = fk->path;
        for (auto& c : kl) c = towlower(c);
        RegKey& rk = g_reg[kl];
        if (rk.orig.empty()) rk.orig = fk->path;
        RegVal v;
        v.name = name ? name : L"";
        v.type = type;
        if (data && cb) v.data.assign(data, data + cb);
        std::wstring nl = v.name;
        for (auto& c : nl) c = towlower(c);
        rk.values[nl] = v;
        EnterCriticalSection(&g_regCs);
        RegSave();
        LeaveCriticalSection(&g_regCs);
        std::string text = (type == REG_SZ && data && cb) ? std::string(reinterpret_cast<const char*>(data), strnlen(reinterpret_cast<const char*>(data), cb)) : std::string();
        Log("RegSetValueExW %s\\%s type=%lu cb=%lu -> FAKE (saved to playerprefs.txt) %s", WideToUtf8(fk->path).c_str(), WideToUtf8(v.name).c_str(),
            (unsigned long)type, (unsigned long)cb, text.c_str());
        return ERROR_SUCCESS;
    }
    LONG r = oRegSetValueExW(h, name, reserved, type, data, cb);
    Log("RegSetValueExW %s -> %ld", WideToUtf8(name ? name : L"(default)").c_str(), r);
    return r;
}
static LONG WINAPI hRegSetValueExA(HKEY h, LPCSTR name, DWORD reserved, DWORD type, const BYTE* data, DWORD cb) {
    if (!HookActive()) return oRegSetValueExA(h, name, reserved, type, data, cb);
    if (IsFake(h)) return hRegSetValueExW(h, Utf8ToWide(name).c_str(), reserved, type, data, cb);
    LONG r = oRegSetValueExA(h, name, reserved, type, data, cb);
    Log("RegSetValueExA %s -> %ld", name ? name : "(default)", r);
    return r;
}
static LONG WINAPI hRegDeleteValueW(HKEY h, LPCWSTR name) {
    if (!HookActive()) return oRegDeleteValueW(h, name);
    if (IsFake(h)) {
        FakeKey* fk = reinterpret_cast<FakeKey*>(h);
        std::wstring kl = fk->path;
        for (auto& c : kl) c = towlower(c);
        std::wstring nl = name ? name : L"";
        for (auto& c : nl) c = towlower(c);
        g_reg[kl].values.erase(nl);
        EnterCriticalSection(&g_regCs);
        RegSave();
        LeaveCriticalSection(&g_regCs);
        Log("RegDeleteValueW %s\\%s -> FAKE", WideToUtf8(fk->path).c_str(), WideToUtf8(name ? name : L"(default)").c_str());
        return ERROR_SUCCESS;
    }
    LONG r = oRegDeleteValueW(h, name);
    Log("RegDeleteValueW %s -> %ld", WideToUtf8(name ? name : L"(default)").c_str(), r);
    return r;
}
static LONG WINAPI hRegDeleteValueA(HKEY h, LPCSTR name) {
    if (!HookActive()) return oRegDeleteValueA(h, name);
    if (IsFake(h)) return hRegDeleteValueW(h, Utf8ToWide(name).c_str());
    LONG r = oRegDeleteValueA(h, name);
    Log("RegDeleteValueA %s -> %ld", name ? name : "(default)", r);
    return r;
}
static LONG WINAPI hRegCloseKey(HKEY h) {
    if (!HookActive()) return oRegCloseKey(h);
    if (IsFake(h)) {
        Log("RegCloseKey %s (fake)", WideToUtf8(reinterpret_cast<FakeKey*>(h)->path).c_str());
        DropFake(h);
        return ERROR_SUCCESS;
    }
    return oRegCloseKey(h);
}

// ------------------------------------------------------------------ audio ----
static MMRESULT WINAPI hWaveOutOpen(HWAVEOUT* h, UINT id, LPCWAVEFORMATEX fmt, DWORD_PTR cb, DWORD_PTR inst, DWORD flags) {
    if (!HookActive()) return oWaveOutOpen(h, id, fmt, cb, inst, flags);
    Log("waveOutOpen id=%u -> MUTED", id);
    return MMSYSERR_NOMEM;
}
static MMRESULT WINAPI hWaveInOpen(HWAVEIN* h, UINT id, LPCWAVEFORMATEX fmt, DWORD_PTR cb, DWORD_PTR inst, DWORD flags) {
    if (!HookActive()) return oWaveInOpen(h, id, fmt, cb, inst, flags);
    Log("waveInOpen id=%u -> MUTED", id);
    return MMSYSERR_NOMEM;
}

// ------------------------------------------------------------ input capture ----
typedef BOOL (WINAPI* ClipCursor_t)(const RECT*);
static ClipCursor_t oClipCursor;
static BOOL WINAPI hClipCursor(const RECT* r) {
    if (!HookActive()) return oClipCursor(r);
    Log("ClipCursor -> blocked (no input capture)");
    return TRUE;
}

// ------------------------------------------------------------------ install ----
static void Hook(HMODULE m, const char* dll, const char* fn, void* hook, void** orig, bool required) {
    if (!PatchIat(m, dll, fn, hook, orig)) {
        if (required) Log("IAT: %s!%s NOT imported", dll, fn);
    }
}

void InstallStateHooks(HMODULE m) {
    InitializeCriticalSection(&g_regCs);
    RegLoad();

    Hook(m, "KERNEL32.dll", "CreateFileW", (void*)hCreateFileW, (void**)&oCreateFileW, true);
    Hook(m, "KERNEL32.dll", "CreateFileA", (void*)hCreateFileA, (void**)&oCreateFileA, true);
    Hook(m, "KERNEL32.dll", "CreateDirectoryW", (void*)hCreateDirectoryW, (void**)&oCreateDirectoryW, false);
    Hook(m, "KERNEL32.dll", "GetFileAttributesW", (void*)hGetFileAttributesW, (void**)&oGetFileAttributesW, false);
    Hook(m, "KERNEL32.dll", "DeleteFileW", (void*)hDeleteFileW, (void**)&oDeleteFileW, false);
    Hook(m, "KERNEL32.dll", "MoveFileExW", (void*)hMoveFileExW, (void**)&oMoveFileExW, false);
    Hook(m, "KERNEL32.dll", "CopyFileW", (void*)hCopyFileW, (void**)&oCopyFileW, false);
    Hook(m, "KERNEL32.dll", "FindFirstFileW", (void*)hFindFirstFileW, (void**)&oFindFirstFileW, false);
    Hook(m, "KERNEL32.dll", "FindFirstFileA", (void*)hFindFirstFileA, (void**)&oFindFirstFileA, false);
    Hook(m, "KERNEL32.dll", "LoadLibraryA", (void*)hLoadLibraryA, (void**)&oLoadLibraryA, true);
    Hook(m, "KERNEL32.dll", "LoadLibraryW", (void*)hLoadLibraryW, (void**)&oLoadLibraryW, true);
    Hook(m, "KERNEL32.dll", "GetProcAddress", (void*)hGetProcAddress, (void**)&oGetProcAddress, true);

    Hook(m, "ADVAPI32.dll", "RegOpenKeyExW", (void*)hRegOpenKeyExW, (void**)&oRegOpenKeyExW, true);
    Hook(m, "ADVAPI32.dll", "RegCreateKeyExW", (void*)hRegCreateKeyExW, (void**)&oRegCreateKeyExW, true);
    Hook(m, "ADVAPI32.dll", "RegCreateKeyA", (void*)hRegCreateKeyA, (void**)&oRegCreateKeyA, true);
    Hook(m, "ADVAPI32.dll", "RegOpenKeyExA", (void*)hRegOpenKeyExA, (void**)&oRegOpenKeyExA, true);
    Hook(m, "ADVAPI32.dll", "RegQueryValueExW", (void*)hRegQueryValueExW, (void**)&oRegQueryValueExW, true);
    Hook(m, "ADVAPI32.dll", "RegQueryValueExA", (void*)hRegQueryValueExA, (void**)&oRegQueryValueExA, true);
    Hook(m, "ADVAPI32.dll", "RegSetValueExW", (void*)hRegSetValueExW, (void**)&oRegSetValueExW, true);
    Hook(m, "ADVAPI32.dll", "RegSetValueExA", (void*)hRegSetValueExA, (void**)&oRegSetValueExA, true);
    Hook(m, "ADVAPI32.dll", "RegDeleteValueW", (void*)hRegDeleteValueW, (void**)&oRegDeleteValueW, false);
    Hook(m, "ADVAPI32.dll", "RegDeleteValueA", (void*)hRegDeleteValueA, (void**)&oRegDeleteValueA, false);
    Hook(m, "ADVAPI32.dll", "RegCloseKey", (void*)hRegCloseKey, (void**)&oRegCloseKey, true);

    Hook(m, "USER32.dll", "DialogBoxParamW", (void*)hDialogBoxParamW, (void**)&oDialogBoxParamW, false);
    Hook(m, "USER32.dll", "DialogBoxParamA", (void*)hDialogBoxParamA, (void**)&oDialogBoxParamA, false);
    Hook(m, "USER32.dll", "CreateDialogParamW", (void*)hCreateDialogParamW, (void**)&oCreateDialogParamW, false);
    Hook(m, "USER32.dll", "CreateDialogParamA", (void*)hCreateDialogParamA, (void**)&oCreateDialogParamA, false);
    if (g_mute) {
        Hook(m, "WINMM.dll", "waveOutOpen", (void*)hWaveOutOpen, (void**)&oWaveOutOpen, false);
        Hook(m, "WINMM.dll", "waveInOpen", (void*)hWaveInOpen, (void**)&oWaveInOpen, false);
    }
    if (g_noInput || g_test_mode) {
        Hook(m, "USER32.dll", "ClipCursor", (void*)hClipCursor, (void**)&oClipCursor, false);
    }
    Log("state hooks installed (gameDir=%s stateDir=%s park=%d mute=%d)", WideToUtf8(g_gameDir).c_str(), WideToUtf8(g_stateDir).c_str(), g_park ? 1 : 0, g_mute ? 1 : 0);
}
