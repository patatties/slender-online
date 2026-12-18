// Slender Online virtual filesystem (v0.3.0, own code).
// Serves the vanilla game files straight from the repack exe (raw stored vanilla stream inside
// "Slender.exe"), so only the small loader subset is extracted to %TEMP%\Slender-online.
// Container: [stub PE][mod blob][vanilla raw stream][vanilla index][Trailer]
#pragma once
#include <windows.h>
#include <string>

namespace slvfs {

bool VfsInit(const std::wstring& installRoot, const std::wstring& repackExe);
bool VfsActive();

// File hooks (called from state_hooks.cpp for the main-module IAT).
bool VfsTryOpen(const wchar_t* path, DWORD access, DWORD disposition, DWORD flags, HANDLE* out);
bool VfsPrepareWrite(const wchar_t* path);      // materialize + create parents for a write-open
bool VfsEnsureParents(const wchar_t* path);     // create physical parent dirs in the temp root
bool VfsGetAttributes(const wchar_t* path, DWORD* attrs, uint64_t* size);
bool VfsIsHandle(HANDLE h);
bool VfsRead(HANDLE h, void* buf, DWORD n, DWORD* got);
bool VfsSeek(HANDLE h, int64_t dist, DWORD method, int64_t* newPos);
bool VfsSize(HANDLE h, uint64_t* size);
bool VfsInfo(HANDLE h, BY_HANDLE_FILE_INFORMATION* info);
bool VfsClose(HANDLE h);
bool VfsCreateMapping(HANDLE hFile, HANDLE* outMap);
bool VfsMapView(HANDLE hMap, uint64_t off, uint64_t bytes, void** outPtr);
bool VfsUnmapView(void* ptr);
bool VfsFindFirst(const wchar_t* pattern, WIN32_FIND_DATAW* out, HANDLE* outHandle);
bool VfsFindNext(HANDLE h, WIN32_FIND_DATAW* out);
bool VfsFindClose(HANDLE h);
bool VfsIsFindHandle(HANDLE h);
bool VfsIsMapHandle(HANDLE h);

} // namespace slvfs
