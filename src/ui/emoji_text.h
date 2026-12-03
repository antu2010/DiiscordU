// Finds the emoji in a UTF-8 string, so the UI can draw them as pictures instead of font glyphs.
//
// The console has no colour-emoji font (and the embedded symbols font only has monochrome dingbats), so an emoji that is drawn
// as text comes out as the replacement mark. dsn.cpp walks every string it is asked to draw with segment() below and draws
// each emoji "cluster" as a Twemoji picture (the same pictures the picker and the reactions already ask for) and the rest
// as normal text.
//
// A cluster is what a person sees as ONE emoji: a base character plus its variation selector, skin tone, keycap mark,
// zero-width-joiner continuations (family, couple, profession sequences), tag characters, or a pair of regional
// indicators (a flag). Pure functions, no ImGui: host-tested.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ui {
namespace emojitext {

struct Seg {
    size_t begin = 0, len = 0;
    bool emoji = false;
};

// Decodes the UTF-8 character at s[i]. false at the end of the string or on a malformed sequence.
inline bool decode(const std::string& s, size_t i, uint32_t& cp, size_t& len) {
    if (i >= s.size()) return false;
    const unsigned char c = (unsigned char)s[i];
    size_t n;
    if (c < 0x80) { cp = c; len = 1; return true; }
    else if ((c >> 5) == 6) { cp = c & 0x1F; n = 2; }
    else if ((c >> 4) == 14) { cp = c & 0x0F; n = 3; }
    else if ((c >> 3) == 30) { cp = c & 0x07; n = 4; }
    else return false;
    if (i + n > s.size()) return false;
    for (size_t k = 1; k < n; k++) {
        const unsigned char cc = (unsigned char)s[i + k];
        if ((cc & 0xC0) != 0x80) return false;
        cp = (cp << 6) | (cc & 0x3F);
    }
    len = n;
    return true;
}

inline bool isRegionalIndicator(uint32_t c) { return c >= 0x1F1E6 && c <= 0x1F1FF; }

// Characters that are an emoji on their own (Unicode's "Emoji_Presentation"), outside the Basic Multilingual Plane.
inline bool isAstralEmoji(uint32_t c) {
    return (c >= 0x1F000 && c <= 0x1F0FF) || (c >= 0x1F100 && c <= 0x1F2FF) || (c >= 0x1F300 && c <= 0x1F64F) ||
           (c >= 0x1F680 && c <= 0x1F6FF) || (c >= 0x1F7E0 && c <= 0x1F7EB) || (c >= 0x1F900 && c <= 0x1F9FF) ||
           (c >= 0x1FA70 && c <= 0x1FAFF);
}

// BMP characters that are an emoji without needing U+FE0F after them (the others, like U+2764, are text until U+FE0F says so).
inline bool isBmpDefaultEmoji(uint32_t c) {
    static const uint16_t kRanges[][2] = {
        {0x231A, 0x231B}, {0x23E9, 0x23EC}, {0x23F0, 0x23F0}, {0x23F3, 0x23F3}, {0x25FD, 0x25FE}, {0x2614, 0x2615},
        {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693}, {0x26A1, 0x26A1}, {0x26AA, 0x26AB}, {0x26BD, 0x26BE},
        {0x26C4, 0x26C5}, {0x26CE, 0x26CE}, {0x26D4, 0x26D4}, {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5},
        {0x26FA, 0x26FA}, {0x26FD, 0x26FD}, {0x2705, 0x2705}, {0x270A, 0x270B}, {0x2728, 0x2728}, {0x274C, 0x274C},
        {0x274E, 0x274E}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
        {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55},
    };
    if (c > 0xFFFF) return false;
    for (const auto& r : kRanges)
        if (c >= r[0] && c <= r[1]) return true;
    return false;
}

// A BMP symbol that becomes an emoji when U+FE0F follows it: (c), (r), double exclamation, arrows, hearts, weather...
inline bool isBmpTextSymbol(uint32_t c) { return c == 0xA9 || c == 0xAE || (c >= 0x203C && c <= 0x3299); }

inline bool isEmojiBaseAnywhere(uint32_t c) { return isAstralEmoji(c) || isBmpDefaultEmoji(c) || isBmpTextSymbol(c); }

// Length in bytes of the emoji cluster starting at s[i], or 0 when what is there is not an emoji.
inline size_t clusterLen(const std::string& s, size_t i) {
    uint32_t cp = 0, c2 = 0, c3 = 0;
    size_t l = 0, l2 = 0, l3 = 0;
    if (!decode(s, i, cp, l)) return 0;
    size_t p = i + l;

    if ((cp >= '0' && cp <= '9') || cp == '#' || cp == '*') { // keycap: 1 + U+FE0F? + U+20E3
        size_t q = p;
        if (decode(s, q, c2, l2) && c2 == 0xFE0F) q += l2;
        if (decode(s, q, c2, l2) && c2 == 0x20E3) return q + l2 - i;
        return 0;
    }
    if (isRegionalIndicator(cp)) { // a flag is two of them
        if (decode(s, p, c2, l2) && isRegionalIndicator(c2)) p += l2;
        return p - i;
    }

    bool base = isAstralEmoji(cp) || isBmpDefaultEmoji(cp);
    if (!base && isBmpTextSymbol(cp) && decode(s, p, c2, l2) && c2 == 0xFE0F) base = true;
    if (!base) return 0;

    for (;;) {
        if (!decode(s, p, c2, l2)) break;
        if (c2 == 0xFE0F || c2 == 0x20E3 || (c2 >= 0x1F3FB && c2 <= 0x1F3FF) || (c2 >= 0xE0020 && c2 <= 0xE007F)) { p += l2; continue; }
        if (c2 == 0x200D) { // joiner: only a continuation when an emoji follows it
            if (decode(s, p + l2, c3, l3) && isEmojiBaseAnywhere(c3)) { p += l2 + l3; continue; }
        }
        break;
    }
    return p - i;
}

// A quick test that costs one pass over the bytes: can this string hold an emoji at all? (the lead bytes of U+00A9/AE,
// U+2xxx, U+3xxx and the astral planes). Most strings say no, and then nothing else here runs.
inline bool mayHaveEmoji(const std::string& s) {
    for (unsigned char c : s)
        if (c == 0xC2 || c == 0xE2 || c == 0xE3 || c == 0xF0) return true;
    return false;
}

// Splits `s` into runs of text and emoji clusters, in order, covering every byte.
inline std::vector<Seg> segment(const std::string& s) {
    std::vector<Seg> out;
    size_t textStart = 0, i = 0;
    while (i < s.size()) {
        const size_t n = clusterLen(s, i);
        if (n > 0) {
            if (i > textStart) out.push_back({textStart, i - textStart, false});
            out.push_back({i, n, true});
            i += n;
            textStart = i;
            continue;
        }
        uint32_t cp;
        size_t l;
        i += decode(s, i, cp, l) ? l : 1;
    }
    if (textStart < s.size()) out.push_back({textStart, s.size() - textStart, false});
    return out;
}

inline bool hasEmoji(const std::string& s) {
    if (!mayHaveEmoji(s)) return false;
    for (size_t i = 0; i < s.size();) {
        if (clusterLen(s, i) > 0) return true;
        uint32_t cp;
        size_t l;
        i += decode(s, i, cp, l) ? l : 1;
    }
    return false;
}

} // namespace emojitext
} // namespace ui
