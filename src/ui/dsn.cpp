#include <unordered_map>

#include "dsn.h"
#include "markdown.h"

#include "emoji_text.h"

#include <imgui_internal.h> // ImDrawList::_Data / PrimReserve for the filled fans

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <vector>

namespace ui {
namespace dsn {

namespace {
Colors g_c;
m3e::FocusMorph g_focus;
float g_dt = 1.0f / 60.0f;
uint64_t g_frame = 0;
bool g_inited = false;

m3e::Rgb8 hueColor(const std::string& id) {
    // A stable hue from the id (its last digits are the random part of a snowflake).
    uint32_t h = 2166136261u;
    for (char ch : id) h = (h ^ (uint8_t)ch) * 16777619u;
    return m3e::fromHsl((float)(h % 360) / 360.0f, 0.55f, 0.55f);
}
} // namespace

ImU32 rgb(m3e::Rgb8 c, int a) { return IM_COL32(c.r, c.g, c.b, a); }

ImU32 alpha(ImU32 col, float a) {
    const int al = (int)(((col >> IM_COL32_A_SHIFT) & 0xFF) * std::min(1.0f, std::max(0.0f, a)));
    return (col & 0x00FFFFFFu) | ((ImU32)al << IM_COL32_A_SHIFT);
}

namespace {
theme::Prefs g_theme;
uint64_t g_bgTex = 0;
int g_bgW = 0, g_bgH = 0;
float g_bgAlpha = 0.0f, g_panelAlpha = 1.0f;

// A step lighter (dark themes) or darker (light themes): the next layer of grey above a colour the user picked.
m3e::Rgb8 stepUp(m3e::Rgb8 c, bool light) {
    const m3e::Hsl h = m3e::toHsl(c);
    return m3e::fromHsl(h.h, h.s, std::min(1.0f, std::max(0.0f, h.l + (light ? -0.06f : 0.06f))));
}
} // namespace

void setTheme(const theme::Prefs& in) {
    theme::Prefs p = in;
    p.sanitize();
    g_theme = p;
    const bool light = p.mode == theme::Light;
    const m3e::Rgb8 tertiarySeed = p.accent2;
    m3e::Palette pal = m3e::derive(p.accent, light, &tertiarySeed);
    if (p.mode == theme::Oled) {   // true black for the screen and the rail, a hair of grey for each layer above it
        pal.surface = {0, 0, 0};
        pal.surfaceLow = {6, 6, 6};
        pal.surfaceContainer = {13, 13, 13};
        pal.surfaceHigh = {24, 24, 24};
        pal.surfaceHighest = {36, 36, 36};
        pal.onSurface = {232, 232, 232};
        pal.onSurfaceVariant = {168, 168, 168};
        pal.outline = {96, 96, 96};
    }
    // Colours the user changed replace the derived ones; the neighbours that only make sense next to them follow.
    using theme::R_Background; using theme::R_Rail; using theme::R_Sidebar; using theme::R_Chat; using theme::R_Raised; using theme::R_Text; using theme::R_Muted; using theme::R_Online; using theme::R_Danger;
    if (p.custom[R_Background]) pal.surface = p.color[R_Background];
    m3e::Rgb8 rail = pal.surface;
    if (p.custom[R_Rail]) rail = p.color[R_Rail];
    if (p.custom[R_Sidebar]) pal.surfaceLow = p.color[R_Sidebar];
    if (p.custom[R_Chat]) pal.surfaceContainer = p.color[R_Chat];
    if (p.custom[R_Raised]) { pal.surfaceHigh = p.color[R_Raised]; pal.surfaceHighest = stepUp(p.color[R_Raised], light); }
    if (p.custom[R_Text]) pal.onSurface = p.color[R_Text];
    if (p.custom[R_Muted]) { pal.onSurfaceVariant = p.color[R_Muted]; pal.outline = m3e::mix(p.color[R_Muted], pal.surfaceContainer, 0.45f); }

    g_c.primary = rgb(pal.primary);
    g_c.onPrimary = rgb(pal.onPrimary);
    g_c.primaryContainer = rgb(pal.primaryContainer);
    g_c.onPrimaryContainer = rgb(pal.onPrimaryContainer);
    g_c.secondaryContainer = rgb(pal.secondaryContainer);
    g_c.onSecondaryContainer = rgb(pal.onSecondaryContainer);
    g_c.tertiary = rgb(pal.tertiary);
    g_c.tertiaryContainer = rgb(pal.tertiaryContainer);
    g_c.onTertiaryContainer = rgb(pal.onTertiaryContainer);
    g_c.surface = rgb(pal.surface);
    g_c.surfaceLow = rgb(pal.surfaceLow);
    g_c.surfaceContainer = rgb(pal.surfaceContainer);
    g_c.surfaceHigh = rgb(pal.surfaceHigh);
    g_c.surfaceHighest = rgb(pal.surfaceHighest);
    g_c.onSurface = rgb(pal.onSurface);
    g_c.onSurfaceVariant = rgb(pal.onSurfaceVariant);
    g_c.outline = rgb(pal.outline);
    g_c.errorContainer = rgb(pal.errorContainer);
    g_c.onErrorContainer = rgb(pal.onErrorContainer);
    g_c.error = p.custom[R_Danger] ? rgb(p.color[R_Danger]) : rgb(m3e::tone(0.0f, 0.75f, light ? 40 : 80));
    g_c.online = p.custom[R_Online] ? rgb(p.color[R_Online]) : rgb(m3e::tone(0.38f, 0.7f, light ? 40 : 75));
    if (p.custom[R_Danger]) {   // the red chips and banners follow the user's red
        g_c.errorContainer = rgb(m3e::mix(p.color[R_Danger], pal.surfaceContainer, light ? 0.78f : 0.72f));
        g_c.onErrorContainer = rgb(m3e::mix(p.color[R_Danger], light ? m3e::Rgb8{0, 0, 0} : m3e::Rgb8{255, 255, 255}, 0.7f));
    }
    g_c.scrim = IM_COL32(0, 0, 0, light ? 110 : 150);
    g_c.rail = rgb(rail);
    g_c.sidebar = g_c.surfaceLow;
    g_c.chat = g_c.surfaceContainer;
    const m3e::Rgb8 gb = p.gradient ? p.accent2 : p.accent;
    g_c.gradA = rgb(p.accent);
    g_c.gradB = rgb(gb);
    g_c.onGrad = rgb(theme::onColour(m3e::mix(p.accent, gb, 0.5f)));
    g_c.light = light;
    g_c.glass = p.glass;
    g_inited = true;
}

void setAccent(m3e::Rgb8 accent, bool light) {
    theme::Prefs p;
    p.mode = light ? theme::Light : theme::Dark;
    p.preset = -1;
    p.accent = accent;
    p.accent2 = accent;
    p.gradient = false;
    setTheme(p);
}

const theme::Prefs& currentTheme() { return g_theme; }

const Colors& c() {
    if (!g_inited) setTheme(theme::Prefs());
    return g_c;
}

void beginFrame() {
    const float d = ImGui::GetIO().DeltaTime;
    g_dt = d > 0.0f && d < 0.25f ? d : 1.0f / 60.0f;
    g_frame++;
}
float dt() { return g_dt; }
uint64_t frameNo() { return g_frame; }
void resetMotion() { g_focus.clear(); }

// ---- text ------------------------------------------------------------------------------------------------------

namespace {
std::function<uint64_t(const std::string&)> g_emojiTex;

// An emoji is drawn as a square picture a little larger than the text is tall, in a slot a little wider than that.
inline float emojiSide(float size) { return size * 1.08f; }
inline float emojiAdvance(float size) { return size * 1.22f; }

struct Placed {
    size_t begin = 0, end = 0;   // bytes of the source string
    bool emoji = false;
    float x = 0.0f, y = 0.0f;
};
struct Layout {
    std::vector<Placed> items;
    float w = 0.0f, h = 0.0f;
};

float runWidth(ImFont* f, float size, const char* b, const char* e) { return f->CalcTextSizeA(size, 1e9f, 0.0f, b, e).x; }

// Lays out a string that holds emoji: words wrap at spaces like ImGui's own wrapping, an emoji is one unbreakable item,
// a word longer than the line is cut between characters. width <= 0: no wrapping (only '\n' breaks lines).
Layout layoutEmojiText(float size, const std::string& s, float width) {
    Layout lay;
    ImFont* f = ImGui::GetFont();
    const char* base = s.c_str();
    float x = 0.0f, y = 0.0f;
    bool softStart = false;   // at the start of a line made by wrapping: spaces there are dropped
    auto newline = [&](bool soft) { lay.w = std::max(lay.w, x); x = 0.0f; y += size; softStart = soft; };
    auto place = [&](size_t b, size_t e, bool emoji, float w) {
        Placed p;
        p.begin = b; p.end = e; p.emoji = emoji; p.x = x; p.y = y;
        lay.items.push_back(p);
        x += w;
        softStart = false;
    };

    for (const emojitext::Seg& sg : emojitext::segment(s)) {
        if (sg.emoji) {
            const float w = emojiAdvance(size);
            if (width > 0.0f && x > 0.0f && x + w > width) newline(true);
            place(sg.begin, sg.begin + sg.len, true, w);
            continue;
        }
        size_t i = sg.begin;
        const size_t stop = sg.begin + sg.len;
        while (i < stop) {
            const char c = s[i];
            if (c == '\n') { newline(false); i++; continue; }
            if (c == '\r') { i++; continue; }
            if (c == ' ' || c == '\t') {
                size_t j = i;
                while (j < stop && (s[j] == ' ' || s[j] == '\t')) j++;
                const float w = runWidth(f, size, base + i, base + j);
                if (softStart) { i = j; continue; }
                if (width > 0.0f && x + w > width) { newline(true); i = j; continue; }
                place(i, j, false, w);
                i = j;
                continue;
            }
            size_t j = i;
            while (j < stop && s[j] != ' ' && s[j] != '\t' && s[j] != '\n' && s[j] != '\r') j++;
            float w = runWidth(f, size, base + i, base + j);
            if (width > 0.0f && x > 0.0f && x + w > width) { newline(true); }
            if (width > 0.0f && w > width) {   // longer than a whole line: cut it between characters
                size_t k = i;
                while (k < j) {
                    uint32_t cp;
                    size_t l;
                    if (!emojitext::decode(s, k, cp, l)) l = 1;
                    const float cw = runWidth(f, size, base + k, base + k + l);
                    if (x > 0.0f && x + cw > width) newline(true);
                    place(k, k + l, false, cw);
                    k += l;
                }
            } else {
                place(i, j, false, w);
            }
            i = j;
        }
    }
    lay.w = std::max(lay.w, x);
    lay.h = lay.items.empty() && y == 0.0f ? 0.0f : y + size;
    return lay;
}

void drawLayout(ImDrawList* d, ImFont* f, float size, float x0, float y0, ImU32 col, const std::string& s, const Layout& lay) {
    const int a = (int)((col >> IM_COL32_A_SHIFT) & 0xFF);
    for (const Placed& p : lay.items) {
        if (p.emoji) {
            const uint64_t tex = g_emojiTex ? g_emojiTex(s.substr(p.begin, p.end - p.begin)) : 0;
            if (!tex) continue;   // not downloaded yet (or it failed): leave the slot empty, never a replacement mark
            const float side = emojiSide(size);
            const float px = x0 + p.x + (emojiAdvance(size) - side) * 0.5f, py = y0 + p.y + (size - side) * 0.5f;
            d->AddImage((ImTextureID)tex, ImVec2(px, py), ImVec2(px + side, py + side), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, a));
        } else {
            d->AddText(f, size, ImVec2(x0 + p.x, y0 + p.y), col, s.c_str() + p.begin, s.c_str() + p.end);
        }
    }
}

// Draws one line of text (no wrapping): the fast path when it has no emoji.
void drawPlain(ImDrawList* d, float size, float x, float y, ImU32 col, const std::string& s) {
    ImFont* f = ImGui::GetFont();
    if (!emojitext::hasEmoji(s)) { d->AddText(f, size, ImVec2(x, y), col, s.c_str()); return; }
    drawLayout(d, f, size, x, y, col, s, layoutEmojiText(size, s, 0.0f));
}
} // namespace

void setEmojiProvider(std::function<uint64_t(const std::string&)> fn) { g_emojiTex = std::move(fn); }

ImVec2 textSize(float size, const std::string& s) {
    if (!emojitext::hasEmoji(s)) return ImGui::GetFont()->CalcTextSizeA(size, 1e9f, 0.0f, s.c_str());
    const Layout lay = layoutEmojiText(size, s, 0.0f);
    return ImVec2(lay.w, lay.h);
}

std::string fit(float size, const std::string& s, float maxWidth) {
    if (maxWidth <= 0.0f) return "";
    if (textSize(size, s).x <= maxWidth) return s;
    // Cut points: the start of each character, but never inside an emoji.
    std::vector<size_t> cuts;
    for (size_t i = 0; i < s.size();) {
        cuts.push_back(i);
        size_t n = emojitext::clusterLen(s, i);
        if (n == 0) {
            uint32_t cp;
            size_t l;
            n = emojitext::decode(s, i, cp, l) ? l : 1;
        }
        i += n;
    }
    for (size_t k = cuts.size(); k-- > 0;) {
        const std::string cand = s.substr(0, cuts[k]) + "...";
        if (textSize(size, cand).x <= maxWidth) return cand;
    }
    return "";
}

float wrappedHeight(float size, const std::string& s, float width) {
    if (s.empty()) return 0.0f;
    if (!emojitext::hasEmoji(s)) return ImGui::GetFont()->CalcTextSizeA(size, 1e9f, width, s.c_str()).y;
    return layoutEmojiText(size, s, width).h;
}

void text(ImDrawList* d, float size, float x, float y, ImU32 col, const std::string& s, float maxWidth, bool bold) {
    const std::string t = maxWidth > 0.0f ? fit(size, s, maxWidth) : s;
    // One font file, so weight is faux: the same glyphs twice, a hair apart (as Ufin does for M3E headlines).
    if (bold) drawPlain(d, size, x + std::max(0.7f, size * 0.022f), y, col, t);
    drawPlain(d, size, x, y, col, t);
}

void textRight(ImDrawList* d, float size, float right, float y, ImU32 col, const std::string& s) {
    drawPlain(d, size, right - textSize(size, s).x, y, col, s);
}

void textCentered(ImDrawList* d, float size, float cx, float y, ImU32 col, const std::string& s) {
    drawPlain(d, size, cx - textSize(size, s).x * 0.5f, y, col, s);
}

void wrapped(ImDrawList* d, float size, float x, float y, float width, ImU32 col, const std::string& s) {
    if (!emojitext::hasEmoji(s)) { d->AddText(ImGui::GetFont(), size, ImVec2(x, y), col, s.c_str(), nullptr, width); return; }
    drawLayout(d, ImGui::GetFont(), size, x, y, col, s, layoutEmojiText(size, s, width));
}

// ---- rich text (markdown) ----------------------------------------------------------------------------------------

namespace {

struct RPiece {
    enum Kind : uint8_t { Text, Bar, CodeBg, Bullet } kind = Text;
    float x = 0, y = 0, w = 0, h = 0, size = 0;
    uint8_t style = 0;
    std::string text;
};
struct RLayout {
    std::vector<RPiece> pieces;
    float h = 0;
};

float runWidth(float size, const std::string& t, uint8_t style) {
    return textSize(size, t).x + ((style & md::Bold) ? std::max(0.7f, size * 0.022f) : 0.0f);
}

size_t utf8Len(const std::string& s, size_t i) {
    const unsigned char c = (unsigned char)s[i];
    const size_t n = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    return std::min(n, s.size() - i);
}

RLayout buildRich(float base, const std::string& s, float width) {
    RLayout L;
    const std::vector<md::Block> blocks = md::parse(s);
    float y = 0.0f;
    for (size_t bi = 0; bi < blocks.size(); bi++) {
        const md::Block& b = blocks[bi];
        float size = base;
        uint8_t force = 0;
        float indent = 0.0f;
        switch (b.kind) {
            case md::Kind::Heading1: size = base * 1.55f; force = md::Bold; break;
            case md::Kind::Heading2: size = base * 1.35f; force = md::Bold; break;
            case md::Kind::Heading3: size = base * 1.18f; force = md::Bold; break;
            case md::Kind::Subtext: size = base * 0.82f; break;
            case md::Kind::Quote: indent = 16.0f; break;
            case md::Kind::Bullet: indent = 22.0f; break;
            case md::Kind::CodeBlock: size = base * 0.92f; indent = 10.0f; break;
            default: break;
        }
        const float lh = textSize(size, "Ag").y;
        const float avail = std::max(40.0f, width - indent - (b.kind == md::Kind::CodeBlock ? 10.0f : 0.0f));
        const float top = y + (b.kind == md::Kind::CodeBlock ? 6.0f : 0.0f);
        float x = 0.0f;
        float cy = top;
        bool lineStart = true;
        auto newline = [&] { cy += lh; x = 0.0f; lineStart = true; };
        auto place = [&](const std::string& t, uint8_t st) {
            RPiece p;
            p.kind = RPiece::Text;
            p.x = indent + x;
            p.y = cy;
            p.size = size;
            p.style = (uint8_t)(st | force);
            p.text = t;
            p.w = runWidth(size, t, p.style);
            x += p.w;
            lineStart = false;
            L.pieces.push_back(p);
        };
        for (const md::Span& sp : b.spans) {
            const uint8_t st = b.kind == md::Kind::CodeBlock ? (uint8_t)md::Code : sp.style;
            size_t i = 0;
            while (i <= sp.text.size()) {
                if (i == sp.text.size()) break;
                if (sp.text[i] == '\n') { newline(); i++; continue; }
                // a token: a run of spaces, or a word
                const bool space = sp.text[i] == ' ';
                size_t j = i;
                while (j < sp.text.size() && sp.text[j] != '\n' && (sp.text[j] == ' ') == space) j++;
                const std::string tok = sp.text.substr(i, j - i);
                i = j;
                if (space) {
                    if (lineStart && b.kind != md::Kind::CodeBlock) continue;   // no spaces at the start of a wrapped line
                    place(tok, st);
                    continue;
                }
                float w = runWidth(size, tok, (uint8_t)(st | force));
                if (x + w > avail && x > 0.0f) newline();
                if (w <= avail) { place(tok, st); continue; }
                // longer than a whole line: break it between characters
                size_t k = 0;
                while (k < tok.size()) {
                    std::string chunk;
                    while (k < tok.size()) {
                        const size_t n = utf8Len(tok, k);
                        const std::string next = chunk + tok.substr(k, n);
                        if (!chunk.empty() && x + runWidth(size, next, (uint8_t)(st | force)) > avail) break;
                        chunk = next;
                        k += n;
                    }
                    place(chunk, st);
                    if (k < tok.size()) newline();
                }
            }
        }
        float bottom = cy + lh;
        if (b.spans.empty()) bottom = top + lh;
        if (b.kind == md::Kind::Quote) { RPiece r; r.kind = RPiece::Bar; r.x = 2.0f; r.y = top; r.w = 3.0f; r.h = bottom - top; L.pieces.insert(L.pieces.begin() + 0, r); }
        if (b.kind == md::Kind::Bullet) { RPiece r; r.kind = RPiece::Bullet; r.x = 6.0f; r.y = top; r.size = size; L.pieces.push_back(r); }
        if (b.kind == md::Kind::CodeBlock) {
            RPiece r;
            r.kind = RPiece::CodeBg;
            r.x = 0.0f; r.y = y; r.w = width; r.h = bottom + 6.0f - y;
            L.pieces.insert(L.pieces.begin() + 0, r);
            bottom += 6.0f;
        }
        y = bottom + (b.kind == md::Kind::Heading1 || b.kind == md::Kind::Heading2 ? 4.0f : b.kind == md::Kind::CodeBlock ? 3.0f : 1.0f);
    }
    L.h = blocks.empty() ? 0.0f : std::max(0.0f, y - 1.0f);
    return L;
}

const RLayout& richLayout(float size, const std::string& s, float width) {
    static std::unordered_map<uint64_t, RLayout> cache;
    uint64_t key = std::hash<std::string>()(s);
    key ^= ((uint64_t)(uint32_t)(size * 100.0f) << 32) ^ (uint64_t)(uint32_t)(width * 10.0f) * 0x9E3779B97F4A7C15ull;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    if (cache.size() > 400) cache.clear();
    return cache.emplace(key, buildRich(size, s, width)).first->second;
}

} // namespace

float richHeight(float size, const std::string& s, float width) {
    if (!md::hasMarkdown(s)) return wrappedHeight(size, s, width);
    return richLayout(size, s, width).h;
}

void rich(ImDrawList* d, float size, float x, float y, float width, ImU32 col, const std::string& s, bool reveal) {
    if (!md::hasMarkdown(s)) { wrapped(d, size, x, y, width, col, s); return; }
    const RLayout& L = richLayout(size, s, width);
    for (const RPiece& p : L.pieces) {
        switch (p.kind) {
            case RPiece::Bar: roundRect(d, x + p.x, y + p.y, x + p.x + p.w, y + p.y + p.h, 2.0f, alpha(c().outline, 0.9f)); break;
            case RPiece::CodeBg: roundRect(d, x + p.x, y + p.y, x + p.x + p.w, y + p.y + p.h, 8.0f, c().surfaceHigh); break;
            case RPiece::Bullet: d->AddCircleFilled(ImVec2(x + p.x + 4.0f, y + p.y + textSize(p.size, "Ag").y * 0.5f), 3.0f, col); break;
            case RPiece::Text: {
                const float lh = textSize(p.size, "Ag").y;
                const float px = x + p.x, py = y + p.y;
                const bool code = (p.style & md::Code) != 0, spoiler = (p.style & md::Spoiler) != 0;
                if (code && !(p.text == " ")) roundRect(d, px - 1.0f, py + 1.0f, px + p.w + 1.0f, py + lh - 1.0f, 5.0f, c().surfaceHigh);
                if (spoiler) {
                    roundRect(d, px - 1.0f, py + 1.0f, px + p.w + 1.0f, py + lh - 1.0f, 5.0f, reveal ? alpha(c().onSurface, 0.12f) : c().surfaceHigh);
                    if (!reveal) break;
                }
                const ImU32 ink = (p.style & md::Link) ? c().primary : code ? c().onSurfaceVariant : col;
                const bool italic = (p.style & md::Italic) != 0;
                const int v0 = d->VtxBuffer.Size;
                if (p.style & md::Bold) drawPlain(d, p.size, px + std::max(0.7f, p.size * 0.022f), py, ink, p.text);
                drawPlain(d, p.size, px, py, ink, p.text);
                if (italic) {   // no italic font: lean the glyphs (and anything drawn with them) to the right
                    const float base = py + p.size;
                    for (int i = v0; i < d->VtxBuffer.Size; i++) d->VtxBuffer[i].pos.x += (base - d->VtxBuffer[i].pos.y) * 0.2f;
                }
                if (p.style & (md::Underline | md::Link)) d->AddLine(ImVec2(px, py + p.size * 1.02f), ImVec2(px + p.w, py + p.size * 1.02f), ink, 1.3f);
                if (p.style & md::Strike) d->AddLine(ImVec2(px, py + p.size * 0.58f), ImVec2(px + p.w, py + p.size * 0.58f), ink, 1.3f);
                break;
            }
        }
    }
}

// ---- surfaces ----------------------------------------------------------------------------------------------------

void roundRect(ImDrawList* d, float x0, float y0, float x1, float y1, float r, ImU32 col) {
    d->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), col, std::min(r, std::min(x1 - x0, y1 - y0) * 0.5f));
}
void roundRectOutline(ImDrawList* d, float x0, float y0, float x1, float y1, float r, ImU32 col, float t) {
    d->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), col, std::min(r, std::min(x1 - x0, y1 - y0) * 0.5f), 0, t);
}
void pill(ImDrawList* d, float x0, float y0, float x1, float y1, ImU32 col) { roundRect(d, x0, y0, x1, y1, 1e5f, col); }

void focusSurface(ImDrawList* d, float x0, float y0, float x1, float y1, float rest, uint32_t key) {
    const float morph = key == 0 ? 1.0f : g_focus.get(key, g_frame, g_dt);
    const float r = m3e::morphRadius(rest, x1 - x0, y1 - y0, morph);
    roundRect(d, x0, y0, x1, y1, r, c().primaryContainer);
    roundRectOutline(d, x0, y0, x1, y1, r, alpha(c().primary, 0.85f), 2.0f);
}

namespace {
// A filled triangle that adds an EVEN number of indices. ImGui's anti-aliased triangle adds 21 (odd), which makes the
// next draw command start at an odd 16-bit index offset, i.e. a 2-byte-aligned (not 4-byte-aligned) pointer handed to
// GX2DrawIndexedEx. Whether the Wii U's GPU minds is not something I can test here, so no draw command starts there:
// one more, degenerate (zero-area, invisible) triangle makes the count even.
void triFilled(ImDrawList* d, ImVec2 a, ImVec2 b, ImVec2 c, ImU32 col) {
    d->AddTriangleFilled(a, b, c, col);
    d->PrimReserve(3, 0);
    const ImDrawIdx last = (ImDrawIdx)(d->_VtxCurrentIdx - 1);
    d->PrimWriteIdx(last);
    d->PrimWriteIdx(last);
    d->PrimWriteIdx(last);
}

void fan(ImDrawList* d, float cx, float cy, float r, const float* pts, int segs, ImU32 col) {
    if (r < 1.0f) return;
    const ImVec2 uv = d->_Data->TexUvWhitePixel;
    d->PrimReserve(segs * 3, segs + 1);
    const ImDrawIdx base = (ImDrawIdx)d->_VtxCurrentIdx;
    d->PrimWriteVtx(ImVec2(cx, cy), uv, col);
    for (int i = 0; i < segs; i++) d->PrimWriteVtx(ImVec2(cx + pts[2 * i] * r, cy + pts[2 * i + 1] * r), uv, col);
    for (int i = 0; i < segs; i++) {
        d->PrimWriteIdx(base);
        d->PrimWriteIdx((ImDrawIdx)(base + 1 + i));
        d->PrimWriteIdx((ImDrawIdx)(base + 1 + (i + 1) % segs));
    }
}
} // namespace

void cookie(ImDrawList* d, float cx, float cy, float r, int lobes, float amp, float rot, ImU32 col) {
    const int segs = std::max(32, std::min(96, lobes * 8));
    float pts[2 * 96];
    m3e::cookiePoints(lobes, amp, 0.0f, rot, segs, pts);
    fan(d, cx, cy, r, pts, segs, col);
}

void loader(ImDrawList* d, float cx, float cy, float r, ImU32 col) {
    float pts[2 * 48];
    m3e::loaderPoints(m3e::loaderPose(ImGui::GetTime()), 48, pts);
    fan(d, cx, cy, r, pts, 48, col);
}

void scrollbar(ImDrawList* d, float x, float y0, float y1, float viewH, float contentH, float scroll, ImU32 col) {
    if (contentH <= viewH + 1.0f) return;
    const float trackH = y1 - y0;
    const float thumbH = std::max(28.0f, trackH * viewH / contentH);
    const float frac = std::min(1.0f, std::max(0.0f, scroll / (contentH - viewH)));
    const float ty = y0 + (trackH - thumbH) * frac;
    pill(d, x, ty, x + 6.0f, ty + thumbH, col);
}

// ---- gradients, panels, background -------------------------------------------------------------------------------------

static ImU32 lerpColours(ImU32 a, ImU32 b, float t, float alphaMul) {
    t = std::min(1.0f, std::max(0.0f, t));
    auto ch = [&](int shift) { const int x = (int)((a >> shift) & 0xFF), y = (int)((b >> shift) & 0xFF); return (ImU32)(x + (int)((float)(y - x) * t + 0.5f)); };
    const ImU32 al = (ImU32)(255.0f * std::min(1.0f, std::max(0.0f, alphaMul)));
    return (ch(IM_COL32_R_SHIFT) << IM_COL32_R_SHIFT) | (ch(IM_COL32_G_SHIFT) << IM_COL32_G_SHIFT) | (ch(IM_COL32_B_SHIFT) << IM_COL32_B_SHIFT) | (al << IM_COL32_A_SHIFT);
}

ImU32 gradAt(float t, float alphaMul) { return lerpColours(c().gradA, c().gradB, t, alphaMul); }

namespace {
// A rounded rectangle as a fan from its centre with a colour per vertex (the colour is a linear function of position, so Gouraud
// shading is exactly the gradient), plus a one-pixel fringe that fades to nothing: the smooth edge ImGui's own fills have.
// The index count is 9 * N with N a multiple of four, so it is even (see triFilled's note about 4-byte aligned draw commands).
void gradShape(ImDrawList* d, float x0, float y0, float x1, float y1, float r, bool horizontal, float alphaMul, ImU32 ca, ImU32 cb) {
    if (x1 - x0 < 2.0f || y1 - y0 < 2.0f) return;
    r = std::max(0.0f, std::min(r, std::min(x1 - x0, y1 - y0) * 0.5f));
    const int segs = r < 4.0f ? 1 : std::max(3, std::min(10, (int)(r / 3.0f)));   // arc segments per corner
    const int per = segs + 1, n = per * 4;
    float px[44], py[44], nx[44], ny[44];
    // Corners clockwise from the top right on a y-down screen: each is a quarter turn of arc round its own centre.
    static const float kStart[4] = {-1.5707963f, 0.0f, 1.5707963f, 3.1415927f};
    const float ccx[4] = {x1 - r, x1 - r, x0 + r, x0 + r}, ccy[4] = {y0 + r, y1 - r, y1 - r, y0 + r};
    int k = 0;
    for (int corner = 0; corner < 4; corner++)
        for (int i = 0; i < per; i++, k++) {
            const float th = kStart[corner] + 1.5707963f * ((float)i / (float)segs);
            nx[k] = std::cos(th);
            ny[k] = std::sin(th);
            px[k] = ccx[corner] + nx[k] * r;
            py[k] = ccy[corner] + ny[k] * r;
        }
    const float span = horizontal ? (x1 - x0) : (y1 - y0);
    auto colourAt = [&](float x, float y, float a) { return lerpColours(ca, cb, ((horizontal ? x - x0 : y - y0)) / span, alphaMul * a); };
    const ImVec2 uv = d->_Data->TexUvWhitePixel;
    d->PrimReserve(n * 9, 1 + 2 * n);
    const ImDrawIdx base = (ImDrawIdx)d->_VtxCurrentIdx;
    d->PrimWriteVtx(ImVec2((x0 + x1) * 0.5f, (y0 + y1) * 0.5f), uv, colourAt((x0 + x1) * 0.5f, (y0 + y1) * 0.5f, 1.0f));
    for (int i = 0; i < n; i++) d->PrimWriteVtx(ImVec2(px[i], py[i]), uv, colourAt(px[i], py[i], 1.0f));
    for (int i = 0; i < n; i++) {
        const float ox = px[i] + nx[i], oy = py[i] + ny[i];
        d->PrimWriteVtx(ImVec2(ox, oy), uv, colourAt(px[i], py[i], 0.0f));
    }
    for (int i = 0; i < n; i++) {   // the fill
        d->PrimWriteIdx(base);
        d->PrimWriteIdx((ImDrawIdx)(base + 1 + i));
        d->PrimWriteIdx((ImDrawIdx)(base + 1 + (i + 1) % n));
    }
    for (int i = 0; i < n; i++) {   // the fringe: two triangles per edge
        const int j = (i + 1) % n;
        const ImDrawIdx in_i = (ImDrawIdx)(base + 1 + i), in_j = (ImDrawIdx)(base + 1 + j), out_i = (ImDrawIdx)(base + 1 + n + i), out_j = (ImDrawIdx)(base + 1 + n + j);
        d->PrimWriteIdx(in_i); d->PrimWriteIdx(in_j); d->PrimWriteIdx(out_j);
        d->PrimWriteIdx(in_i); d->PrimWriteIdx(out_j); d->PrimWriteIdx(out_i);
    }
}
} // namespace

void gradRoundRect(ImDrawList* d, float x0, float y0, float x1, float y1, float radius, bool horizontal, float alphaMul) {
    if (c().gradA == c().gradB) { roundRect(d, x0, y0, x1, y1, radius, alpha(c().gradA, alphaMul)); return; }   // flat accent: ImGui's own fill
    gradShape(d, x0, y0, x1, y1, radius, horizontal, alphaMul, c().gradA, c().gradB);
}
void gradRoundRectColors(ImDrawList* d, float x0, float y0, float x1, float y1, float radius, ImU32 a, ImU32 b, bool horizontal) {
    if (a == b) { roundRect(d, x0, y0, x1, y1, radius, a); return; }
    gradShape(d, x0, y0, x1, y1, radius, horizontal, 1.0f, a, b);
}
void gradPill(ImDrawList* d, float x0, float y0, float x1, float y1, bool horizontal, float alphaMul) {
    gradRoundRect(d, x0, y0, x1, y1, std::min(x1 - x0, y1 - y0) * 0.5f, horizontal, alphaMul);
}
void gradCircle(ImDrawList* d, float cx, float cy, float r, bool horizontal) {
    gradRoundRect(d, cx - r, cy - r, cx + r, cy + r, r, horizontal, 1.0f);
}
void gradBar(ImDrawList* d, float x0, float y0, float x1, float y1, bool horizontal, float alphaMul) {
    if (x1 <= x0 || y1 <= y0) return;
    const ImU32 a = gradAt(0.0f, alphaMul), b = gradAt(1.0f, alphaMul);
    if (horizontal) d->AddRectFilledMultiColor(ImVec2(x0, y0), ImVec2(x1, y1), a, b, b, a);
    else d->AddRectFilledMultiColor(ImVec2(x0, y0), ImVec2(x1, y1), a, a, b, b);
}

void setBackground(uint64_t tex, int w, int h, int opacityPercent, int panelOpacityPercent) {
    g_bgTex = tex;
    g_bgW = w;
    g_bgH = h;
    g_bgAlpha = (float)std::max(0, std::min(100, opacityPercent)) / 100.0f;
    g_panelAlpha = (float)std::max(20, std::min(100, panelOpacityPercent)) / 100.0f;
}
bool hasBackground() { return g_bgTex != 0; }

void background(ImDrawList* d) {
    d->AddRectFilled(ImVec2(0, 0), ImVec2(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y), c().surface);
    if (!g_bgTex || g_bgW <= 0 || g_bgH <= 0 || g_bgAlpha <= 0.0f) return;
    // "Cover": fill the whole screen, cropping what does not fit (the picture is not stretched).
    const float W = 1280.0f, H = 720.0f;
    const float sa = (float)g_bgW / (float)g_bgH, da = W / H;
    float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
    if (sa > da) { const float vis = da / sa; u0 = (1.0f - vis) * 0.5f; u1 = u0 + vis; }
    else { const float vis = sa / da; v0 = (1.0f - vis) * 0.5f; v1 = v0 + vis; }
    d->AddImage((ImTextureID)g_bgTex, ImVec2(0, 0), ImVec2(W, H), ImVec2(u0, v0), ImVec2(u1, v1), IM_COL32(255, 255, 255, (int)(255.0f * g_bgAlpha)));
}

ImU32 panelFill(ImU32 col) { return g_bgTex ? alpha(col, g_panelAlpha) : col; }

void panel(ImDrawList* d, float x0, float y0, float x1, float y1, ImU32 col, float radius, int corners) {
    const ImU32 fill = panelFill(col);
    if (!c().glass) { d->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), fill); return; }
    d->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), fill, radius, corners);
    d->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), c().light ? IM_COL32(0, 0, 0, 26) : IM_COL32(255, 255, 255, 30), radius, corners, 1.5f);   // the thin light edge of glass
}

// ---- icons -------------------------------------------------------------------------------------------------------

void icon(ImDrawList* d, Icon i, float cx, float cy, float s, ImU32 col) {
    const float h = s * 0.5f, t = std::max(2.0f, s * 0.09f);
    switch (i) {
    case Icon::Hash: {
        d->AddLine(ImVec2(cx - h * 0.25f, cy - h * 0.8f), ImVec2(cx - h * 0.55f, cy + h * 0.8f), col, t);
        d->AddLine(ImVec2(cx + h * 0.55f, cy - h * 0.8f), ImVec2(cx + h * 0.25f, cy + h * 0.8f), col, t);
        d->AddLine(ImVec2(cx - h * 0.8f, cy - h * 0.28f), ImVec2(cx + h * 0.8f, cy - h * 0.28f), col, t);
        d->AddLine(ImVec2(cx - h * 0.8f, cy + h * 0.28f), ImVec2(cx + h * 0.8f, cy + h * 0.28f), col, t);
        break;
    }
    case Icon::Chat: {
        d->AddRectFilled(ImVec2(cx - h * 0.9f, cy - h * 0.7f), ImVec2(cx + h * 0.9f, cy + h * 0.45f), col, h * 0.35f);
        triFilled(d, ImVec2(cx - h * 0.45f, cy + h * 0.3f), ImVec2(cx - h * 0.1f, cy + h * 0.3f), ImVec2(cx - h * 0.6f, cy + h * 0.85f), col);
        break;
    }
    case Icon::Send: {
        triFilled(d, ImVec2(cx - h * 0.85f, cy - h * 0.8f), ImVec2(cx + h * 0.95f, cy), ImVec2(cx - h * 0.85f, cy + h * 0.8f), col);
        triFilled(d, ImVec2(cx - h * 0.85f, cy - h * 0.15f), ImVec2(cx - h * 0.2f, cy), ImVec2(cx - h * 0.85f, cy + h * 0.15f), alpha(c().surface, 0.9f));
        break;
    }
    case Icon::Attach: {
        d->AddRect(ImVec2(cx - h * 0.45f, cy - h * 0.9f), ImVec2(cx + h * 0.45f, cy + h * 0.9f), col, h * 0.45f, 0, t);
        d->AddLine(ImVec2(cx, cy - h * 0.5f), ImVec2(cx, cy + h * 0.5f), col, t);
        break;
    }
    case Icon::Back: {
        d->AddLine(ImVec2(cx + h * 0.8f, cy), ImVec2(cx - h * 0.8f, cy), col, t * 1.2f);
        d->AddLine(ImVec2(cx - h * 0.8f, cy), ImVec2(cx - h * 0.1f, cy - h * 0.7f), col, t * 1.2f);
        d->AddLine(ImVec2(cx - h * 0.8f, cy), ImVec2(cx - h * 0.1f, cy + h * 0.7f), col, t * 1.2f);
        break;
    }
    case Icon::Alert: {
        triFilled(d, ImVec2(cx, cy - h * 0.95f), ImVec2(cx - h, cy + h * 0.8f), ImVec2(cx + h, cy + h * 0.8f), col);
        d->AddRectFilled(ImVec2(cx - t * 0.6f, cy - h * 0.35f), ImVec2(cx + t * 0.6f, cy + h * 0.2f), c().surface, 1.0f);
        d->AddCircleFilled(ImVec2(cx, cy + h * 0.5f), t * 0.7f, c().surface, 10);
        break;
    }
    case Icon::Person: {
        d->AddCircleFilled(ImVec2(cx, cy - h * 0.35f), h * 0.42f, col, 20);
        d->AddRectFilled(ImVec2(cx - h * 0.8f, cy + h * 0.2f), ImVec2(cx + h * 0.8f, cy + h * 0.9f), col, h * 0.45f);
        break;
    }
    case Icon::Menu: {
        for (int k = -1; k <= 1; k++) d->AddRectFilled(ImVec2(cx - h * 0.8f, cy + k * h * 0.55f - t * 0.5f), ImVec2(cx + h * 0.8f, cy + k * h * 0.55f + t * 0.5f), col, t * 0.5f);
        break;
    }
    case Icon::Refresh: {
        d->PathArcTo(ImVec2(cx, cy), h * 0.7f, 0.6f, 5.4f, 24);
        d->PathStroke(col, 0, t * 1.2f);
        triFilled(d, ImVec2(cx + h * 0.95f, cy - h * 0.25f), ImVec2(cx + h * 0.25f, cy - h * 0.35f), ImVec2(cx + h * 0.75f, cy + h * 0.35f), col);
        break;
    }
    case Icon::Key: {
        d->AddCircle(ImVec2(cx - h * 0.45f, cy), h * 0.42f, col, 20, t);
        d->AddLine(ImVec2(cx - h * 0.05f, cy), ImVec2(cx + h * 0.9f, cy), col, t);
        d->AddLine(ImVec2(cx + h * 0.6f, cy), ImVec2(cx + h * 0.6f, cy + h * 0.4f), col, t);
        d->AddLine(ImVec2(cx + h * 0.9f, cy), ImVec2(cx + h * 0.9f, cy + h * 0.3f), col, t);
        break;
    }
    case Icon::Mail: {
        d->AddRect(ImVec2(cx - h * 0.9f, cy - h * 0.6f), ImVec2(cx + h * 0.9f, cy + h * 0.6f), col, h * 0.2f, 0, t);
        d->AddLine(ImVec2(cx - h * 0.85f, cy - h * 0.5f), ImVec2(cx, cy + h * 0.15f), col, t);
        d->AddLine(ImVec2(cx + h * 0.85f, cy - h * 0.5f), ImVec2(cx, cy + h * 0.15f), col, t);
        break;
    }
    case Icon::Check: {
        d->AddLine(ImVec2(cx - h * 0.7f, cy), ImVec2(cx - h * 0.2f, cy + h * 0.55f), col, t * 1.3f);
        d->AddLine(ImVec2(cx - h * 0.2f, cy + h * 0.55f), ImVec2(cx + h * 0.8f, cy - h * 0.6f), col, t * 1.3f);
        break;
    }
    case Icon::Logout: {
        d->AddRect(ImVec2(cx - h * 0.85f, cy - h * 0.8f), ImVec2(cx + h * 0.1f, cy + h * 0.8f), col, h * 0.2f, 0, t);
        d->AddLine(ImVec2(cx - h * 0.2f, cy), ImVec2(cx + h * 0.9f, cy), col, t);
        d->AddLine(ImVec2(cx + h * 0.9f, cy), ImVec2(cx + h * 0.45f, cy - h * 0.4f), col, t);
        d->AddLine(ImVec2(cx + h * 0.9f, cy), ImVec2(cx + h * 0.45f, cy + h * 0.4f), col, t);
        break;
    }
    case Icon::Server: {
        d->AddRectFilled(ImVec2(cx - h * 0.9f, cy - h * 0.8f), ImVec2(cx + h * 0.9f, cy - h * 0.1f), col, h * 0.2f);
        d->AddRectFilled(ImVec2(cx - h * 0.9f, cy + h * 0.1f), ImVec2(cx + h * 0.9f, cy + h * 0.8f), col, h * 0.2f);
        break;
    }
    case Icon::Reply: {
        d->AddLine(ImVec2(cx - h * 0.8f, cy), ImVec2(cx - h * 0.1f, cy - h * 0.65f), col, t);
        d->AddLine(ImVec2(cx - h * 0.8f, cy), ImVec2(cx - h * 0.1f, cy + h * 0.65f), col, t);
        d->AddLine(ImVec2(cx - h * 0.7f, cy), ImVec2(cx + h * 0.8f, cy), col, t);
        break;
    }
    case Icon::Dot:
        d->AddCircleFilled(ImVec2(cx, cy), h * 0.5f, col, 16);
        break;
    case Icon::Smiley: {
        d->AddCircle(ImVec2(cx, cy), h * 0.9f, col, 28, t);
        d->AddCircleFilled(ImVec2(cx - h * 0.32f, cy - h * 0.15f), h * 0.12f, col, 10);
        d->AddCircleFilled(ImVec2(cx + h * 0.32f, cy - h * 0.15f), h * 0.12f, col, 10);
        d->PathArcTo(ImVec2(cx, cy + h * 0.05f), h * 0.45f, 0.25f, 2.9f, 16);
        d->PathStroke(col, 0, t);
        break;
    }
    case Icon::Plus: {
        d->AddLine(ImVec2(cx - h * 0.75f, cy), ImVec2(cx + h * 0.75f, cy), col, t * 1.1f);
        d->AddLine(ImVec2(cx, cy - h * 0.75f), ImVec2(cx, cy + h * 0.75f), col, t * 1.1f);
        break;
    }
    case Icon::Edit: {
        d->AddLine(ImVec2(cx - h * 0.7f, cy + h * 0.7f), ImVec2(cx + h * 0.5f, cy - h * 0.5f), col, t * 1.3f);
        triFilled(d, ImVec2(cx - h * 0.7f, cy + h * 0.7f), ImVec2(cx - h * 0.3f, cy + h * 0.65f), ImVec2(cx - h * 0.65f, cy + h * 0.3f), col);
        d->AddLine(ImVec2(cx + h * 0.5f, cy - h * 0.5f), ImVec2(cx + h * 0.75f, cy - h * 0.25f), col, t * 1.3f);
        break;
    }
    case Icon::Trash: {
        d->AddLine(ImVec2(cx - h * 0.55f, cy - h * 0.55f), ImVec2(cx + h * 0.55f, cy - h * 0.55f), col, t);
        d->AddRect(ImVec2(cx - h * 0.4f, cy - h * 0.45f), ImVec2(cx + h * 0.4f, cy + h * 0.8f), col, h * 0.1f, 0, t);
        d->AddLine(ImVec2(cx - h * 0.2f, cy - h * 0.55f), ImVec2(cx - h * 0.2f, cy - h * 0.75f), col, t);
        d->AddLine(ImVec2(cx + h * 0.2f, cy - h * 0.55f), ImVec2(cx + h * 0.2f, cy - h * 0.75f), col, t);
        d->AddLine(ImVec2(cx - h * 0.2f, cy - h * 0.2f), ImVec2(cx - h * 0.2f, cy + h * 0.55f), col, t * 0.8f);
        d->AddLine(ImVec2(cx + h * 0.2f, cy - h * 0.2f), ImVec2(cx + h * 0.2f, cy + h * 0.55f), col, t * 0.8f);
        break;
    }
    case Icon::Heart: {
        d->AddBezierCubic(ImVec2(cx, cy + h * 0.7f), ImVec2(cx - h * 1.1f, cy - h * 0.1f), ImVec2(cx - h * 0.5f, cy - h * 0.95f), ImVec2(cx, cy - h * 0.35f), col, h * 0.22f);
        d->AddBezierCubic(ImVec2(cx, cy + h * 0.7f), ImVec2(cx + h * 1.1f, cy - h * 0.1f), ImVec2(cx + h * 0.5f, cy - h * 0.95f), ImVec2(cx, cy - h * 0.35f), col, h * 0.22f);
        triFilled(d, ImVec2(cx - h * 0.55f, cy - h * 0.1f), ImVec2(cx + h * 0.55f, cy - h * 0.1f), ImVec2(cx, cy + h * 0.7f), col);
        d->AddCircleFilled(ImVec2(cx - h * 0.42f, cy - h * 0.3f), h * 0.42f, col, 20);
        d->AddCircleFilled(ImVec2(cx + h * 0.42f, cy - h * 0.3f), h * 0.42f, col, 20);
        break;
    }
    case Icon::Mic: {
        d->AddRectFilled(ImVec2(cx - h * 0.3f, cy - h * 0.9f), ImVec2(cx + h * 0.3f, cy + h * 0.2f), col, h * 0.3f);
        d->PathArcTo(ImVec2(cx, cy - h * 0.05f), h * 0.62f, 0.0f, 3.14159f, 18);
        d->PathStroke(col, 0, t);
        d->AddLine(ImVec2(cx, cy + h * 0.55f), ImVec2(cx, cy + h * 0.9f), col, t);
        d->AddLine(ImVec2(cx - h * 0.35f, cy + h * 0.9f), ImVec2(cx + h * 0.35f, cy + h * 0.9f), col, t);
        break;
    }
    case Icon::Headset: {
        d->PathArcTo(ImVec2(cx, cy + h * 0.1f), h * 0.78f, 3.14159f, 6.28318f, 20);
        d->PathStroke(col, 0, t * 1.2f);
        d->AddRectFilled(ImVec2(cx - h * 0.98f, cy + h * 0.05f), ImVec2(cx - h * 0.5f, cy + h * 0.8f), col, h * 0.2f);
        d->AddRectFilled(ImVec2(cx + h * 0.5f, cy + h * 0.05f), ImVec2(cx + h * 0.98f, cy + h * 0.8f), col, h * 0.2f);
        break;
    }
    case Icon::Video: {
        d->AddRectFilled(ImVec2(cx - h * 0.95f, cy - h * 0.55f), ImVec2(cx + h * 0.3f, cy + h * 0.55f), col, h * 0.2f);
        triFilled(d, ImVec2(cx + h * 0.4f, cy), ImVec2(cx + h * 1.0f, cy - h * 0.5f), ImVec2(cx + h * 1.0f, cy + h * 0.5f), col);
        break;
    }
    case Icon::Phone: {   // a handset lying on its back (the "call end" shape); the caller rotates the meaning with colour
        d->AddBezierCubic(ImVec2(cx - h * 0.9f, cy + h * 0.25f), ImVec2(cx - h * 0.55f, cy - h * 0.7f), ImVec2(cx + h * 0.55f, cy - h * 0.7f), ImVec2(cx + h * 0.9f, cy + h * 0.25f), col, h * 0.34f);
        d->AddCircleFilled(ImVec2(cx - h * 0.85f, cy + h * 0.28f), h * 0.3f, col, 14);
        d->AddCircleFilled(ImVec2(cx + h * 0.85f, cy + h * 0.28f), h * 0.3f, col, 14);
        break;
    }
    case Icon::Speaker: {   // a loudspeaker with two sound waves: a voice channel
        d->AddRectFilled(ImVec2(cx - h * 0.95f, cy - h * 0.32f), ImVec2(cx - h * 0.5f, cy + h * 0.32f), col, h * 0.08f);
        triFilled(d, ImVec2(cx - h * 0.55f, cy - h * 0.32f), ImVec2(cx + h * 0.05f, cy - h * 0.78f), ImVec2(cx + h * 0.05f, cy + h * 0.78f), col);
        triFilled(d, ImVec2(cx - h * 0.55f, cy - h * 0.32f), ImVec2(cx - h * 0.55f, cy + h * 0.32f), ImVec2(cx + h * 0.05f, cy + h * 0.78f), col);
        d->PathArcTo(ImVec2(cx + h * 0.05f, cy), h * 0.55f, -0.85f, 0.85f, 10);
        d->PathStroke(col, 0, t);
        d->PathArcTo(ImVec2(cx + h * 0.05f, cy), h * 0.95f, -0.85f, 0.85f, 12);
        d->PathStroke(col, 0, t);
        break;
    }
    case Icon::Gear: {
        d->AddCircle(ImVec2(cx, cy), h * 0.52f, col, 20, t * 1.3f);
        for (int k = 0; k < 8; k++) {
            const float a = (float)k * 0.785398f;
            d->AddLine(ImVec2(cx + std::cos(a) * h * 0.72f, cy + std::sin(a) * h * 0.72f), ImVec2(cx + std::cos(a) * h * 1.0f, cy + std::sin(a) * h * 1.0f), col, t * 1.7f);
        }
        break;
    }
    case Icon::Monitor: {
        d->AddRect(ImVec2(cx - h * 0.95f, cy - h * 0.72f), ImVec2(cx + h * 0.95f, cy + h * 0.42f), col, h * 0.14f, 0, t);
        d->AddLine(ImVec2(cx, cy + h * 0.42f), ImVec2(cx, cy + h * 0.8f), col, t);
        d->AddLine(ImVec2(cx - h * 0.45f, cy + h * 0.82f), ImVec2(cx + h * 0.45f, cy + h * 0.82f), col, t);
        break;
    }
    case Icon::Tv: {
        d->AddRect(ImVec2(cx - h * 0.95f, cy - h * 0.55f), ImVec2(cx + h * 0.95f, cy + h * 0.7f), col, h * 0.16f, 0, t);
        d->AddLine(ImVec2(cx - h * 0.3f, cy - h * 0.55f), ImVec2(cx - h * 0.7f, cy - h * 0.95f), col, t);
        d->AddLine(ImVec2(cx + h * 0.3f, cy - h * 0.55f), ImVec2(cx + h * 0.7f, cy - h * 0.95f), col, t);
        break;
    }
    case Icon::Sliders: {
        const float ys[3] = {-0.6f, 0.0f, 0.6f}, ks[3] = {-0.35f, 0.4f, -0.05f};
        for (int k = 0; k < 3; k++) {
            d->AddLine(ImVec2(cx - h * 0.9f, cy + h * ys[k]), ImVec2(cx + h * 0.9f, cy + h * ys[k]), col, t);
            d->AddCircleFilled(ImVec2(cx + h * ks[k], cy + h * ys[k]), h * 0.24f, col, 12);
        }
        break;
    }
    case Icon::Signal: {   // four rising bars: the connection indicator
        for (int k = 0; k < 4; k++) {
            const float x0 = cx - h * 0.9f + (float)k * h * 0.5f, top = cy + h * 0.8f - h * (0.45f + 0.35f * (float)k);
            d->AddRectFilled(ImVec2(x0, top), ImVec2(x0 + h * 0.3f, cy + h * 0.8f), col, h * 0.06f);
        }
        break;
    }
    case Icon::Chevron: {
        d->AddLine(ImVec2(cx - h * 0.55f, cy - h * 0.25f), ImVec2(cx, cy + h * 0.3f), col, t * 1.2f);
        d->AddLine(ImVec2(cx, cy + h * 0.3f), ImVec2(cx + h * 0.55f, cy - h * 0.25f), col, t * 1.2f);
        break;
    }
    case Icon::Gamepad: {
        d->AddRect(ImVec2(cx - h * 0.98f, cy - h * 0.55f), ImVec2(cx + h * 0.98f, cy + h * 0.55f), col, h * 0.5f, 0, t);
        d->AddLine(ImVec2(cx - h * 0.62f, cy), ImVec2(cx - h * 0.18f, cy), col, t);
        d->AddLine(ImVec2(cx - h * 0.4f, cy - h * 0.22f), ImVec2(cx - h * 0.4f, cy + h * 0.22f), col, t);
        d->AddCircleFilled(ImVec2(cx + h * 0.3f, cy + h * 0.12f), h * 0.12f, col, 8);
        d->AddCircleFilled(ImVec2(cx + h * 0.6f, cy - h * 0.1f), h * 0.12f, col, 8);
        break;
    }
    case Icon::Expand: {   // four corner brackets: open full screen
        const float a = h * 0.85f, b = h * 0.35f;
        for (int sx = -1; sx <= 1; sx += 2)
            for (int sy = -1; sy <= 1; sy += 2) {
                d->AddLine(ImVec2(cx + sx * a, cy + sy * a), ImVec2(cx + sx * a, cy + sy * (a - b * 1.4f)), col, t * 1.2f);
                d->AddLine(ImVec2(cx + sx * a, cy + sy * a), ImVec2(cx + sx * (a - b * 1.4f), cy + sy * a), col, t * 1.2f);
            }
        break;
    }
    case Icon::Grid: {   // 2 x 2 tiles
        for (int gx = 0; gx < 2; gx++)
            for (int gy = 0; gy < 2; gy++) {
                const float x = cx + (gx ? h * 0.1f : -h * 0.85f), y = cy + (gy ? h * 0.1f : -h * 0.85f);
                d->AddRectFilled(ImVec2(x, y), ImVec2(x + h * 0.75f, y + h * 0.75f), col, h * 0.16f);
            }
        break;
    }
    case Icon::Spotlight: {   // one big tile with a strip of small ones under it: "focus on one"
        d->AddRectFilled(ImVec2(cx - h * 0.9f, cy - h * 0.8f), ImVec2(cx + h * 0.9f, cy + h * 0.25f), col, h * 0.16f);
        for (int k = 0; k < 3; k++) d->AddRectFilled(ImVec2(cx - h * 0.9f + k * h * 0.64f, cy + h * 0.5f), ImVec2(cx - h * 0.9f + k * h * 0.64f + h * 0.5f, cy + h * 0.85f), col, h * 0.1f);
        break;
    }
    case Icon::Palette: {   // a painter's palette: a blob with dabs of colour
        d->AddCircleFilled(ImVec2(cx, cy), h * 0.92f, col, 28);
        const float dx[4] = {-0.45f, -0.05f, 0.4f, 0.55f}, dy[4] = {-0.1f, -0.55f, -0.4f, 0.1f};
        for (int k = 0; k < 4; k++) d->AddCircleFilled(ImVec2(cx + h * dx[k], cy + h * dy[k]), h * 0.17f, c().surface, 10);
        d->AddCircleFilled(ImVec2(cx + h * 0.35f, cy + h * 0.6f), h * 0.24f, c().surface, 12);
        break;
    }
    case Icon::DoubleCheck: {   // "mark as read"
        d->AddLine(ImVec2(cx - h * 0.95f, cy), ImVec2(cx - h * 0.5f, cy + h * 0.5f), col, t * 1.3f);
        d->AddLine(ImVec2(cx - h * 0.5f, cy + h * 0.5f), ImVec2(cx + h * 0.3f, cy - h * 0.55f), col, t * 1.3f);
        d->AddLine(ImVec2(cx - h * 0.15f, cy + h * 0.3f), ImVec2(cx + h * 0.05f, cy + h * 0.5f), col, t * 1.3f);
        d->AddLine(ImVec2(cx + h * 0.05f, cy + h * 0.5f), ImVec2(cx + h * 0.95f, cy - h * 0.55f), col, t * 1.3f);
        break;
    }
    case Icon::Jump: {   // an arrow pointing up at a bar: "jump to the first unread"
        d->AddLine(ImVec2(cx - h * 0.7f, cy - h * 0.75f), ImVec2(cx + h * 0.7f, cy - h * 0.75f), col, t * 1.3f);
        d->AddLine(ImVec2(cx, cy + h * 0.8f), ImVec2(cx, cy - h * 0.4f), col, t * 1.3f);
        d->AddLine(ImVec2(cx - h * 0.55f, cy + h * 0.05f), ImVec2(cx, cy - h * 0.5f), col, t * 1.3f);
        d->AddLine(ImVec2(cx + h * 0.55f, cy + h * 0.05f), ImVec2(cx, cy - h * 0.5f), col, t * 1.3f);
        break;
    }
    case Icon::Close: {
        d->AddLine(ImVec2(cx - h * 0.6f, cy - h * 0.6f), ImVec2(cx + h * 0.6f, cy + h * 0.6f), col, t * 1.3f);
        d->AddLine(ImVec2(cx - h * 0.6f, cy + h * 0.6f), ImVec2(cx + h * 0.6f, cy - h * 0.6f), col, t * 1.3f);
        break;
    }
    case Icon::Image: {
        d->AddRect(ImVec2(cx - h * 0.9f, cy - h * 0.75f), ImVec2(cx + h * 0.9f, cy + h * 0.75f), col, h * 0.2f, 0, t);
        d->AddCircleFilled(ImVec2(cx + h * 0.4f, cy - h * 0.3f), h * 0.18f, col, 12);
        triFilled(d, ImVec2(cx - h * 0.75f, cy + h * 0.6f), ImVec2(cx - h * 0.15f, cy - h * 0.1f), ImVec2(cx + h * 0.45f, cy + h * 0.6f), col);
        break;
    }
    }
}

// ---- Discord bits ------------------------------------------------------------------------------------------------

void avatar(ImDrawList* d, float cx, float cy, float r, const std::string& id, const std::string& name, bool selected) {
    const m3e::Rgb8 base = hueColor(id.empty() ? name : id);
    const m3e::Hsl hsl = m3e::toHsl(base);
    const ImU32 fill = rgb(m3e::fromHsl(hsl.h, 0.45f, 0.30f));
    const ImU32 ink = rgb(m3e::fromHsl(hsl.h, 0.7f, 0.88f));
    if (selected) cookie(d, cx, cy, r * 1.04f, 9, 0.07f, 0.0f, fill); // the selected one becomes a cookie, as in Ufin's profile picker
    else d->AddCircleFilled(ImVec2(cx, cy), r, fill, 40);
    std::string initial = "?";
    for (size_t i = 0; i < name.size(); i++) {
        const unsigned char ch = (unsigned char)name[i];
        if (ch == '#' || ch == '@' || ch == ' ') continue;
        size_t n = emojitext::clusterLen(name, i);   // a name that starts with an emoji: the whole emoji is the initial
        if (n == 0) n = ch < 0x80 ? 1 : ch < 0xE0 ? 2 : ch < 0xF0 ? 3 : 4;
        initial = name.substr(i, n);
        if (n == 1) initial[0] = (char)toupper(ch);
        break;
    }
    const float sz = r * 1.05f;
    const ImVec2 ts = textSize(sz, initial);
    drawPlain(d, sz, cx - ts.x * 0.5f, cy - ts.y * 0.5f, ink, initial);
}

ImU32 nameColor(const std::string& id) {
    const m3e::Hsl hsl = m3e::toHsl(hueColor(id));
    return rgb(m3e::fromHsl(hsl.h, 0.62f, 0.76f));
}

float hintChip(ImDrawList* d, float x, float y, const std::string& key, const std::string& label) {
    const float h = 34.0f;
    const ImVec2 ks = textSize(XS, key), ls = textSize(XS, label);
    const float kw = std::max(h, ks.x + 20.0f);
    roundRect(d, x, y, x + kw, y + h, h * 0.5f, c().surfaceHighest);
    d->AddText(ImGui::GetFont(), XS, ImVec2(x + (kw - ks.x) * 0.5f, y + (h - ks.y) * 0.5f), c().onSurface, key.c_str());
    d->AddText(ImGui::GetFont(), XS, ImVec2(x + kw + 10.0f, y + (h - ls.y) * 0.5f), c().onSurfaceVariant, label.c_str());
    return kw + 10.0f + ls.x + 26.0f;
}

} // namespace dsn
} // namespace ui
