// Slender Online virtual filesystem (v0.3.0, own code; pattern from rainbow-six-vegas-2).
// Reads the raw vanilla stream straight out of the single repack exe:
//   [stub PE][mod blob][vanilla raw stream][vanilla index][Trailer]
// Only the loader subset (game exe, Mono\, Managed\, mainData, Resources, config) is physically
// extracted to %TEMP%\Slender-online; sharedassets0.assets (100 MB) is opened/read/mapped here.
#include "vfs.h"
#include "../common/log.h"
#include <bcrypt.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace slvfs {

namespace {

constexpr uint32_t kVfsFormat = 2;

#pragma pack(push, 1)
struct Trailer {
    char magic[8];              // "SLNDRPK\0"
    uint32_t format;
    uint32_t trailerSize;
    uint64_t overlaySize;       // modSize + vanStreamSize + vanIdxSize + sizeof(Trailer)
    uint64_t modOff, modSize;
    uint8_t modSha[32];
    uint64_t vanStreamOff, vanStreamSize;
    uint8_t vanStreamSha[32];
    uint64_t vanIdxOff, vanIdxSize;
    uint8_t vanIdxSha[32];
    uint8_t buildId[16];
    uint32_t vanFileCount;
    uint32_t reserved;
    uint64_t vanRawBytes;
    char repackVersion[24];
    char modVersion[48];
    uint8_t sha[32];            // SHA-256 of all bytes above
};
#pragma pack(pop)

struct Entry {
    std::wstring path;   // original case, relative
    std::wstring lower;  // lowercase key
    uint64_t size = 0, off = 0;
};

struct VFile {
    const Entry* e = nullptr;
    uint64_t pos = 0;
    std::vector<uint8_t> cache; // read-ahead block (lazy)
    uint64_t cacheOff = 0;
    DWORD cacheLen = 0;
};
struct VMap { const Entry* e = nullptr; uint64_t size = 0; };
struct VView { void* ptr = nullptr; size_t size = 0; };
struct VFind { std::vector<WIN32_FIND_DATAW> items; size_t idx = 0; };

// Real kernel32 entry points, resolved once, used internally so we never recurse into our hooks.
HANDLE(WINAPI* pCreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) = nullptr;
BOOL(WINAPI* pReadFile)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED) = nullptr;
BOOL(WINAPI* pWriteFile)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED) = nullptr;
BOOL(WINAPI* pSetFilePointerEx)(HANDLE, LARGE_INTEGER, PLARGE_INTEGER, DWORD) = nullptr;
BOOL(WINAPI* pCloseHandle)(HANDLE) = nullptr;
DWORD(WINAPI* pGetFileAttributesW)(LPCWSTR) = nullptr;
BOOL(WINAPI* pCreateDirectoryW)(LPCWSTR, LPSECURITY_ATTRIBUTES) = nullptr;
HANDLE(WINAPI* pFindFirstFileW)(LPCWSTR, LPWIN32_FIND_DATAW) = nullptr;

bool g_active = false;
std::wstring g_selfPath;
std::wstring g_root;
size_t g_rootLen = 0;
HANDLE g_data = INVALID_HANDLE_VALUE;
uint64_t g_dataBase = 0; // absolute offset in the exe of vanilla stream byte 0
uint64_t g_dataPos = ~0ull;
std::vector<Entry> g_entries;
std::unordered_map<std::wstring, size_t> g_fileMap;
std::unordered_set<std::wstring> g_dirs;
std::unordered_map<std::wstring, std::vector<std::wstring>> g_children;
std::recursive_mutex g_mx;
std::unordered_map<HANDLE, VFile> g_files;
std::unordered_map<HANDLE, VMap> g_maps;
std::unordered_map<void*, VView> g_views;
std::unordered_map<HANDLE, VFind> g_finds;
std::unordered_set<std::wstring> g_logged;
long g_opens = 0, g_misses = 0;
bool g_verboseLog = false;

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = towlower(c);
    return s;
}
bool StartsWithI(const std::wstring& s, const std::wstring& p) {
    return s.size() >= p.size() && _wcsnicmp(s.c_str(), p.c_str(), p.size()) == 0;
}
std::wstring FullPath(const wchar_t* p) {
    if (!p || !*p) return L"";
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(p, MAX_PATH * 2, buf, nullptr);
    if (!n || n >= MAX_PATH * 2) return p;
    std::wstring s(buf, n);
    if (s.rfind(L"\\\\?\\", 0) == 0) s = s.substr(4);
    return s;
}
std::wstring StripTrail(std::wstring s) {
    while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
}
std::wstring ParentOf(const std::wstring& p) {
    size_t i = p.find_last_of(L'\\');
    return i == std::wstring::npos ? L"" : p.substr(0, i);
}

void LoadRealFns() {
    if (pCreateFileW) return;
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    pCreateFileW = reinterpret_cast<decltype(pCreateFileW)>(GetProcAddress(k, "CreateFileW"));
    pReadFile = reinterpret_cast<decltype(pReadFile)>(GetProcAddress(k, "ReadFile"));
    pWriteFile = reinterpret_cast<decltype(pWriteFile)>(GetProcAddress(k, "WriteFile"));
    pSetFilePointerEx = reinterpret_cast<decltype(pSetFilePointerEx)>(GetProcAddress(k, "SetFilePointerEx"));
    pCloseHandle = reinterpret_cast<decltype(pCloseHandle)>(GetProcAddress(k, "CloseHandle"));
    pGetFileAttributesW = reinterpret_cast<decltype(pGetFileAttributesW)>(GetProcAddress(k, "GetFileAttributesW"));
    pCreateDirectoryW = reinterpret_cast<decltype(pCreateDirectoryW)>(GetProcAddress(k, "CreateDirectoryW"));
    pFindFirstFileW = reinterpret_cast<decltype(pFindFirstFileW)>(GetProcAddress(k, "FindFirstFileW"));
}

bool Sha256Init(BCRYPT_ALG_HANDLE* alg, BCRYPT_HASH_HANDLE* h) {
    if (BCryptOpenAlgorithmProvider(alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
    if (BCryptCreateHash(*alg, h, nullptr, 0, nullptr, 0, 0) != 0) { BCryptCloseAlgorithmProvider(*alg, 0); return false; }
    return true;
}
void Sha256Hex(const uint8_t d[32], char out[65]) {
    static const char* hx = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) { out[i * 2] = hx[d[i] >> 4]; out[i * 2 + 1] = hx[d[i] & 15]; }
    out[64] = 0;
}

HANDLE MakeFakeHandle() {
    // A real disk handle (to our own exe) so CRT/loader validation sees a file; every operation on
    // it is served from the archive by our hooks.
    return pCreateFileW(g_selfPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, 0, nullptr);
}
bool RealReadAt(HANDLE h, uint64_t off, void* buf, size_t n) {
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)off;
    if (!pSetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    auto* p = static_cast<uint8_t*>(buf);
    size_t done = 0;
    while (done < n) {
        DWORD got = 0;
        if (!pReadFile(h, p + done, (DWORD)(n - done), &got, nullptr) || !got) return false;
        done += got;
    }
    return true;
}
bool ReadEntryAt(const Entry* e, uint64_t off, void* buf, size_t n) {
    if (off + n > e->size) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (g_data == INVALID_HANDLE_VALUE) return false;
    uint64_t abs = g_dataBase + e->off + off;
    if (g_dataPos != abs) {
        LARGE_INTEGER li{};
        li.QuadPart = (LONGLONG)abs;
        if (!pSetFilePointerEx(g_data, li, nullptr, FILE_BEGIN)) { g_dataPos = ~0ull; return false; }
        g_dataPos = abs;
    }
    auto* p = static_cast<uint8_t*>(buf);
    size_t done = 0;
    while (done < n) {
        DWORD got = 0;
        if (!pReadFile(g_data, p + done, (DWORD)(n - done), &got, nullptr) || !got) { g_dataPos = ~0ull; return false; }
        done += got;
        g_dataPos += got;
    }
    return true;
}
const Entry* FindEntry(const std::wstring& lowerRel) {
    auto it = g_fileMap.find(lowerRel);
    return it == g_fileMap.end() ? nullptr : &g_entries[it->second];
}
bool UnderRoot(const wchar_t* path, std::wstring& relLower, bool* dirExists, bool* fileExists) {
    std::wstring full = FullPath(path);
    if (full.size() <= g_rootLen) {
        if (dirExists && _wcsicmp(StripTrail(full).c_str(), g_root.c_str()) == 0) *dirExists = true;
        if (fileExists) *fileExists = false;
        return full.size() == g_rootLen && StartsWithI(Lower(full), g_root);
    }
    std::wstring low = Lower(full);
    if (!StartsWithI(low, g_root) || low[g_rootLen] != L'\\') return false;
    relLower = low.substr(g_rootLen + 1);
    bool isFile = FindEntry(relLower) != nullptr;
    bool isDir = g_dirs.count(relLower) != 0;
    if (fileExists) *fileExists = isFile;
    if (dirExists) *dirExists = isDir;
    return true;
}
bool PhysExists(const std::wstring& full) {
    DWORD a = pGetFileAttributesW(full.c_str());
    return a != INVALID_FILE_ATTRIBUTES;
}
bool EnsureDirChain(const std::wstring& dir) {
    if (dir.empty()) return true;
    DWORD a = pGetFileAttributesW(dir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring parent = ParentOf(dir);
    if (!parent.empty()) EnsureDirChain(parent);
    pCreateDirectoryW(dir.c_str(), nullptr);
    return true;
}
bool Materialize(const Entry* e, const std::wstring& full) {
    EnsureDirChain(ParentOf(full));
    HANDLE o = pCreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (o == INVALID_HANDLE_VALUE) return false;
    std::vector<uint8_t> buf(4u << 20);
    uint64_t off = 0;
    bool ok = true;
    while (off < e->size) {
        DWORD k = (DWORD)std::min<uint64_t>(e->size - off, buf.size());
        if (!ReadEntryAt(e, off, buf.data(), k)) { ok = false; break; }
        size_t done = 0;
        while (done < k) {
            DWORD w = 0;
            if (!pWriteFile(o, buf.data() + done, k - (DWORD)done, &w, nullptr) || !w) { ok = false; break; }
            done += w;
        }
        if (!ok) break;
        off += k;
    }
    pCloseHandle(o);
    return ok;
}
void NoteOpen(const std::wstring& rel, uint64_t size) {
    if (g_verboseLog) { LogW(L"vfs open %s (%llu bytes)", rel.c_str(), size); return; }
    if (g_logged.size() < 400 && g_logged.insert(rel).second) LogW(L"vfs open %s (%llu bytes)", rel.c_str(), size);
}
bool WildMatch(const wchar_t* pat, const wchar_t* name, bool* matched) {
    if (!*pat) { *matched = (*name == 0); return true; }
    if (*pat == L'*') {
        for (const wchar_t* n = name;; ++n) {
            bool sub = false;
            WildMatch(pat + 1, n, &sub);
            if (sub) { *matched = true; return true; }
            if (!*n) break;
        }
        *matched = false;
        return true;
    }
    if (!*name) { *matched = false; return true; }
    if (*pat == L'?' || towlower(*pat) == towlower(*name)) return WildMatch(pat + 1, name + 1, matched);
    *matched = false;
    return true;
}
bool IsDirVirtual(const std::wstring& lowerRel) { return lowerRel.empty() || g_dirs.count(lowerRel) != 0; }

} // namespace

bool VfsActive() { return g_active; }

bool VfsInit(const std::wstring& installRoot, const std::wstring& repackExe) {
    if (repackExe.empty()) return false;
    LoadRealFns();
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    DWORD t0 = GetTickCount();
    wchar_t envbuf[8] = {0};
    g_verboseLog = GetEnvironmentVariableW(L"SLENDERMOD_VFSLOG", envbuf, 8) > 0 && envbuf[0] == L'1';
    g_selfPath = FullPath(repackExe.c_str());
    g_root = Lower(StripTrail(FullPath(installRoot.c_str())));
    g_rootLen = g_root.size();
    HANDLE f = pCreateFileW(g_selfPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (f == INVALID_HANDLE_VALUE) { LogW(L"vfs: cannot open repack exe %s", g_selfPath.c_str()); return false; }
    LARGE_INTEGER sz{};
    GetFileSizeEx(f, &sz);
    Trailer t{};
    bool ok = sz.QuadPart >= (LONGLONG)sizeof(Trailer) &&
              RealReadAt(f, (uint64_t)sz.QuadPart - sizeof(Trailer), &t, sizeof t) &&
              memcmp(t.magic, "SLNDRPK", 8) == 0 && t.format == kVfsFormat && t.trailerSize == sizeof(Trailer);
    if (ok) {
        // trailer self-seal
        BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_HASH_HANDLE h = nullptr;
        uint8_t d[32] = {};
        ok = Sha256Init(&alg, &h);
        if (ok) {
            BCryptHashData(h, reinterpret_cast<PUCHAR>(&t), (ULONG)offsetof(Trailer, sha), 0);
            BCryptFinishHash(h, d, 32, 0);
            BCryptDestroyHash(h); BCryptCloseAlgorithmProvider(alg, 0);
            ok = memcmp(d, t.sha, 32) == 0;
        }
    }
    if (!ok) { pCloseHandle(f); LogW(L"vfs: no compatible repack trailer in exe"); return false; }
    uint64_t stubSize = (uint64_t)sz.QuadPart - t.overlaySize;
    if (t.vanIdxSize < 16 || t.vanIdxOff + t.vanIdxSize > t.overlaySize || t.vanStreamOff + t.vanStreamSize > t.overlaySize) {
        pCloseHandle(f); LogW(L"vfs: bad overlay offsets"); return false;
    }
    // verify the three parts of the container (mod blob, vanilla stream, index)
    {
        std::vector<uint8_t> buf(1u << 20);
        auto hashRange = [&](uint64_t off, uint64_t len, const uint8_t want[32], const wchar_t* what) -> bool {
            BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_HASH_HANDLE h = nullptr;
            uint8_t d[32] = {};
            if (!Sha256Init(&alg, &h)) return false;
            LARGE_INTEGER li{}; li.QuadPart = (LONGLONG)off;
            bool okr = pSetFilePointerEx(f, li, nullptr, FILE_BEGIN);
            uint64_t left = len;
            while (okr && left) {
                DWORD k = (DWORD)std::min<uint64_t>(left, buf.size()), got = 0;
                if (!pReadFile(f, buf.data(), k, &got, nullptr) || !got) { okr = false; break; }
                BCryptHashData(h, buf.data(), got, 0);
                left -= got;
            }
            BCryptFinishHash(h, d, 32, 0);
            BCryptDestroyHash(h); BCryptCloseAlgorithmProvider(alg, 0);
            if (!okr) return false;
            if (memcmp(d, want, 32) != 0) {
                char a[65], b[65];
                Sha256Hex(d, a); Sha256Hex(want, b);
                LogW(L"vfs: %s SHA-256 mismatch: got %S want %S", what, a, b);
                return false;
            }
            return true;
        };
        if (!hashRange(stubSize + t.modOff, t.modSize, t.modSha, L"mod part") ||
            !hashRange(stubSize + t.vanStreamOff, t.vanStreamSize, t.vanStreamSha, L"vanilla stream") ||
            !hashRange(stubSize + t.vanIdxOff, t.vanIdxSize, t.vanIdxSha, L"vanilla index")) {
            pCloseHandle(f);
            LogW(L"vfs: integrity check failed, refusing to serve");
            return false;
        }
    }
    std::vector<uint8_t> idx((size_t)t.vanIdxSize);
    ok = RealReadAt(f, stubSize + t.vanIdxOff, idx.data(), idx.size()) && memcmp(idx.data(), "SLNDIDX", 8) == 0;
    if (!ok) { pCloseHandle(f); LogW(L"vfs: bad index"); return false; }
    uint32_t fmt = 0, cnt = 0;
    memcpy(&fmt, idx.data() + 8, 4);
    memcpy(&cnt, idx.data() + 12, 4);
    if (fmt != kVfsFormat) { pCloseHandle(f); LogW(L"vfs: index format mismatch"); return false; }
    size_t o = 16;
    g_entries.clear();
    g_entries.reserve(cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        if (o + 2 > idx.size()) { pCloseHandle(f); LogW(L"vfs: index truncated"); return false; }
        uint16_t len = 0;
        memcpy(&len, idx.data() + o, 2); o += 2;
        if (o + (size_t)len * 2 + 8 + 32 + 16 > idx.size()) { pCloseHandle(f); LogW(L"vfs: index truncated 2"); return false; }
        Entry e;
        e.path.assign(reinterpret_cast<const wchar_t*>(idx.data() + o), len); o += (size_t)len * 2;
        memcpy(&e.size, idx.data() + o, 8); o += 8;
        o += 32; // per-file sha (verified on demand by --verify)
        memcpy(&e.off, idx.data() + o, 8); o += 8;
        uint64_t stored = 0;
        memcpy(&stored, idx.data() + o, 8); o += 8;
        if (stored != e.size || e.off + e.size > t.vanStreamSize) { pCloseHandle(f); LogW(L"vfs: bad entry"); return false; }
        e.lower = Lower(e.path);
        g_entries.push_back(std::move(e));
    }
    if (g_entries.empty()) { pCloseHandle(f); LogW(L"vfs: empty index"); return false; }
    g_fileMap.clear();
    g_dirs.clear();
    g_children.clear();
    std::unordered_set<std::wstring> childSeen;
    g_dirs.insert(L"");
    for (size_t i = 0; i < g_entries.size(); ++i) {
        Entry& e = g_entries[i];
        g_fileMap[e.lower] = i;
        std::wstring cur;
        size_t pos = 0;
        while (true) {
            size_t bs = e.path.find(L'\\', pos);
            if (bs == std::wstring::npos) break;
            std::wstring comp = e.path.substr(pos, bs - pos);
            std::wstring parent = Lower(cur);
            if (childSeen.insert(parent + L"|" + Lower(comp)).second) g_children[parent].push_back(comp);
            if (!cur.empty()) cur += L'\\';
            cur += comp;
            g_dirs.insert(Lower(cur));
            pos = bs + 1;
        }
        std::wstring parent = Lower(cur);
        std::wstring name = e.path.substr(pos);
        if (childSeen.insert(parent + L"|" + Lower(name)).second) g_children[parent].push_back(name);
    }
    g_data = f;
    g_dataBase = stubSize + t.vanStreamOff;
    g_dataPos = ~0ull;
    g_active = true;
    char st[65];
    Sha256Hex(t.vanStreamSha, st);
    LogW(L"vfs active: root %s, %zu files in index, vanilla stream %llu bytes in %s (sha256 %S), buildId %02X%02X%02X%02X",
         g_root.c_str(), g_entries.size(), t.vanStreamSize, g_selfPath.c_str(), st,
         t.buildId[0], t.buildId[1], t.buildId[2], t.buildId[3]);
    Log("vfs: integrity OK (trailer, mod part, vanilla stream, index); %lu ms", (unsigned long)(GetTickCount() - t0));
    return true;
}

bool VfsTryOpen(const wchar_t* path, DWORD access, DWORD disposition, DWORD flags, HANDLE* out) {
    if (!g_active) return false;
    std::wstring rel;
    bool isDir = false, isFile = false;
    if (!UnderRoot(path, rel, &isDir, &isFile)) return false;
    if (PhysExists(FullPath(path))) return false; // extracted loader file: real disk wins
    const Entry* e = isFile ? FindEntry(rel) : nullptr;
    bool write = (access & (GENERIC_WRITE | FILE_WRITE_DATA | GENERIC_ALL)) || disposition == CREATE_ALWAYS ||
                 disposition == CREATE_NEW || disposition == TRUNCATE_EXISTING || disposition == OPEN_ALWAYS;
    if (!e) {
        if (!write && g_misses++ < 200 && g_logged.insert(L"M:" + rel).second) LogW(L"vfs MISS %s (dir=%d)", rel.c_str(), isDir);
        return false;
    }
    if (write) return false; // VfsPrepareWrite materialized it; let the real open handle the write
    if (disposition != OPEN_EXISTING && disposition != OPEN_ALWAYS) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    HANDLE h = MakeFakeHandle();
    if (h == INVALID_HANDLE_VALUE) { Log("vfs: cannot open own exe for a virtual handle"); return false; }
    g_files[h] = VFile{e, 0};
    NoteOpen(rel, e->size);
    if (++g_opens % 500 == 0) Log("vfs: %ld virtual opens", g_opens);
    *out = h;
    return true;
}

bool VfsPrepareWrite(const wchar_t* path) {
    if (!g_active) return false;
    std::wstring rel;
    bool isDir = false, isFile = false;
    if (!UnderRoot(path, rel, &isDir, &isFile)) return false;
    std::wstring full = FullPath(path);
    if (PhysExists(full)) return true;
    const Entry* e = isFile ? FindEntry(rel) : nullptr;
    if (e) {
        if (!Materialize(e, full)) { LogW(L"vfs: materialize failed %s", rel.c_str()); return false; }
        LogW(L"vfs: materialized %s for write (%llu bytes)", rel.c_str(), e->size);
        return true;
    }
    EnsureDirChain(ParentOf(full));
    if (g_logged.size() < 400 && g_logged.insert(L"W:" + rel).second) LogW(L"vfs write to new file %s", rel.c_str());
    return true;
}

bool VfsEnsureParents(const wchar_t* path) {
    if (!g_active) return false;
    std::wstring rel;
    bool d = false, f = false;
    if (!UnderRoot(path, rel, &d, &f)) return false;
    EnsureDirChain(ParentOf(FullPath(path)));
    return true;
}

bool VfsGetAttributes(const wchar_t* path, DWORD* attrs, uint64_t* size) {
    if (!g_active) return false;
    std::wstring rel;
    bool isDir = false, isFile = false;
    if (!UnderRoot(path, rel, &isDir, &isFile)) return false;
    if (PhysExists(FullPath(path))) return false;
    if (isFile) {
        const Entry* e = FindEntry(rel);
        if (!e) return false;
        if (attrs) *attrs = FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE;
        if (size) *size = e->size;
        return true;
    }
    if (isDir) {
        if (attrs) *attrs = FILE_ATTRIBUTE_DIRECTORY;
        if (size) *size = 0;
        return true;
    }
    return false;
}

bool VfsIsHandle(HANDLE h) {
    if (!g_active) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    return g_files.count(h) != 0;
}

// Read-ahead cache for small sequential reads (the engine streams assets in small chunks).
static const DWORD kCacheBlock = 64 * 1024;
static const size_t kCacheBudget = 32 * 1024 * 1024;
static size_t g_cacheBytes = 0;

bool VfsRead(HANDLE h, void* buf, DWORD n, DWORD* got) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h);
    if (it == g_files.end()) return false;
    VFile& f = it->second;
    uint64_t avail = f.pos < f.e->size ? f.e->size - f.pos : 0;
    DWORD k = (DWORD)std::min<uint64_t>(n, avail);
    if (g_verboseLog && (g_opens < 60 || n >= 65536)) {
        static long dbg = 0;
        if (dbg++ < 120) Log("vfs read %s pos=%llu n=%lu -> %lu tid=%lu", f.e->path.c_str(), f.pos, (unsigned long)n, (unsigned long)k, (unsigned long)GetCurrentThreadId());
    }
    if (k == 0) { if (got) *got = 0; return true; }
    bool ok;
    if (f.cacheLen && f.pos >= f.cacheOff && f.pos + k <= f.cacheOff + f.cacheLen) {
        memcpy(buf, f.cache.data() + (f.pos - f.cacheOff), k);
        ok = true;
    } else if (k < kCacheBlock / 2) {
        if (f.cache.empty() && g_cacheBytes + kCacheBlock <= kCacheBudget) {
            f.cache.resize(kCacheBlock);
            g_cacheBytes += kCacheBlock;
        }
        if (!f.cache.empty()) {
            DWORD block = (DWORD)std::min<uint64_t>(kCacheBlock, f.e->size - f.pos);
            ok = ReadEntryAt(f.e, f.pos, f.cache.data(), block);
            if (ok) {
                f.cacheOff = f.pos;
                f.cacheLen = block;
                memcpy(buf, f.cache.data(), k);
            } else {
                f.cacheOff = 0;
                f.cacheLen = 0;
            }
        } else {
            ok = ReadEntryAt(f.e, f.pos, buf, k);
        }
    } else {
        ok = ReadEntryAt(f.e, f.pos, buf, k);
    }
    if (ok) f.pos += k;
    if (got) *got = ok ? k : 0;
    if (!ok) SetLastError(ERROR_READ_FAULT);
    return ok;
}
bool VfsSeek(HANDLE h, int64_t dist, DWORD method, int64_t* newPos) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h);
    if (it == g_files.end()) return false;
    VFile& f = it->second;
    int64_t base = method == FILE_BEGIN ? 0 : method == FILE_CURRENT ? (int64_t)f.pos : (int64_t)f.e->size;
    int64_t np = base + dist;
    if (np < 0) { SetLastError(ERROR_NEGATIVE_SEEK); return false; }
    f.pos = (uint64_t)np;
    if (newPos) *newPos = np;
    return true;
}
bool VfsSize(HANDLE h, uint64_t* size) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h);
    if (it == g_files.end()) return false;
    *size = it->second.e->size;
    return true;
}
bool VfsInfo(HANDLE h, BY_HANDLE_FILE_INFORMATION* info) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h);
    if (it == g_files.end()) return false;
    memset(info, 0, sizeof *info);
    info->dwFileAttributes = FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE;
    info->nFileSizeHigh = (DWORD)(it->second.e->size >> 32);
    info->nFileSizeLow = (DWORD)it->second.e->size;
    info->nNumberOfLinks = 1;
    info->nFileIndexHigh = 0x534C;
    info->nFileIndexLow = (DWORD)(uintptr_t)it->second.e;
    return true;
}
bool VfsClose(HANDLE h) {
    if (!g_active) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (g_files.erase(h)) { pCloseHandle(h); return true; }
    if (g_finds.erase(h)) { pCloseHandle(h); return true; }
    if (g_maps.erase(h)) { pCloseHandle(h); return true; }
    return false;
}
bool VfsCreateMapping(HANDLE hFile, HANDLE* outMap) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(hFile);
    if (it == g_files.end()) return false;
    HANDLE m = MakeFakeHandle();
    if (m == INVALID_HANDLE_VALUE) return false;
    g_maps[m] = VMap{it->second.e, it->second.e->size};
    *outMap = m;
    return true;
}
bool VfsMapView(HANDLE hMap, uint64_t off, uint64_t bytes, void** outPtr) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_maps.find(hMap);
    if (it == g_maps.end()) return false;
    VMap& m = it->second;
    if (off > m.size) return false;
    uint64_t avail = m.size - off;
    uint64_t n = (bytes == 0 || bytes > avail) ? avail : bytes;
    if (g_verboseLog) LogW(L"vfs mapview %s off=%llu size=%llu", m.e->path.c_str(), off, n);
    void* p = VirtualAlloc(nullptr, (size_t)n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p) { LogW(L"vfs: VirtualAlloc %llu failed", n); return false; }
    if (n && !ReadEntryAt(m.e, off, p, (size_t)n)) { VirtualFree(p, 0, MEM_RELEASE); return false; }
    g_views[p] = VView{p, (size_t)n};
    *outPtr = p;
    return true;
}
bool VfsUnmapView(void* ptr) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_views.find(ptr);
    if (it == g_views.end()) return false;
    VirtualFree(it->second.ptr, 0, MEM_RELEASE);
    g_views.erase(it);
    return true;
}

bool VfsFindFirst(const wchar_t* pattern, WIN32_FIND_DATAW* out, HANDLE* outHandle) {
    if (!g_active) return false;
    std::wstring full = FullPath(pattern);
    std::wstring low = Lower(full);
    if (!StartsWithI(low, g_root) || low.size() <= g_rootLen + 1) return false;
    if (low[g_rootLen] != L'\\') return false;
    size_t sl = full.find_last_of(L'\\');
    std::wstring dirFull = full.substr(0, sl);
    std::wstring pat = full.substr(sl + 1);
    std::wstring relDirLow;
    bool d = false, f = false;
    if (!UnderRoot(dirFull.c_str(), relDirLow, &d, &f)) return false;
    if (!IsDirVirtual(relDirLow)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    std::vector<WIN32_FIND_DATAW> items;
    auto addEntry = [&](const std::wstring& name, bool isDir, uint64_t size) {
        WIN32_FIND_DATAW f2{};
        f2.dwFileAttributes = isDir ? FILE_ATTRIBUTE_DIRECTORY : (FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE);
        f2.nFileSizeHigh = (DWORD)(size >> 32);
        f2.nFileSizeLow = (DWORD)size;
        wcsncpy_s(f2.cFileName, name.c_str(), _TRUNCATE);
        items.push_back(f2);
    };
    std::unordered_set<std::wstring> seen;
    std::wstring prefix = relDirLow.empty() ? L"" : relDirLow + L"\\";
    for (const auto& d2 : g_dirs) {
        if (d2.size() <= prefix.size() || !StartsWithI(d2, prefix)) continue;
        std::wstring rest = d2.substr(prefix.size());
        if (rest.find(L'\\') != std::wstring::npos) continue;
        bool matched = false;
        WildMatch(pat.c_str(), rest.c_str(), &matched);
        if (matched && seen.insert(rest).second) addEntry(rest, true, 0);
    }
    for (const auto& kv : g_fileMap) {
        const Entry& e = g_entries[kv.second];
        if (e.lower.size() <= prefix.size() || !StartsWithI(e.lower, prefix)) continue;
        std::wstring restLow = e.lower.substr(prefix.size());
        if (restLow.find(L'\\') != std::wstring::npos) continue;
        bool matched = false;
        WildMatch(pat.c_str(), restLow.c_str(), &matched);
        if (matched) {
            std::wstring name = e.path.substr(e.path.find_last_of(L'\\') + 1);
            if (seen.insert(Lower(name)).second) addEntry(name, false, e.size);
        }
    }
    if (items.empty()) { SetLastError(ERROR_FILE_NOT_FOUND); return false; }
    HANDLE h = MakeFakeHandle();
    if (h == INVALID_HANDLE_VALUE) return false;
    VFind vf;
    vf.items = std::move(items);
    vf.idx = 0;
    *out = vf.items[0];
    g_finds[h] = std::move(vf);
    *outHandle = h;
    return true;
}
bool VfsFindNext(HANDLE h, WIN32_FIND_DATAW* out) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_finds.find(h);
    if (it == g_finds.end()) return false;
    if (++it->second.idx >= it->second.items.size()) { SetLastError(ERROR_NO_MORE_FILES); return false; }
    *out = it->second.items[it->second.idx];
    return true;
}
bool VfsIsMapHandle(HANDLE h) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    return g_maps.count(h) != 0;
}
bool VfsIsFindHandle(HANDLE h) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    return g_finds.count(h) != 0;
}
bool VfsFindClose(HANDLE h) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_finds.find(h);
    if (it == g_finds.end()) return false;
    pCloseHandle(h);
    g_finds.erase(it);
    return true;
}

} // namespace slvfs
