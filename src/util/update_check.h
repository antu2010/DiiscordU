// "Is there a newer release?": the version comparison and the reading of GitHub's releases answer. Pure, host-tested
// (tests/host/test_update.cpp). The request itself is made by app::App (a background thread); nothing is ever downloaded or installed:
// the user is only told, and updates by hand.
#pragma once
#include <string>

namespace dcu {
namespace update {

constexpr const char* kRepo = "antu2010/DiiscordU";
constexpr const char* kReleasesApi = "https://api.github.com/repos/antu2010/DiiscordU/releases?per_page=15";
constexpr const char* kReleasesPage = "https://github.com/antu2010/DiiscordU/releases";

// -1 / 0 / +1: a older than / the same as / newer than b. Understands a leading "v", 1 to 4 numeric parts ("1.2", "1.2.3") and a
// semver suffix ("-beta", "-beta.2", "-rc1"; "+build" is ignored). A release is newer than its own prerelease: 1.0.0 > 1.0.0-beta.
// false when `s` has no version in it at all.
bool compareVersions(const std::string& a, const std::string& b, int& result);

struct Release {
    std::string tag;        // as published: "v1.0.1"
    std::string name;       // the release title ("" = none)
    std::string url;        // its page on github.com
    bool prerelease = false;
};

// Reads the list GitHub returns for /releases and picks the newest release that is newer than `current`. Drafts are skipped;
// prereleases only when `current` is itself a prerelease (a beta tester hears about the next beta, a stable user does not).
// true: `out` is the update. false: nothing newer (`error` stays empty) or an unreadable answer (`error` says so).
bool newestUpdate(const std::string& json, const std::string& current, Release& out, std::string& error);

// The page to open: the release's own, but only ever an https://github.com/ address (a hostile answer cannot send the user elsewhere).
std::string safeReleaseUrl(const std::string& url);

} // namespace update
} // namespace dcu
