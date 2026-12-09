#include "plugins.h"

#include <cstdio>
#include <vector>

namespace plugins {
namespace {

bool lowerEq(const std::string& s, size_t from, size_t to, const char* lit) {
    size_t i = 0;
    for (; from + i < to && lit[i]; i++) {
        char c = s[from + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != lit[i]) return false;
    }
    return lit[i] == 0 && from + i == to;
}

bool startsLower(const std::string& s, size_t from, size_t to, const char* lit) {
    size_t i = 0;
    for (; lit[i]; i++) {
        if (from + i >= to) return false;
        char c = s[from + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != lit[i]) return false;
    }
    return true;
}

bool trackingKey(const std::string& q, size_t a, size_t b) {   // the name of a parameter is q[a, b)
    static const char* const exact[] = {"fbclid", "gclid", "gclsrc", "dclid", "msclkid", "igshid", "igsh", "mc_cid", "mc_eid", "yclid", "twclid",
                                        "ttclid", "wbraid", "gbraid", "_hsenc", "_hsmi", "mkt_tok", "si", "feature", "ref_src", "ref_url", "s_cid", nullptr};
    for (int i = 0; exact[i]; i++) if (lowerEq(q, a, b, exact[i])) return true;
    return startsLower(q, a, b, "utm_") || startsLower(q, a, b, "pk_") || startsLower(q, a, b, "mtm_");
}

std::string cleanOne(const std::string& url) {
    const size_t hash = url.find('#');
    const std::string frag = hash == std::string::npos ? "" : url.substr(hash);
    const std::string head = url.substr(0, hash == std::string::npos ? url.size() : hash);
    const size_t qm = head.find('?');
    if (qm == std::string::npos) return url;
    const std::string base = head.substr(0, qm), q = head.substr(qm + 1);
    std::string kept;
    size_t i = 0;
    while (i <= q.size()) {
        size_t amp = q.find('&', i);
        if (amp == std::string::npos) amp = q.size();
        if (amp > i) {
            size_t eq = q.find('=', i);
            if (eq == std::string::npos || eq > amp) eq = amp;
            if (!trackingKey(q, i, eq)) { if (!kept.empty()) kept += '&'; kept.append(q, i, amp - i); }
        }
        i = amp + 1;
    }
    return base + (kept.empty() ? "" : "?" + kept) + frag;
}

} // namespace

std::string clearUrls(const std::string& text) {
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        const bool atLink = (text.compare(i, 7, "http://") == 0 || text.compare(i, 8, "https://") == 0) && (i == 0 || text[i - 1] == ' ' || text[i - 1] == '\n' || text[i - 1] == '<' || text[i - 1] == '(' || text[i - 1] == '\t');
        if (!atLink) { out += text[i++]; continue; }
        size_t e = i;
        while (e < text.size() && text[e] != ' ' && text[e] != '\n' && text[e] != '\t' && text[e] != '>' && text[e] != ')') e++;
        out += cleanOne(text.substr(i, e - i));
        i = e;
    }
    return out;
}

std::string anonymousFileName(const std::string& name, uint64_t seed) {
    std::string ext;
    const size_t dot = name.rfind('.');
    if (dot != std::string::npos && name.size() - dot - 1 >= 1 && name.size() - dot - 1 <= 5) {
        for (size_t k = dot; k < name.size(); k++) {
            char c = name[k];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            const bool ok = c == '.' || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
            if (!ok) { ext.clear(); break; }
            ext += c;
        }
    }
    // splitmix64: the same seed always gives the same name, different seeds look unrelated
    uint64_t z = seed + 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    char buf[24];
    snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)z);
    return std::string(buf) + ext;
}

namespace {
std::string safeName(const std::string& n) {
    std::string o;
    for (char c : n) if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') o += c;
    return o.empty() ? "emoji" : o;
}
} // namespace

std::string emojiLink(const std::string& id, const std::string& name, bool animated) {
    return "https://cdn.discordapp.com/emojis/" + id + (animated ? ".gif" : ".png") + "?size=48&name=" + safeName(name);
}

std::string stickerLink(const std::string& id, const std::string& name, int format) {
    return "https://media.discordapp.net/stickers/" + id + (format == 4 ? ".gif" : ".png") + "?size=160&name=" + safeName(name);
}

std::string fakeEmoji(const std::string& text, const std::set<std::string>& usable) {
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] != '<') { out += text[i++]; continue; }
        size_t p = i + 1;
        bool anim = false;
        if (p < text.size() && text[p] == 'a') { anim = true; p++; }
        if (p >= text.size() || text[p] != ':') { out += text[i++]; continue; }
        p++;
        const size_t nameStart = p;
        while (p < text.size() && ((text[p] >= 'a' && text[p] <= 'z') || (text[p] >= 'A' && text[p] <= 'Z') || (text[p] >= '0' && text[p] <= '9') || text[p] == '_')) p++;
        if (p == nameStart || p >= text.size() || text[p] != ':') { out += text[i++]; continue; }
        const std::string name = text.substr(nameStart, p - nameStart);
        p++;
        const size_t idStart = p;
        while (p < text.size() && text[p] >= '0' && text[p] <= '9') p++;
        if (p == idStart || p - idStart > 24 || p >= text.size() || text[p] != '>') { out += text[i++]; continue; }
        const std::string id = text.substr(idStart, p - idStart);
        if (usable.count(id)) out.append(text, i, p + 1 - i);
        else out += emojiLink(id, name, anim);
        i = p + 1;
    }
    return out;
}

} // namespace plugins
