// The pictures the Aroma screenshot plugin leaves on the SD card (sd:/wiiu/screenshots, JPEG by default; PNG is the other format
// Discord shows inline), newest first. Read-only: nothing here writes or deletes.
#pragma once
#include <string>
#include <vector>

namespace util {

struct ShotInfo {
    std::string path;        // full path
    std::string name;        // file name
    long long size = 0;      // bytes
    long long mtime = 0;     // seconds since 1970 (0 when the card has no clock); the sort falls back to the name
};

constexpr long long kMaxUploadBytes = 8LL * 1024 * 1024;    // Discord's smallest upload limit for an account without Nitro is 10 MB (8 MB before 2024)

bool hasPictureExtension(const std::string& name);          // .jpg .jpeg .png, any case
// The pictures in `dir` and up to four levels of folders below it, newest first, at most `maxItems`. Files bigger than kMaxUploadBytes and
// empty files are left out. A missing folder gives an empty list.
std::vector<ShotInfo> listScreenshots(const std::string& dir, size_t maxItems);

} // namespace util
