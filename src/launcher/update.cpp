// Self-updater of Slender Online (own code, AGENTS.md section 6).
//
// At start: GET <api>/repos/patatties/slender-online/releases/latest (short timeout ~3 s).
// Newer release -> download checksums.txt, the mod zip (slender-mod-<ver>.zip) and, when present,
// the launcher exe (slender-launcher-<ver>.exe). Every asset's SHA-256 is verified against
// checksums.txt (missing entry or mismatch = refuse, install nothing).
// - mod zip -> cache\mod\<ver>\ (launcher loads slender_mod.dll from there when it is newer)
// - launcher exe -> current exe renamed to .old, new exe moved in place, restarted with the
//   original arguments plus --after-update; .old is removed at the next start.
// Offline/404/HTTP error: start the current version, never block. Log: logs\update.log.
#include "update.h"
#include "../common/log.h"
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifndef MOD_VERSION
#define MOD_VERSION "0.0.0-dev"
#endif

namespace {

std::wstring g_updateLogPath;

void UpdLog(const std::string& msg) {
    Log("[update] %s", msg.c_str());
    if (g_updateLogPath.empty()) return;
    HANDLE f = CreateFileW(g_updateLogPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    char head[96];
    int n = snprintf(head, sizeof head, "[%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu] ",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                     (unsigned long)GetCurrentProcessId());
    DWORD wr = 0;
    if (n > 0) WriteFile(f, head, (DWORD)n, &wr, nullptr);
    WriteFile(f, msg.data(), (DWORD)msg.size(), &wr, nullptr);
    WriteFile(f, "\r\n", 2, &wr, nullptr);
    CloseHandle(f);
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}
bool FileExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
void MakeDirs(const std::wstring& dir) {
    std::wstring cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if (dir[i] == L'\\' || dir[i] == L'/' || i + 1 == dir.size()) {
            if (cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
        }
    }
}
std::wstring ParentDir(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : p.substr(0, pos);
}
bool WriteFileAll(const std::wstring& p, const void* data, size_t size) {
    MakeDirs(ParentDir(p));
    HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = size == 0 || (WriteFile(f, data, (DWORD)size, &wr, nullptr) && wr == size);
    CloseHandle(f);
    return ok;
}
void RemoveTree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring n = fd.cFileName;
            if (n == L"." || n == L"..") continue;
            std::wstring p = dir + n;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveTree(p + L"\\");
            else { SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW(p.c_str()); }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.substr(0, dir.size() - (dir.size() && (dir.back() == L'\\' || dir.back() == L'/') ? 1 : 0)).c_str());
}

// HTTP GET with short per-phase timeout. status = HTTP status (0 on network failure).
bool HttpGet(const std::wstring& url, DWORD timeoutMs, std::string& body, DWORD& status, std::wstring& err, size_t maxBytes = 128u << 20) {
    URL_COMPONENTS uc{sizeof uc};
    wchar_t host[256], path[4096];
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 4096;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { err = L"bad url"; return false; }
    HINTERNET ses = WinHttpOpen(L"slender-online-updater/" _CRT_WIDE(MOD_VERSION), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) ses = WinHttpOpen(L"slender-online-updater/" _CRT_WIDE(MOD_VERSION), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { err = L"WinHttpOpen " + std::to_wstring(GetLastError()); return false; }
    WinHttpSetTimeouts(ses, (int)timeoutMs, (int)timeoutMs, (int)timeoutMs, (int)timeoutMs);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                        : nullptr;
    bool ok = false;
    status = 0;
    if (req) {
        const wchar_t* hdr = L"User-Agent: slender-online-updater\r\nAccept: application/vnd.github+json, application/octet-stream\r\n";
        if (WinHttpSendRequest(req, hdr, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr)) {
            DWORD sz = sizeof status;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &sz, WINHTTP_NO_HEADER_INDEX);
            ok = true;
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(req, &avail)) { ok = false; err = L"read " + std::to_wstring(GetLastError()); break; }
                if (!avail) break;
                size_t o = body.size();
                if (o + avail > maxBytes) { ok = false; err = L"too large"; break; }
                body.resize(o + avail);
                DWORD got = 0;
                if (!WinHttpReadData(req, &body[o], avail, &got)) { ok = false; err = L"read " + std::to_wstring(GetLastError()); break; }
                body.resize(o + got);
            }
        } else {
            err = L"send/receive " + std::to_wstring(GetLastError());
        }
    } else {
        err = L"connect " + std::to_wstring(GetLastError());
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok;
}

std::string Sha256Hex(const void* data, size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32] = {};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        if (size) BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size), 0);
        BCryptFinishHash(hash, digest, sizeof(digest), 0);
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    char hex[65];
    for (int i = 0; i < 32; ++i) std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return std::string(hex, 64);
}
std::string Sha256File(const std::wstring& p) {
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
    for (int i = 0; i < 32; ++i) std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return std::string(hex, 64);
}

std::string JsonStringAt(const std::string& j, size_t start, const char* key) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k, start);
    if (p == std::string::npos) return "";
    p = j.find(':', p + k.size());
    if (p == std::string::npos) return "";
    p = j.find('"', p);
    if (p == std::string::npos) return "";
    std::string v;
    for (++p; p < j.size() && j[p] != '"'; ++p) {
        if (j[p] == '\\' && p + 1 < j.size()) { ++p; v += j[p]; }
        else v += j[p];
    }
    return v;
}

// Pulls name + browser_download_url out of every object in the "assets" array.
std::map<std::string, std::string> ParseAssets(const std::string& body) {
    std::map<std::string, std::string> out;
    size_t p = body.find("\"assets\"");
    if (p == std::string::npos) return out;
    p = body.find('[', p);
    if (p == std::string::npos) return out;
    int depth = 0;
    size_t objStart = std::string::npos;
    bool inStr = false;
    for (size_t i = p; i < body.size(); ++i) {
        char c = body[i];
        if (c == '\\' && inStr) { ++i; continue; }
        if (c == '"') { inStr = !inStr; continue; }
        if (inStr) continue;
        if (c == '{') {
            if (depth == 0) objStart = i;
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth == 0 && objStart != std::string::npos) {
                std::string obj = body.substr(objStart, i - objStart + 1);
                std::string name = JsonStringAt(obj, 0, "name");
                std::string url = JsonStringAt(obj, 0, "browser_download_url");
                if (!name.empty() && !url.empty()) out[name] = url;
                objStart = std::string::npos;
            }
        } else if (c == ']' && depth == 0) {
            break;
        }
    }
    return out;
}

bool CoreVersion(std::string s, int v[3]) {
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s = s.substr(1);
    v[0] = v[1] = v[2] = 0;
    return sscanf_s(s.c_str(), "%d.%d.%d", &v[0], &v[1], &v[2]) == 3;
}
int CompareCore(const int a[3], const int b[3]) {
    for (int i = 0; i < 3; ++i) if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    return 0;
}
std::string CoreString(const int v[3]) {
    char b[32];
    snprintf(b, sizeof b, "%d.%d.%d", v[0], v[1], v[2]);
    return b;
}
std::string Lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// Reads checksums.txt ("<sha256> *name" / "<sha256>  name") into name -> hex.
std::map<std::string, std::string> ParseChecksums(const std::string& text) {
    std::map<std::string, std::string> out;
    for (size_t p = 0; p < text.size();) {
        size_t e = text.find('\n', p);
        std::string l = text.substr(p, e == std::string::npos ? std::string::npos : e - p);
        p = e == std::string::npos ? text.size() : e + 1;
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        size_t sp = l.find_first_of(" \t");
        if (sp == std::string::npos) continue;
        size_t ns = l.find_first_not_of(" \t*", sp);
        if (ns == std::string::npos) continue;
        std::string name = l.substr(ns);
        size_t bs = name.find_last_of("\\/");
        if (bs != std::string::npos) name = name.substr(bs + 1);
        out[Lower(name)] = Lower(l.substr(0, sp));
    }
    return out;
}

// Unpacks a zip with the tar.exe that ships with Windows 10 1803+ (bsdtar: refuses absolute paths and "..").
bool Unzip(const std::wstring& zip, const std::wstring& dir) {
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring tar = std::wstring(sys) + L"\\tar.exe";
    if (!FileExistsW(tar)) { UpdLog("unpack: tar.exe not found"); return false; }
    MakeDirs(dir);
    std::wstring d = dir;
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    std::wstring cmd = L"\"" + tar + L"\" -xf \"" + zip + L"\" -C \"" + d + L"\"";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cl(cmd.begin(), cmd.end());
    cl.push_back(0);
    if (!CreateProcessW(tar.c_str(), cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, d.c_str(), &si, &pi)) {
        UpdLog("unpack: cannot run tar.exe");
        return false;
    }
    DWORD code = 1;
    if (WaitForSingleObject(pi.hProcess, 60000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (code) UpdLog("unpack: tar exit " + std::to_string(code));
    return code == 0;
}

bool HasPeHeader(const std::string& data) {
    if (data.size() < 0x40 || data[0] != 'M' || data[1] != 'Z') return false;
    uint32_t peOff = 0;
    memcpy(&peOff, data.data() + 0x3C, 4);
    return peOff + 4 <= data.size() && memcmp(data.data() + peOff, "PE\0\0", 4) == 0;
}

std::wstring QuoteArg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    for (wchar_t c : a) {
        if (c == L'"') out += L'\\';
        out += c;
    }
    return out + L"\"";
}

} // namespace

void CleanupOldFiles(const std::wstring& selfPath) {
    std::wstring old = selfPath + L".old";
    if (!FileExistsW(old)) return;
    if (DeleteFileW(old.c_str())) UpdLog("removed old launcher " + WideToUtf8(old));
    else UpdLog("old launcher still in use, removed at a later start: " + WideToUtf8(old));
}

UpdateResult RunUpdater(const UpdateOptions& o) {
    // --after-update: this process is the freshly installed launcher; clean up and skip the check.
    if (o.afterUpdate) {
        UpdLog(std::string("after-update: running v") + MOD_VERSION + ", skipping update check");
        return {UpdateStatus::UpToDate, 0};
    }
    if (!o.enabled) {
        UpdLog("updates disabled (deferred or --no-update); starting current version");
        return {UpdateStatus::Disabled, 2};
    }
    int cur[3];
    if (!CoreVersion(MOD_VERSION, cur)) { UpdLog("own version not understood"); return {UpdateStatus::Failed, 1}; }

    std::wstring base = o.apiBase;
    while (!base.empty() && base.back() == L'/') base.pop_back();
    std::wstring url = base + L"/repos/patatties/slender-online/releases/latest";
    std::string body;
    DWORD status = 0;
    std::wstring err;
    DWORD t0 = GetTickCount();
    if (!HttpGet(url, 1500, body, status, err)) {
        UpdLog("GitHub not reachable (" + WideToUtf8(err) + " after " + std::to_string(GetTickCount() - t0) +
               " ms); starting current version");
        return {UpdateStatus::Offline, 0};
    }
    if (status == 404) { UpdLog("no release published yet (404); starting current version"); return {UpdateStatus::Offline, 0}; }
    if (status != 200) { UpdLog("HTTP " + std::to_string(status) + "; starting current version"); return {UpdateStatus::Offline, 0}; }
    std::string tag = JsonStringAt(body, 0, "tag_name");
    int rel[3];
    if (tag.empty() || !CoreVersion(tag, rel)) { UpdLog("no usable tag_name in the release response"); return {UpdateStatus::Offline, 0}; }
    if (CompareCore(rel, cur) <= 0) {
        UpdLog(std::string("latest release ") + tag + ", this is v" + MOD_VERSION + ": up to date");
        return {UpdateStatus::UpToDate, 0};
    }
    UpdLog(std::string("release ") + tag + " is newer than v" + MOD_VERSION);

    std::map<std::string, std::string> assets = ParseAssets(body);
    if (assets.empty()) { UpdLog("release has no assets; nothing to install"); return {UpdateStatus::Failed, 1}; }
    auto lowerFind = [&](const std::string& want) -> std::string {
        for (auto& a : assets)
            if (Lower(a.first) == Lower(want)) return a.first;
        return "";
    };
    std::string sumsName = lowerFind("checksums.txt");
    std::string zipName, launcherName;
    for (auto& a : assets) {
        std::string l = Lower(a.first);
        if (l.rfind("slender-mod-", 0) == 0 && l.size() > 4 && l.substr(l.size() - 4) == ".zip") zipName = a.first;
        if (l.rfind("slender-launcher", 0) == 0 && l.size() > 4 && l.substr(l.size() - 4) == ".exe") launcherName = a.first;
    }
    if (sumsName.empty()) { UpdLog("release has no checksums.txt: REFUSED, nothing installed"); return {UpdateStatus::Failed, 1}; }
    if (zipName.empty() && launcherName.empty()) { UpdLog("release has no mod zip or launcher asset; nothing to install"); return {UpdateStatus::Failed, 1}; }

    auto download = [&](const std::string& name, std::string& out, DWORD timeoutMs) -> bool {
        out.clear();
        DWORD st = 0;
        std::wstring e;
        if (!HttpGet(Widen(assets[name]), timeoutMs, out, st, e) || st != 200) {
            UpdLog("download of " + name + " failed (" + WideToUtf8(e) + ", HTTP " + std::to_string(st) + ")");
            return false;
        }
        return true;
    };

    std::string sumsText;
    if (!download(sumsName, sumsText, 10000)) return {UpdateStatus::Failed, 1};
    auto sums = ParseChecksums(sumsText);

    std::wstring cacheDir = o.stateDir + L"\\cache";
    std::wstring updDir = cacheDir + L"\\update";
    MakeDirs(updDir);

    // Verifies one asset's bytes against checksums.txt. Missing entry = refusal.
    auto verify = [&](const std::string& name, const std::string& data) -> bool {
        auto it = sums.find(Lower(name));
        if (it == sums.end()) {
            UpdLog(name + ": no entry in checksums.txt: REFUSED, nothing installed");
            return false;
        }
        std::string got = Sha256Hex(data.data(), data.size());
        if (got != it->second) {
            UpdLog(name + ": sha256 " + got + " DOES NOT MATCH checksums.txt (" + it->second + "): REFUSED, nothing installed");
            return false;
        }
        UpdLog(name + ": sha256 " + got + " matches checksums.txt");
        return true;
    };

    // 1. Mod zip -> cache\mod\<ver>
    bool modOk = false;
    if (!zipName.empty()) {
        std::string zipData;
        if (!download(zipName, zipData, 60000)) return {UpdateStatus::Failed, 1};
        if (!verify(zipName, zipData)) return {UpdateStatus::Failed, 1};
        std::wstring zipPath = updDir + L"\\" + Widen(zipName);
        if (!WriteFileAll(zipPath, zipData.data(), zipData.size())) { UpdLog("cannot write " + WideToUtf8(zipPath)); return {UpdateStatus::Failed, 1}; }
        std::wstring modDir = cacheDir + L"\\mod\\" + Widen(CoreString(rel)) + L"\\";
        RemoveTree(modDir);
        bool unpacked = Unzip(zipPath, modDir);
        DeleteFileW(zipPath.c_str());
        bool hasDll = FileExistsW(modDir + L"slender_mod.dll") || FileExistsW(modDir + L"launcher\\slender_mod.dll");
        if (!unpacked || !hasDll) {
            UpdLog("mod zip has no slender_mod.dll (or unpacking failed); nothing installed");
            RemoveTree(modDir);
            return {UpdateStatus::Failed, 1};
        }
        UpdLog("mod v" + CoreString(rel) + " installed in " + WideToUtf8(modDir));
        modOk = true;
    }

    // 2. Launcher exe asset -> in-place replacement + restart
    if (!launcherName.empty()) {
        std::string exeData;
        if (!download(launcherName, exeData, 60000)) return modOk ? UpdateResult{UpdateStatus::Updated, 0} : UpdateResult{UpdateStatus::Failed, 1};
        if (!verify(launcherName, exeData)) return modOk ? UpdateResult{UpdateStatus::Updated, 0} : UpdateResult{UpdateStatus::Failed, 1};
        if (!HasPeHeader(exeData)) {
            UpdLog("launcher asset is not a PE executable: REFUSED");
            return modOk ? UpdateResult{UpdateStatus::Updated, 0} : UpdateResult{UpdateStatus::Failed, 1};
        }
        std::wstring self = o.selfPath;
        std::wstring fresh = self + L".new";
        std::wstring old = self + L".old";
        if (!WriteFileAll(fresh, exeData.data(), exeData.size())) { UpdLog("cannot write " + WideToUtf8(fresh)); return modOk ? UpdateResult{UpdateStatus::Updated, 0} : UpdateResult{UpdateStatus::Failed, 1}; }
        CleanupOldFiles(self);
        if (!MoveFileExW(self.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            UpdLog("cannot rename running launcher to .old (" + std::to_string(GetLastError()) + "); launcher stays on current version");
            DeleteFileW(fresh.c_str());
            return modOk ? UpdateResult{UpdateStatus::Updated, 0} : UpdateResult{UpdateStatus::Failed, 1};
        }
        if (!MoveFileExW(fresh.c_str(), self.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            UpdLog("cannot move new launcher into place (" + std::to_string(GetLastError()) + "); restoring old");
            MoveFileExW(old.c_str(), self.c_str(), MOVEFILE_REPLACE_EXISTING);
            DeleteFileW(fresh.c_str());
            return modOk ? UpdateResult{UpdateStatus::Updated, 0} : UpdateResult{UpdateStatus::Failed, 1};
        }
        UpdLog("launcher exe replaced in place; restarting new launcher v" + CoreString(rel));
        std::wstring cmd = QuoteArg(self);
        for (auto& a : o.args) cmd += L" " + QuoteArg(a);
        cmd += L" --after-update";
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> cl(cmd.begin(), cmd.end());
        cl.push_back(0);
        std::wstring cwd = o.exeDir.empty() ? ParentDir(self) : o.exeDir;
        if (!CreateProcessW(self.c_str(), cl.data(), nullptr, nullptr, FALSE, 0, nullptr, cwd.c_str(), &si, &pi)) {
            UpdLog("could not start new launcher (" + std::to_string(GetLastError()) + "); it runs from the next start");
            return {UpdateStatus::Updated, 0};
        }
        CloseHandle(pi.hThread);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        return {UpdateStatus::Restarted, (int)code};
    }
    if (modOk) return {UpdateStatus::Updated, 0};
    return {UpdateStatus::UpToDate, 0};
}

void UpdateLogInit(const std::wstring& path) { g_updateLogPath = path; }
