// Update check against the project's GitHub Releases.
//
// One HTTPS GET of https://api.github.com/repos/<GSR_UPDATE_REPO>/releases/latest
// (public, no account, no personal data; GitHub only requires a User-Agent).
// The release workflow (.github/workflows/release.yml) publishes tags "v<version>"
// with the installer attached; the installer updates in place.
// When a newer release is found, a second GET of .../compare/v<this>...v<new>
// fetches what changed in between (commit lines, changed files, short diffs) for
// the update prompt and Settings > General > Updates.
#pragma once

#include <string>
#include <vector>
#include <cstdint>

namespace gsr {

// One file in the changelog, with the start of its diff.
struct ChangedFile {
    std::string name;            // "src/updater.cpp"
    std::string status;          // added / modified / removed / renamed
    int additions = 0;
    int deletions = 0;
    std::string patch;           // unified diff, cut to kPatchLines lines (empty for binary files)
    bool patch_cut = false;      // the diff goes on past what's kept
};

struct UpdateInfo {
    bool available = false;      // newer than this build
    std::string version;         // "0.4.0"
    std::string page_url;        // release page on GitHub
    std::string installer_url;   // the setup .exe asset
    uint64_t installer_size = 0;
    std::string notes;           // release notes (start of); used when the changelog is missing
    // Changelog from this version to |version| (empty if GitHub couldn't compare them,
    // e.g. this build's version has no tag).
    std::vector<std::string> changes;  // commit subjects, newest first, merges left out
    int more_changes = 0;              // commits beyond what's kept
    std::vector<ChangedFile> files;
    int more_files = 0;                // files beyond what's kept
    std::string compare_url;           // the full diff on GitHub
    std::string error;           // set when the check itself failed
};

// Blocking (a few hundred ms); call from a worker thread.
UpdateInfo check_for_update();
// The same against any "owner/repo" and version (gsr-win.exe --update-test).
UpdateInfo check_for_update_from(const std::string &repo, const std::string &current);

// Downloads the installer to %TEMP%. Blocking. Returns the file path, or empty.
std::wstring download_installer(const UpdateInfo &info, std::string *error);

// True when GSR_UPDATE_REPO is set (until then the check is skipped).
bool update_check_configured();

// -1 / 0 / 1 for "0.3.0" vs "0.10.1" (number by number).
int compare_versions(const std::string &a, const std::string &b);

} // namespace gsr
