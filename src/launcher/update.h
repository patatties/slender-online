// Self-updater of the Slender Online mod (AGENTS.md section 6). Own code.
#pragma once
#include <string>
#include <vector>

enum class UpdateStatus {
    UpToDate,   // checked (or after-update), nothing newer
    Updated,    // newer mod installed in cache\mod\<ver>; current launcher keeps running
    Restarted,  // launcher exe replaced in place; the new launcher ran and its exit code is set
    Disabled,   // updates deferred or --no-update
    Offline,    // GitHub not reachable / no release / HTTP error: start current version
    Failed      // bad checksum, missing checksum, unpack error: nothing installed
};
struct UpdateResult {
    UpdateStatus status = UpdateStatus::UpToDate;
    int exitCode = 0;
};

struct UpdateOptions {
    bool enabled = true;
    bool updateOnly = false;
    bool afterUpdate = false;
    std::wstring stateDir;
    std::wstring exeDir;
    std::wstring selfPath;
    std::wstring apiBase = L"https://api.github.com"; // --update-api / SLENDER_UPDATE_API
    std::vector<std::wstring> args;                   // original argv used to restart this exe
};

void UpdateLogInit(const std::wstring& path);
UpdateResult RunUpdater(const UpdateOptions& o);
void CleanupOldFiles(const std::wstring& selfPath);
