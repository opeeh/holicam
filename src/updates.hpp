#pragma once

#include <functional>
#include <string>

namespace holiccam {

// Update check against GitHub Releases: the plugin's only network request.
// At most once a day at OBS start (if on), or when the user clicks Check now.
// No network = silence. State lives in the plugin's config folder, shared by
// every Holicam filter.
struct UpdateState {
    bool daily = true;          // check once a day at start
    bool checking = false;
    bool checked = false;       // a check finished at least once
    bool failed = false;        // the last check got no answer
    long long checkedAt = 0;    // unix time of the last finished check
    std::string latest;         // newest version, "" if none newer is known
    std::string downloadUrl;    // setup .exe of that version
    std::string pageUrl;        // release page ("What's new")
    std::string dismissed;      // version the user chose not to see again
};

constexpr const char *kRepoUrl = "https://github.com/opeeh/holicam";

void updatesStart(std::function<void()> onChange); // at module load
void updatesStop();                                // at module unload
void updatesCheckNow();
void updatesSetDaily(bool on);
void updatesDismiss(const std::string &version);
UpdateState updatesState();

// Semantic version order: 0.2.0-beta.2 < 0.2.0-beta.10 < 0.2.0 < 0.2.1. "v" prefix allowed.
bool versionNewer(const std::string &candidate, const std::string &current);

} // namespace holiccam
