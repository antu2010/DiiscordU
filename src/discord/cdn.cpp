#include "cdn.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace discord {
namespace cdn {

namespace {
bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}
} // namespace

std::string defaultAvatarUrl(const std::string& userId) {
    const unsigned long long id = strtoull(userId.c_str(), nullptr, 10);
    return "https://cdn.discordapp.com/embed/avatars/" + std::to_string((id >> 22) % 6) + ".png";
}

std::string avatarUrl(const User& u, int size) {
    if (u.avatar.empty() || u.id.empty()) return defaultAvatarUrl(u.id);
    return "https://cdn.discordapp.com/avatars/" + u.id + "/" + u.avatar + ".png?size=" + std::to_string(size);
}

std::string guildIconUrl(const Guild& g, int size) {
    if (g.icon.empty() || g.id.empty()) return "";
    return "https://cdn.discordapp.com/icons/" + g.id + "/" + g.icon + ".png?size=" + std::to_string(size);
}

static std::string g_emojiBase = "https://cdn.jsdelivr.net/gh/jdecked/twemoji@15.1.0/assets/72x72/";

void setUnicodeEmojiBase(const std::string& base) {
    g_emojiBase = base;
    if (!g_emojiBase.empty() && g_emojiBase.back() != '/') g_emojiBase += '/';
}

std::string twemojiName(const std::string& s) {
    std::vector<unsigned> cps;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        const int n = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        unsigned cp = n == 1 ? c : n == 2 ? (c & 0x1F) : n == 3 ? (c & 0x0F) : (c & 0x07);
        for (int k = 1; k < n && i + (size_t)k < s.size(); k++) cp = (cp << 6) | ((unsigned char)s[i + (size_t)k] & 0x3F);
        cps.push_back(cp);
        i += (size_t)n;
    }
    bool zwj = false;
    for (unsigned cp : cps) zwj = zwj || cp == 0x200D;
    std::string out;
    char buf[16];
    for (unsigned cp : cps) {
        if (cp == 0xFE0F && !zwj) continue;
        snprintf(buf, sizeof(buf), "%x", cp);
        if (!out.empty()) out += '-';
        out += buf;
    }
    return out;
}

std::string emojiUrl(const Emoji& e, int size) {
    if (e.isCustom()) return "https://cdn.discordapp.com/emojis/" + e.id + ".png?size=" + std::to_string(size);
    if (e.name.empty()) return "";
    return g_emojiBase + twemojiName(e.name) + ".png";
}

std::string stickerUrl(const Emoji& s, int size) {
    if (!s.isSticker() || s.id.empty()) return "";
    return "https://media.discordapp.net/stickers/" + s.id + (s.stickerFormat == 4 ? ".gif" : ".png") + "?size=" + std::to_string(size);
}

std::string resized(const std::string& url, int width, int height) {
    if (url.compare(0, 8, "https://") != 0) return "";
    const size_t hostEnd = url.find_first_of("/?", 8);
    const std::string host = url.substr(8, hostEnd == std::string::npos ? std::string::npos : hostEnd - 8);
    std::string out = url;
    if (host == "cdn.discordapp.com") { // the proxy (media.discordapp.net) is the one that resizes
        const std::string path = url.substr(hostEnd == std::string::npos ? url.size() : hostEnd);
        if (path.compare(0, 13, "/attachments/") == 0 || path.compare(0, 24, "/ephemeral-attachments/") == 0) out = "https://media.discordapp.net" + path;
    }
    if (!(endsWith(host, ".discordapp.net") || host == "cdn.discordapp.com" || host == "media.discordapp.net")) return out; // not ours to resize
    // already carries a size / format of its own: leave those alone, drop nothing (the signature params must stay)
    std::string extra = "format=png";
    if (width > 0) extra += "&width=" + std::to_string(width);
    if (height > 0) extra += "&height=" + std::to_string(height);
    out += out.find('?') == std::string::npos ? "?" : "&";
    out += extra;
    return out;
}

std::string resizedToFit(const std::string& url, int srcW, int srcH, int maxDim) {
    if (srcW <= 0 || srcH <= 0) return resized(url, maxDim, 0);
    const int longest = srcW > srcH ? srcW : srcH;
    if (longest <= maxDim) return resized(url, srcW, srcH);
    const double s = (double)maxDim / (double)longest;
    int w = (int)(srcW * s + 0.5), h = (int)(srcH * s + 0.5);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    return resized(url, w, h);
}

} // namespace cdn
} // namespace discord
