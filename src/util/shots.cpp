#include "shots.h"

#include <algorithm>
#include <cctype>
#include <dirent.h>
#include <sys/stat.h>

namespace util {

bool hasPictureExtension(const std::string& name) {
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || name.size() - dot > 6) return false;
    std::string e = name.substr(dot + 1);
    for (char& c : e) c = (char)std::tolower((unsigned char)c);
    return e == "jpg" || e == "jpeg" || e == "png";
}

namespace {
constexpr int kMaxShotDepth = 4;   // folders below the screenshot folder that are searched
void scan(const std::string& dir, int depth, std::vector<ShotInfo>& out, size_t cap) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (struct dirent* e = readdir(d)) {
        const std::string name = e->d_name;
        if (name.empty() || name[0] == '.') continue;
        const std::string path = dir + "/" + name;
        struct stat st;
        if (stat(path.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < kMaxShotDepth) scan(path, depth + 1, out, cap);
        } else if (S_ISREG(st.st_mode) && hasPictureExtension(name) && st.st_size > 0 && st.st_size <= kMaxUploadBytes) {
            if (out.size() >= cap * 8 + 64) break;   // a folder with thousands of files: keep looking bounded
            ShotInfo s;
            s.path = path;
            s.name = name;
            s.size = (long long)st.st_size;
            s.mtime = (long long)st.st_mtime;
            out.push_back(std::move(s));
        }
    }
    closedir(d);
}
} // namespace

std::vector<ShotInfo> listScreenshots(const std::string& dir, size_t maxItems) {
    std::vector<ShotInfo> v;
    scan(dir, 0, v, maxItems);
    // File names carry the time of the shot, so they order a card without a clock; the modification time leads when there is one.
    std::sort(v.begin(), v.end(), [](const ShotInfo& a, const ShotInfo& b) {
        if (a.mtime != b.mtime) return a.mtime > b.mtime;
        return a.path > b.path;
    });
    if (v.size() > maxItems) v.resize(maxItems);
    return v;
}

} // namespace util
