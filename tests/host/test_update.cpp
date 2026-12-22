#include <string>

#include "check.h"
#include "util/update_check.h"

using namespace dcu::update;

static int cmp(const char* a, const char* b) {
    int r = 99;
    CHECK(compareVersions(a, b, r));
    return r;
}

static const char* kList =
    "[{\"tag_name\":\"v1.2.0\",\"name\":\"Draft\",\"html_url\":\"https://github.com/antu2010/DiiscordU/releases/tag/v1.2.0\",\"draft\":true,\"prerelease\":false},"
    " {\"tag_name\":\"v1.1.0-beta.2\",\"name\":\"Beta 2\",\"html_url\":\"https://github.com/antu2010/DiiscordU/releases/tag/v1.1.0-beta.2\",\"draft\":false,\"prerelease\":true},"
    " {\"tag_name\":\"v1.0.1\",\"name\":\"Fixes\",\"html_url\":\"https://github.com/antu2010/DiiscordU/releases/tag/v1.0.1\",\"draft\":false,\"prerelease\":false},"
    " {\"tag_name\":\"v1.0.0\",\"name\":\"First\",\"html_url\":\"https://github.com/antu2010/DiiscordU/releases/tag/v1.0.0\",\"draft\":false,\"prerelease\":false},"
    " {\"tag_name\":\"v1.0.0-beta\",\"html_url\":\"https://github.com/antu2010/DiiscordU/releases/tag/v1.0.0-beta\",\"prerelease\":true}]";

int main() {
    // ---- comparison
    CHECK_EQ(cmp("1.0.0", "1.0.0"), 0);
    CHECK_EQ(cmp("v1.0.0", "1.0.0"), 0);
    CHECK_EQ(cmp("1.0", "1.0.0"), 0);
    CHECK_EQ(cmp("1.0.1", "1.0.0"), 1);
    CHECK_EQ(cmp("1.0.9", "1.0.10"), -1);          // numbers, not text
    CHECK_EQ(cmp("2.0.0", "1.99.99"), 1);
    CHECK_EQ(cmp("1.0.0-beta", "1.0.0"), -1);      // a release is newer than its beta
    CHECK_EQ(cmp("1.0.0", "1.0.0-beta"), 1);
    CHECK_EQ(cmp("1.0.0-beta", "1.0.0-beta"), 0);
    CHECK_EQ(cmp("1.0.0-beta.2", "1.0.0-beta.1"), 1);
    CHECK_EQ(cmp("1.0.0-beta.10", "1.0.0-beta.9"), 1);
    CHECK_EQ(cmp("1.0.0-beta", "1.0.0-beta.1"), -1);
    CHECK_EQ(cmp("1.0.0-rc1", "1.0.0-beta"), 1);   // rc after beta (alphabetical, as semver)
    CHECK_EQ(cmp("1.0.0-rc10", "1.0.0-rc9"), 1);
    CHECK_EQ(cmp("1.0.0-alpha", "1.0.0-beta"), -1);
    CHECK_EQ(cmp("1.0.1-beta", "1.0.0"), 1);
    CHECK_EQ(cmp("1.0.0+build5", "1.0.0"), 0);     // build metadata is ignored
    CHECK_EQ(cmp("release-2.1", "2.0.9"), 1);
    int r = 0;
    CHECK(!compareVersions("", "1.0.0", r));
    CHECK(!compareVersions("latest", "1.0.0", r));
    CHECK(!compareVersions("1.0.0", "nightly", r));
    CHECK(compareVersions("99999999999999999999.0", "1.0", r) && r == 1);   // no overflow trouble

    // ---- picking from GitHub's list
    Release rel;
    std::string err;
    // stable user: the draft and the beta are ignored, 1.0.1 is the newest real release
    CHECK(newestUpdate(kList, "1.0.0", rel, err));
    CHECK_STR(rel.tag.c_str(), "v1.0.1");
    CHECK_STR(rel.name.c_str(), "Fixes");
    CHECK(rel.url == "https://github.com/antu2010/DiiscordU/releases/tag/v1.0.1");
    CHECK(!rel.prerelease);
    // already on it, or ahead of it
    CHECK(!newestUpdate(kList, "1.0.1", rel, err) && err.empty());
    CHECK(!newestUpdate(kList, "1.0.2", rel, err) && err.empty());
    // a beta user: the first stable release after the beta is news, and so is the next beta
    CHECK(newestUpdate(kList, "1.0.0-beta", rel, err));
    CHECK_STR(rel.tag.c_str(), "v1.1.0-beta.2");   // the highest of all, a prerelease is fine for a beta user
    CHECK(rel.prerelease);
    CHECK(newestUpdate(kList, "1.1.0-beta.1", rel, err));
    CHECK_STR(rel.tag.c_str(), "v1.1.0-beta.2");
    CHECK(!newestUpdate(kList, "1.1.0-beta.2", rel, err) && err.empty());
    // only the one beta published, and we are it
    CHECK(!newestUpdate("[{\"tag_name\":\"1.0.0-beta\",\"prerelease\":true,\"html_url\":\"https://github.com/antu2010/DiiscordU/releases/tag/1.0.0-beta\"}]",
                        "1.0.0-beta", rel, err) && err.empty());
    // no releases yet
    CHECK(!newestUpdate("[]", "1.0.0-beta", rel, err) && err.empty());

    // ---- hostile or broken answers
    CHECK(!newestUpdate("", "1.0.0", rel, err) && !err.empty());
    CHECK(!newestUpdate("<html>", "1.0.0", rel, err) && !err.empty());
    CHECK(!newestUpdate("{\"message\":\"API rate limit exceeded\"}", "1.0.0", rel, err));
    CHECK(err.find("rate limit") != std::string::npos);
    CHECK(!newestUpdate("{}", "1.0.0", rel, err) && !err.empty());
    CHECK(!newestUpdate("[1,\"x\",null,{\"tag_name\":5},{\"tag_name\":\"nightly\"}]", "1.0.0", rel, err) && err.empty());
    CHECK(!newestUpdate(kList, "garbage", rel, err) && !err.empty());
    // a release page outside github.com is replaced by the releases page
    CHECK(newestUpdate("[{\"tag_name\":\"2.0.0\",\"html_url\":\"https://evil.example/x\"}]", "1.0.0", rel, err));
    CHECK(rel.url == kReleasesPage);
    CHECK(safeReleaseUrl("https://github.com/a/b/releases/tag/v1") == "https://github.com/a/b/releases/tag/v1");
    CHECK(safeReleaseUrl("http://github.com/a") == kReleasesPage);
    CHECK(safeReleaseUrl("https://github.com.evil.example/a") == kReleasesPage);
    CHECK(safeReleaseUrl("https://github.com/a b") == kReleasesPage);
    CHECK(safeReleaseUrl("") == kReleasesPage);

    return check::finish("test_update");
}
