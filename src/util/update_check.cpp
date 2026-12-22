#include "update_check.h"
#include <nlohmann/json.hpp>
#include "json_safe.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <vector>

namespace dcu {
namespace update {
namespace {

struct Ver {
    std::vector<long> nums;
    std::vector<std::string> pre;   // the dot-separated parts after the first '-'
};

bool parse(const std::string& s, Ver& v) {
    size_t i = 0;
    while (i < s.size() && !isdigit((unsigned char)s[i])) i++;   // "v", "release-", "version "
    if (i >= s.size()) return false;
    while (i < s.size() && isdigit((unsigned char)s[i]) && v.nums.size() < 4) {
        long n = 0;
        int digits = 0;
        while (i < s.size() && isdigit((unsigned char)s[i])) { if (digits++ < 9) n = n * 10 + (s[i] - '0'); i++; }
        v.nums.push_back(n);
        if (i + 1 < s.size() && s[i] == '.' && isdigit((unsigned char)s[i + 1])) i++;
        else break;
    }
    if (v.nums.empty()) return false;
    if (i < s.size() && s[i] == '-') {
        i++;
        std::string cur;
        for (; i < s.size() && s[i] != '+' && !isspace((unsigned char)s[i]); i++) {
            if (s[i] == '.') { v.pre.push_back(cur); cur.clear(); }
            else cur += (char)tolower((unsigned char)s[i]);
        }
        v.pre.push_back(cur);
        if (v.pre.size() == 1 && v.pre[0].empty()) v.pre.clear();
    }
    return true;
}

bool allDigits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) if (!isdigit((unsigned char)c)) return false;
    return true;
}

// Splits "rc1" into ("rc", 1) so that rc2 > rc1 and beta.2 > beta.1 and rc10 > rc9.
int comparePre(const Ver& a, const Ver& b) {
    if (a.pre.empty() && b.pre.empty()) return 0;
    if (a.pre.empty()) return 1;    // a release is newer than its prerelease
    if (b.pre.empty()) return -1;
    const size_t n = std::max(a.pre.size(), b.pre.size());
    for (size_t k = 0; k < n; k++) {
        if (k >= a.pre.size()) return -1;   // fewer parts = older (semver)
        if (k >= b.pre.size()) return 1;
        const std::string &x = a.pre[k], &y = b.pre[k];
        const bool nx = allDigits(x), ny = allDigits(y);
        if (nx && ny) {
            const long vx = atol(x.c_str()), vy = atol(y.c_str());
            if (vx != vy) return vx < vy ? -1 : 1;
        } else if (nx != ny) {
            return nx ? -1 : 1;             // numbers sort before words
        } else {
            // words: compare the letters, then a trailing number ("rc10" > "rc9")
            size_t px = 0, py = 0;
            while (px < x.size() && !isdigit((unsigned char)x[px])) px++;
            while (py < y.size() && !isdigit((unsigned char)y[py])) py++;
            const int c = x.substr(0, px).compare(y.substr(0, py));
            if (c != 0) return c < 0 ? -1 : 1;
            const long vx = px < x.size() ? atol(x.c_str() + px) : -1, vy = py < y.size() ? atol(y.c_str() + py) : -1;
            if (vx != vy) return vx < vy ? -1 : 1;
        }
    }
    return 0;
}

int compareParsed(const Ver& a, const Ver& b) {
    const size_t n = std::max(a.nums.size(), b.nums.size());
    for (size_t k = 0; k < n; k++) {
        const long x = k < a.nums.size() ? a.nums[k] : 0, y = k < b.nums.size() ? b.nums[k] : 0;
        if (x != y) return x < y ? -1 : 1;
    }
    return comparePre(a, b);
}

} // namespace

bool compareVersions(const std::string& a, const std::string& b, int& result) {
    Ver x, y;
    if (!parse(a, x) || !parse(b, y)) return false;
    result = compareParsed(x, y);
    return true;
}

std::string safeReleaseUrl(const std::string& url) {
    static const char kPrefix[] = "https://github.com/";
    if (url.compare(0, sizeof(kPrefix) - 1, kPrefix) != 0 || url.size() > 300) return kReleasesPage;
    for (char c : url) if ((unsigned char)c < 0x21 || (unsigned char)c > 0x7e) return kReleasesPage;
    return url;
}

bool newestUpdate(const std::string& json, const std::string& current, Release& out, std::string& error) {
    error.clear();
    djson::Json doc;
    if (!djson::parse(json, doc, 2u * 1024u * 1024u)) { error = "GitHub's answer could not be read"; return false; }
    const djson::View list(doc);
    if (!list.isArray()) {
        // GitHub reports a problem (rate limit, repository not found) as {"message": "..."}.
        const std::string m = list.str("message", 120);
        error = m.empty() ? "GitHub's answer was not a release list" : "GitHub says: " + m;
        return false;
    }
    Ver cur;
    if (!parse(current, cur)) { error = "this app's own version is not readable"; return false; }
    const bool curIsPre = !cur.pre.empty();

    bool found = false;
    Ver best;
    for (const djson::View& r : list.items(50)) {
        if (!r.isObject() || r.flag("draft")) continue;
        const bool pre = r.flag("prerelease");
        if (pre && !curIsPre) continue;
        const std::string tag = r.str("tag_name", 80);
        Ver v;
        if (!parse(tag, v)) continue;
        if (compareParsed(v, cur) <= 0) continue;
        if (found && compareParsed(v, best) <= 0) continue;
        found = true;
        best = v;
        out.tag = tag;
        out.name = r.str("name", 120);
        out.url = safeReleaseUrl(r.str("html_url", 300));
        out.prerelease = pre;
    }
    return found;
}

} // namespace update
} // namespace dcu
