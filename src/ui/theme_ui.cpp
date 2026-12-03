// Settings > Appearance: Dark / OLED black / Light, ten gradient presets or two custom accent colours (with a picker), a background
// picture and how much of it shows, glass panels, and every interface colour. Also the colour picker, and the code that hands the saved
// look to dsn each frame. Everything is remembered (settings.json, see app/settings.cpp) and applies at once.
//
// Controls: up / down choose a row, left / right change it (presets, mode, picture, sliders), A opens a colour or flips a switch.
// Touch: tap a row or a swatch, drag a slider, drag the list to scroll.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app_ui.h"
#include "dsn.h"
#include "layout.h"
#include "settings_model.h"
#include "../platform/input_map.h"

namespace ui {

using namespace layout;
namespace D = dsn;

namespace {

ImDrawList* dl() { return ImGui::GetBackgroundDrawList(); }
float textTop(float size, float cy) { return cy - size * 0.5f - 1.0f; }

theme::Rgb8 u32rgb(ImU32 c) { return {(uint8_t)((c >> IM_COL32_R_SHIFT) & 0xFF), (uint8_t)((c >> IM_COL32_G_SHIFT) & 0xFF), (uint8_t)((c >> IM_COL32_B_SHIFT) & 0xFF)}; }

// The rows, top to bottom.
enum Row { RowMode = 0, RowPresets, RowAccent, RowAccent2, RowGradient, RowGlass, RowBackground, RowBgOpacity, RowPanelOpacity, RowColors /* + kRoleCount rows */,
           RowResetColors = RowColors + theme::kRoleCount, RowResetAll, RowCount };

float rowHeight(int row) {
    switch (row) {
    case RowMode: return 92.0f;
    case RowPresets: return 168.0f;
    case RowBgOpacity: case RowPanelOpacity: return 100.0f;
    case RowAccent: case RowAccent2: case RowGradient: case RowGlass: case RowBackground: return 80.0f;
    case RowResetColors: case RowResetAll: return 62.0f;
    default: return 66.0f;   // one interface colour
    }
}

// The colour a role is showing right now (the user's, or the one the look derived).
theme::Rgb8 roleColour(const theme::Prefs& p, int role) {
    if (p.custom[role]) return p.color[role];
    const D::Colors& c = D::c();
    switch (role) {
    case theme::R_Background: return u32rgb(c.surface);
    case theme::R_Rail: return u32rgb(c.rail);
    case theme::R_Sidebar: return u32rgb(c.sidebar);
    case theme::R_Chat: return u32rgb(c.chat);
    case theme::R_Raised: return u32rgb(c.surfaceHigh);
    case theme::R_Text: return u32rgb(c.onSurface);
    case theme::R_Muted: return u32rgb(c.onSurfaceVariant);
    case theme::R_Online: return u32rgb(c.online);
    default: return u32rgb(c.error);
    }
}

} // namespace

int AppUi::appearanceRowCount() const { return RowCount; }

// ---- from the Host into dsn, and back ------------------------------------------------------------------------------------------

void AppUi::applyTheme() {
    if (!themeLoaded_ || host_.themePrefs() != themeSeen_) {
        theme_ = host_.themePrefs();
        theme_.sanitize();
        themeSeen_ = host_.themePrefs();
        themeLoaded_ = true;
        D::setTheme(theme_);
    }
    int w = 0, h = 0;
    const uint64_t tex = theme_.background.empty() ? 0 : host_.backgroundTexture(theme_.background, w, h);
    D::setBackground(tex, w, h, theme_.bgOpacity, theme_.panelOpacity);
}

void AppUi::saveTheme() {
    theme_.sanitize();
    host_.setThemePrefs(theme_);
    themeSeen_ = host_.themePrefs();
    D::setTheme(theme_);
}

// ---- the page ---------------------------------------------------------------------------------------------------------------------

void AppUi::activateAppRow(int row, int dir) {
    switch (row) {
    case RowMode:
        theme_.mode = (theme_.mode + (dir < 0 ? theme::kModeCount - 1 : 1)) % theme::kModeCount;
        saveTheme();
        break;
    case RowPresets: {
        int p = theme_.preset;
        if (dir == 0) p = p < 0 ? 0 : p;                       // A: apply the one the cursor is on (custom: start from the first)
        else p = p < 0 ? (dir > 0 ? 0 : theme::kPresetCount - 1) : std::max(0, std::min(theme::kPresetCount - 1, p + dir));
        theme_.applyPreset(p);
        saveTheme();
        break;
    }
    case RowAccent: if (dir == 0) openColorPicker(kPickAccent); break;
    case RowAccent2: if (dir == 0) openColorPicker(kPickAccent2); break;
    case RowGradient: theme_.gradient = !theme_.gradient; saveTheme(); break;
    case RowGlass: theme_.glass = !theme_.glass; saveTheme(); break;
    case RowBackground: {
        bgFiles_ = host_.backgroundFiles();
        std::vector<std::string> opts{std::string()};
        opts.insert(opts.end(), bgFiles_.begin(), bgFiles_.end());
        size_t cur = 0;
        for (size_t i = 0; i < opts.size(); i++) if (opts[i] == theme_.background) cur = i;
        if (opts.size() == 1) { toast_ = "Put pictures in sd:/wiiu/apps/DiiscordU/backgrounds/"; toastLeft_ = 4.0f; break; }
        cur = (cur + (dir < 0 ? opts.size() - 1 : 1)) % opts.size();
        theme_.background = opts[cur];
        saveTheme();
        break;
    }
    case RowBgOpacity: if (dir) stepSlider(SID_BgOpacity, dir); break;
    case RowPanelOpacity: if (dir) stepSlider(SID_PanelOpacity, dir); break;
    case RowResetColors: if (dir == 0) { theme_.resetColors(); saveTheme(); toast_ = "Interface colours reset"; toastLeft_ = 2.0f; } break;
    case RowResetAll:
        if (dir == 0) { theme_ = theme::Prefs(); saveTheme(); toast_ = "Appearance reset"; toastLeft_ = 2.0f; }
        break;
    default:
        if (row >= RowColors && row < RowColors + theme::kRoleCount && dir == 0) openColorPicker(row - RowColors);
        break;
    }
}

void AppUi::updateAppearance(const input::State& in, float dt) {
    (void)dt;
    const uint32_t t = in.trigger;
    const uint32_t kUp = pad::UP | pad::STICK_L_UP, kDown = pad::DOWN | pad::STICK_L_DOWN, kLeft = pad::LEFT | pad::STICK_L_LEFT, kRight = pad::RIGHT | pad::STICK_L_RIGHT;
    appSel_ = std::max(0, std::min(RowCount - 1, appSel_));
    if (t & kUp) appSel_ = std::max(0, appSel_ - 1);
    if (t & kDown) appSel_ = std::min(RowCount - 1, appSel_ + 1);
    if (t & kLeft) activateAppRow(appSel_, -1);
    if (t & kRight) activateAppRow(appSel_, +1);
    if (t & pad::A) activateAppRow(appSel_, 0);
}

namespace {
void switchControl(ImDrawList* d, float xRight, float cy, bool on) {
    const float w = 68.0f, h = 38.0f, x0 = xRight - w;
    if (on) D::gradPill(d, x0, cy - h * 0.5f, xRight, cy + h * 0.5f, true);
    else {
        D::pill(d, x0, cy - h * 0.5f, xRight, cy + h * 0.5f, D::c().surfaceHighest);
        D::roundRectOutline(d, x0, cy - h * 0.5f, xRight, cy + h * 0.5f, h * 0.5f, D::c().outline, 2.0f);
    }
    d->AddCircleFilled(ImVec2(on ? xRight - h * 0.5f : x0 + h * 0.5f, cy), on ? 14.0f : 10.0f, on ? D::c().onGrad : D::c().outline, 20);
}

void sliderControl(ImDrawList* d, float x0, float x1, float cy, float fraction, bool focus) {
    fraction = std::max(0.0f, std::min(1.0f, fraction));
    D::pill(d, x0, cy - 6.0f, x1, cy + 6.0f, D::c().surfaceHighest);
    if (fraction > 0.01f) D::gradPill(d, x0, cy - 6.0f, x0 + (x1 - x0) * fraction, cy + 6.0f, true);
    const float kx = x0 + (x1 - x0) * fraction;
    d->AddCircleFilled(ImVec2(kx, cy), focus ? 17.0f : 14.0f, D::gradAt(fraction), 24);
    if (focus) d->AddCircle(ImVec2(kx, cy), 22.0f, D::alpha(D::c().primary, 0.45f), 24, 3.0f);
}

// A round colour dot with a thin ring so a dark dot shows on a dark card.
void dot(ImDrawList* d, float cx, float cy, float r, theme::Rgb8 c) {
    d->AddCircleFilled(ImVec2(cx, cy), r, IM_COL32(c.r, c.g, c.b, 255), 28);
    d->AddCircle(ImVec2(cx, cy), r, D::alpha(D::c().outline, 0.9f), 28, 2.0f);
}
} // namespace

void AppUi::drawAppearance(float cx0, float cx1, float top, float bottom) {
    ImDrawList* d = dl();
    appSel_ = std::max(0, std::min(RowCount - 1, appSel_));
    const float gap = 12.0f;
    float total = 0.0f, selTop = 0.0f, selBottom = 0.0f;
    for (int r = 0; r < RowCount; r++) {
        if (r == appSel_) { selTop = total; selBottom = total + rowHeight(r); }
        total += rowHeight(r) + gap + (r == RowColors ? 34.0f : 0.0f);
        if (r == appSel_ && r == RowColors) selTop += 34.0f;
    }
    const float viewH = bottom - top;
    if (selTop < appScroll_) appScroll_ = selTop - 8.0f;
    else if (selBottom > appScroll_ + viewH) appScroll_ = selBottom - viewH + 8.0f;
    appScroll_ = std::max(0.0f, std::min(std::max(0.0f, total - viewH), appScroll_));

    d->PushClipRect(ImVec2(cx0 - 6.0f, top), ImVec2(cx1 + 6.0f, bottom), true);
    float y = top - appScroll_;
    for (int r = 0; r < RowCount; r++) {
        if (r == RowColors) {   // a heading above the interface colours
            D::text(d, D::XS, cx0 + 8.0f, y + 6.0f, D::c().onSurfaceVariant, "INTERFACE COLOURS  (A to change, reset puts back the default)", 0.0f, true);
            y += 34.0f;
        }
        const float h = rowHeight(r), y0 = y, y1 = y + h;
        y += h + gap;
        if (y1 < top || y0 > bottom) continue;
        const bool focus = r == appSel_;
        const float cy = (y0 + y1) * 0.5f;
        D::roundRect(d, cx0, y0, cx1, y1, 24.0f, D::c().surfaceLow);
        if (focus) D::roundRectOutline(d, cx0 - 2.0f, y0 - 2.0f, cx1 + 2.0f, y1 + 2.0f, 26.0f, D::c().primary, 3.0f);
        auto label = [&](const char* title, const std::string& hint, float yy) {
            D::text(d, D::S, cx0 + 28.0f, yy, D::c().onSurface, title, 0.0f, true);
            if (!hint.empty()) D::text(d, D::XS, cx0 + 28.0f, yy + 30.0f, D::c().onSurfaceVariant, D::fit(D::XS, hint, cx1 - cx0 - 330.0f));
        };

        if (r == RowMode) {
            label("Theme", "True black suits OLED.", y0 + 14.0f);
            const float cw = 150.0f, g = 10.0f;
            float x = cx1 - 24.0f - (cw * 3.0f + g * 2.0f);
            for (int m = 0; m < theme::kModeCount; m++, x += cw + g) {
                const bool sel = theme_.mode == m;
                if (sel) D::gradPill(d, x, cy - 24.0f, x + cw, cy + 24.0f, true);
                else D::pill(d, x, cy - 24.0f, x + cw, cy + 24.0f, D::c().surfaceHighest);
                D::textCentered(d, D::XS, x + cw * 0.5f, textTop(D::XS, cy), sel ? D::c().onGrad : D::c().onSurface, theme::modeLabel(m));
                hit(x, cy - 28.0f, x + cw, cy + 28.0f, HitSegment, (RowMode << 8) | m);
            }
        } else if (r == RowPresets) {
            const std::string cur = theme_.preset >= 0 ? theme::preset(theme_.preset).name : "Custom";
            label("Accent gradient", "Now: " + cur + ". Or make your own below.", y0 + 14.0f);
            const float sw = 58.0f, g = 14.0f, total2 = sw * theme::kPresetCount + g * (theme::kPresetCount - 1);
            float x = cx0 + ((cx1 - cx0) - total2) * 0.5f;
            const float sy = y1 - 52.0f;
            for (int p = 0; p < theme::kPresetCount; p++, x += sw + g) {
                const theme::Preset& pr = theme::preset(p);
                const ImU32 a = IM_COL32(pr.a.r, pr.a.g, pr.a.b, 255), b = IM_COL32(pr.b.r, pr.b.g, pr.b.b, 255);
                D::gradRoundRectColors(d, x, sy - sw * 0.5f, x + sw, sy + sw * 0.5f, sw * 0.5f, a, b, false);   // top to bottom reads best on a round swatch
                if (theme_.preset == p) {
                    D::roundRectOutline(d, x - 5.0f, sy - sw * 0.5f - 5.0f, x + sw + 5.0f, sy + sw * 0.5f + 5.0f, sw * 0.5f + 5.0f, D::c().onSurface, 3.0f);
                    D::icon(d, D::Icon::Check, x + sw * 0.5f, sy, 24.0f, theme::onColour(m3e::mix(pr.a, pr.b, 0.5f)).r > 128 ? IM_COL32(255, 255, 255, 255) : IM_COL32(20, 22, 26, 255));
                }
                hit(x - 4.0f, sy - sw * 0.5f - 4.0f, x + sw + 4.0f, sy + sw * 0.5f + 4.0f, HitPreset, p);
            }
        } else if (r == RowAccent || r == RowAccent2) {
            const bool first = r == RowAccent;
            label(first ? "Accent colour" : "Gradient end colour", first ? "Buttons, highlights and the start of the gradient." : "Where the gradient ends. Needs \"Use the gradient\" on.", y0 + 14.0f);
            const theme::Rgb8 c = first ? theme_.accent : theme_.accent2;
            const std::string hex = theme::toHex(c);
            const float tw = D::textSize(D::S, hex).x;
            D::textRight(d, D::S, cx1 - 28.0f - 56.0f, textTop(D::S, cy), D::c().onSurface, hex);
            dot(d, cx1 - 28.0f - 22.0f, cy, 22.0f, c);
            (void)tw;
            hit(cx0, y0, cx1, y1, HitAppRow, r);
        } else if (r == RowGradient || r == RowGlass) {
            if (r == RowGradient) label("Use the gradient", "Off: the accent colour alone, flat.", y0 + 14.0f);
            else label("Glass panels", "The rail, channels and chat float as rounded cards with a light edge.", y0 + 14.0f);
            switchControl(d, cx1 - 28.0f, cy, r == RowGradient ? theme_.gradient : theme_.glass);
            hit(cx0, y0, cx1, y1, HitAppRow, r);
        } else if (r == RowBackground) {
            label("Background picture", "Pictures from sd:/wiiu/apps/DiiscordU/backgrounds/ (png, jpg, bmp).", y0 + 14.0f);
            const std::string name = theme_.background.empty() ? "None" : D::fit(D::S, theme_.background, 260.0f);
            const float bx1 = cx1 - 24.0f, bx0 = bx1 - 360.0f;
            D::pill(d, bx0, cy - 26.0f, bx1, cy + 26.0f, D::c().surfaceHighest);
            D::textCentered(d, D::XS, (bx0 + bx1) * 0.5f, textTop(D::XS, cy), D::c().onSurface, name);
            D::text(d, D::XS, bx0 + 20.0f, textTop(D::XS, cy), D::c().primary, "<");
            D::text(d, D::XS, bx1 - 30.0f, textTop(D::XS, cy), D::c().primary, ">");
            hit(bx0, cy - 30.0f, bx0 + 80.0f, cy + 30.0f, HitAppRow, r, "L");
            hit(bx1 - 80.0f, cy - 30.0f, bx1, cy + 30.0f, HitAppRow, r, "R");
            hit(bx0 + 80.0f, cy - 30.0f, bx1 - 80.0f, cy + 30.0f, HitAppRow, r, "R");
        } else if (r == RowBgOpacity || r == RowPanelOpacity) {
            const bool bg = r == RowBgOpacity;
            label(bg ? "Picture opacity" : "Panel opacity", bg ? "How strongly the picture shows." : "How solid the panels are over a picture: lower lets more of it through.", y0 + 12.0f);
            const int v = bg ? theme_.bgOpacity : theme_.panelOpacity;
            const float sx0 = cx0 + 28.0f, sx1 = cx1 - 120.0f, sy = y1 - 26.0f;
            sliderControl(d, sx0, sx1, sy, (float)v / 100.0f, focus);
            D::text(d, D::S, sx1 + 28.0f, textTop(D::S, sy), D::c().onSurface, std::to_string(v) + "%", 0.0f, true);
            hit(sx0 - 20.0f, sy - 28.0f, sx1 + 20.0f, sy + 28.0f, HitSlider, bg ? SID_BgOpacity : SID_PanelOpacity, "", sx0, sx1);
        } else if (r >= RowColors && r < RowColors + theme::kRoleCount) {
            const int role = r - RowColors;
            D::text(d, D::S, cx0 + 28.0f, y0 + 9.0f, D::c().onSurface, theme::roleLabel(role), 0.0f, true);
            D::text(d, D::XS, cx0 + 28.0f, y0 + 38.0f, D::c().onSurfaceVariant, D::fit(D::XS, theme::roleHint(role), cx1 - cx0 - 330.0f));
            const theme::Rgb8 c = roleColour(theme_, role);
            D::textRight(d, D::XS, cx1 - 28.0f - 56.0f, textTop(D::XS, cy), theme_.custom[role] ? D::c().primary : D::c().outline, theme_.custom[role] ? theme::toHex(c) : std::string("Default"));
            dot(d, cx1 - 28.0f - 22.0f, cy, 20.0f, c);
            hit(cx0, y0, cx1, y1, HitAppRow, r);
        } else {   // the two buttons at the end
            const bool all = r == RowResetAll;
            D::text(d, D::S, cx0 + 28.0f, textTop(D::S, cy), D::c().primary, all ? "Reset all appearance settings" : "Reset interface colours", 0.0f, true);
            hit(cx0, y0, cx1, y1, HitAppRow, r);
        }
    }
    d->PopClipRect();
    D::scrollbar(d, cx1 + 14.0f, top, bottom, viewH, total, appScroll_, D::alpha(D::c().outline, 0.6f));
}

// ---- the colour picker ------------------------------------------------------------------------------------------------------

void AppUi::openColorPicker(int target) {
    colorTarget_ = target;
    colorOpen_ = true;
    colorSel_ = 0;
    const theme::Rgb8 c = target == kPickAccent ? theme_.accent : target == kPickAccent2 ? theme_.accent2 : roleColour(theme_, target);
    const theme::Hsv hv = theme::toHsv(c);
    pickH_ = hv.h;
    pickS_ = hv.s;
    pickV_ = hv.v;
}

// The three sliders' values become the colour being edited, at once.
void AppUi::colorApply() {
    const theme::Rgb8 c = theme::fromHsv(pickH_, pickS_, pickV_);
    if (colorTarget_ == kPickAccent) theme_.setAccent(c, false);
    else if (colorTarget_ == kPickAccent2) theme_.setAccent2(c);
    else if (colorTarget_ >= 0 && colorTarget_ < theme::kRoleCount) { theme_.custom[colorTarget_] = true; theme_.color[colorTarget_] = c; }
    saveTheme();
}

void AppUi::updateColorPicker(const input::State& in, float dt) {
    (void)dt;
    const uint32_t t = in.trigger;
    const uint32_t kUp = pad::UP | pad::STICK_L_UP, kDown = pad::DOWN | pad::STICK_L_DOWN, kLeft = pad::LEFT | pad::STICK_L_LEFT, kRight = pad::RIGHT | pad::STICK_L_RIGHT;
    const bool hasAuto = colorTarget_ == kPickAccent2;
    // 0 hue, 1 saturation, 2 brightness, 3 hex, 4 (auto), 5 reset, 6 done
    const int count = hasAuto ? 7 : 6;
    auto slot = [&](int i) { return hasAuto || i < 4 ? i : i + 1; };   // without Auto the list skips slot 4
    if (t & (pad::B | pad::PLUS)) { colorOpen_ = false; return; }
    if (t & kUp) colorSel_ = std::max(0, colorSel_ - 1);
    if (t & kDown) colorSel_ = std::min(count - 1, colorSel_ + 1);
    const int s = slot(std::max(0, std::min(count - 1, colorSel_)));
    if (s <= 2) {
        const int id = s == 0 ? SID_PickH : s == 1 ? SID_PickS : SID_PickV;
        if (t & kLeft) stepSlider(id, -1);
        if (t & kRight) stepSlider(id, +1);
    }
    if (t & pad::A) {
        if (s == 3) { Hit h{}; h.kind = HitPickHex; onHit(h); }
        else if (s == 4) { Hit h{}; h.kind = HitPickAuto; onHit(h); }
        else if (s == 5) { Hit h{}; h.kind = HitPickReset; onHit(h); }
        else if (s == 6 || s == 5 + 1) colorOpen_ = false;
    }
}

void AppUi::drawColorPicker() {
    ImDrawList* d = dl();
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), D::c().scrim);
    hit(0, 0, W, H, HitNone);
    const float px0 = 250.0f, px1 = W - 250.0f, py0 = 60.0f, py1 = H - 60.0f;
    D::roundRect(d, px0, py0, px1, py1, 34.0f, D::c().surfaceContainer);
    D::roundRectOutline(d, px0, py0, px1, py1, 34.0f, D::alpha(D::c().outline, 0.6f), 2.0f);
    const char* title = colorTarget_ == kPickAccent ? "Accent colour" : colorTarget_ == kPickAccent2 ? "Gradient end colour" : theme::roleLabel(colorTarget_);
    D::text(d, D::L, px0 + 36.0f, py0 + 22.0f, D::c().onSurface, title, 0.0f, true);

    const theme::Rgb8 cur = theme::fromHsv(pickH_, pickS_, pickV_);
    // preview and hex
    const float prY = py0 + 80.0f;
    D::roundRect(d, px0 + 36.0f, prY, px1 - 36.0f, prY + 64.0f, 22.0f, IM_COL32(cur.r, cur.g, cur.b, 255));
    D::roundRectOutline(d, px0 + 36.0f, prY, px1 - 36.0f, prY + 64.0f, 22.0f, D::alpha(D::c().outline, 0.8f), 2.0f);
    const ImU32 ink = theme::onColour(cur).r > 128 ? IM_COL32(255, 255, 255, 255) : IM_COL32(20, 22, 26, 255);
    D::textCentered(d, D::M, (px0 + px1) * 0.5f, textTop(D::M, prY + 32.0f), ink, theme::toHex(cur));
    hit(px0 + 36.0f, prY, px1 - 36.0f, prY + 64.0f, HitPickHex);

    const bool hasAuto = colorTarget_ == kPickAccent2;
    auto slot = [&](int i) { return hasAuto || i < 4 ? i : i + 1; };
    const int count = hasAuto ? 7 : 6;
    const int sel = slot(std::max(0, std::min(count - 1, colorSel_)));

    // three sliders: hue is a rainbow, saturation runs from grey to the colour, brightness from black to it
    const char* names[3] = {"Hue", "Saturation", "Brightness"};
    const int ids[3] = {SID_PickH, SID_PickS, SID_PickV};
    const float sx0 = px0 + 190.0f, sx1 = px1 - 100.0f;
    for (int i = 0; i < 3; i++) {
        const float cy = prY + 64.0f + 52.0f + (float)i * 62.0f;
        D::text(d, D::XS, px0 + 36.0f, textTop(D::XS, cy), sel == i ? D::c().primary : D::c().onSurfaceVariant, names[i], 0.0f, true);
        const int segs = i == 0 ? 12 : 1;
        for (int sgi = 0; sgi < segs; sgi++) {
            const float f0 = (float)sgi / (float)segs, f1 = (float)(sgi + 1) / (float)segs;
            auto col = [&](float f) {
                const theme::Rgb8 c = i == 0 ? theme::fromHsv(f, 1.0f, 1.0f) : i == 1 ? theme::fromHsv(pickH_, f, std::max(0.35f, pickV_)) : theme::fromHsv(pickH_, pickS_, f);
                return IM_COL32(c.r, c.g, c.b, 255);
            };
            const float a = sx0 + (sx1 - sx0) * f0, b = sx0 + (sx1 - sx0) * f1;
            d->AddRectFilledMultiColor(ImVec2(a, cy - 8.0f), ImVec2(b, cy + 8.0f), col(f0), col(f1), col(f1), col(f0));
        }
        D::roundRectOutline(d, sx0, cy - 8.0f, sx1, cy + 8.0f, 4.0f, D::alpha(D::c().outline, 0.7f), 1.5f);
        const float v = i == 0 ? pickH_ : i == 1 ? pickS_ : pickV_;
        const float kx = sx0 + (sx1 - sx0) * std::min(1.0f, std::max(0.0f, v));
        d->AddCircleFilled(ImVec2(kx, cy), sel == i ? 17.0f : 14.0f, IM_COL32(cur.r, cur.g, cur.b, 255), 24);
        d->AddCircle(ImVec2(kx, cy), sel == i ? 17.0f : 14.0f, D::c().onSurface, 24, 3.0f);
        D::text(d, D::XS, sx1 + 22.0f, textTop(D::XS, cy), D::c().onSurface, std::to_string(sliderValue(ids[i])) + (i == 0 ? "" : "%"));
        hit(sx0 - 20.0f, cy - 28.0f, sx1 + 20.0f, cy + 28.0f, HitSlider, ids[i], "", sx0, sx1);
    }

    // quick colours
    static const char* const quick[] = {"#FFFFFF", "#9AA0A6", "#000000", "#ED4245", "#FF7A59", "#F5A623", "#FEE75C", "#57F287", "#00C9A7", "#22D3EE", "#5865F2", "#A855F7", "#EB459E", "#FF9AC1"};
    const int qn = (int)(sizeof(quick) / sizeof(quick[0]));
    const float qy = prY + 64.0f + 52.0f + 3.0f * 62.0f + 6.0f, qw = ((px1 - px0) - 72.0f - (float)(qn - 1) * 8.0f) / (float)qn;
    for (int i = 0; i < qn; i++) {
        const float x = px0 + 36.0f + (float)i * (qw + 8.0f);
        theme::Rgb8 c;
        theme::parseHex(quick[i], c);
        D::roundRect(d, x, qy, x + qw, qy + qw, 10.0f, IM_COL32(c.r, c.g, c.b, 255));
        D::roundRectOutline(d, x, qy, x + qw, qy + qw, 10.0f, D::alpha(D::c().outline, 0.8f), 1.5f);
        hit(x, qy, x + qw, qy + qw, HitSwatch, 0, quick[i]);
    }

    // buttons
    const float by = py1 - 72.0f;
    float bx = px0 + 36.0f;
    auto button = [&](const char* label, int id, int kind, bool primary) {
        const float w = D::textSize(D::XS, label).x + 52.0f;
        if (primary) D::gradPill(d, bx, by, bx + w, by + 48.0f, true);
        else D::pill(d, bx, by, bx + w, by + 48.0f, D::c().surfaceHighest);
        D::textCentered(d, D::XS, bx + w * 0.5f, textTop(D::XS, by + 24.0f), primary ? D::c().onGrad : D::c().onSurface, label);
        if (sel == id) D::roundRectOutline(d, bx - 4.0f, by - 4.0f, bx + w + 4.0f, by + 52.0f, 28.0f, D::c().primary, 3.0f);
        hit(bx, by - 4.0f, bx + w, by + 52.0f, kind);
        bx += w + 12.0f;
    };
    button("Type hex", 3, HitPickHex, false);
    if (hasAuto) button("Auto", 4, HitPickAuto, false);
    button(colorTarget_ >= 0 ? "Default colour" : "Back to Blurple", 5, HitPickReset, false);
    button("Done", 6, HitPickDone, true);
}

} // namespace ui
