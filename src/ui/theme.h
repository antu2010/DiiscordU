// DiiscordU's theme, as plain data: which look (Dark, OLED black, Light), which accent colours (one of ten gradient presets or two
// custom colours), the background picture and how much of it shows, glass panels, and any interface colour the user changed.
// Pure logic (no ImGui, no GPU), so settings.cpp can save it and the host tests can check it; dsn.cpp turns it into colours.
//
// Inspired by what the Clear Vision Discord theme does on the desktop (a picture behind translucent panels, gradient accents,
// soft rounded panels), within what a Wii U can draw: no blur, but alpha, gradients and rounded shapes are cheap.
#pragma once
#include <algorithm>
#include <string>

#include "theme_core.h"

namespace ui {
namespace theme {

// ---- look ---------------------------------------------------------------------------------------------------------

enum Mode { Dark = 0, Oled = 1, Light = 2 };
static const int kModeCount = 3;
inline const char* modeLabel(int m) {
    static const char* const l[kModeCount] = {"Dark", "OLED black", "Light"};
    return l[m < 0 ? 0 : m >= kModeCount ? kModeCount - 1 : m];
}

// ---- gradient presets ---------------------------------------------------------------------------------------------

struct Preset {
    const char* name;
    Rgb8 a, b;   // the accent, and where the gradient ends
};
static const int kPresetCount = 10;
inline const Preset& preset(int i) {
    static const Preset p[kPresetCount] = {
        {"Blurple",  {0x58, 0x65, 0xF2}, {0xA8, 0x55, 0xF7}},   // Discord's own colour, drifting to purple (the default accent)
        {"Aurora",   {0x00, 0xC9, 0xA7}, {0x4D, 0x8B, 0xFF}},
        {"Sunset",   {0xFF, 0x7A, 0x59}, {0xFF, 0x3D, 0x81}},
        {"Ocean",    {0x22, 0xD3, 0xEE}, {0x25, 0x63, 0xEB}},
        {"Neon",     {0x39, 0xE5, 0x6B}, {0x00, 0xD4, 0xFF}},
        {"Sakura",   {0xFF, 0x9A, 0xC1}, {0xC0, 0x84, 0xFC}},
        {"Ember",    {0xFF, 0x51, 0x2F}, {0xF5, 0xA6, 0x23}},
        {"Forest",   {0x34, 0xD3, 0x99}, {0x16, 0x8A, 0x4A}},
        {"Lavender", {0xA7, 0x8B, 0xFA}, {0xF4, 0x72, 0xB6}},
        {"Midnight", {0x4F, 0x46, 0xE5}, {0x08, 0x91, 0xB2}},
    };
    return p[i < 0 ? 0 : i >= kPresetCount ? kPresetCount - 1 : i];
}

// ---- interface colours the user can change --------------------------------------------------------------------------

enum Role { R_Background = 0, R_Rail, R_Sidebar, R_Chat, R_Raised, R_Text, R_Muted, R_Online, R_Danger };
static const int kRoleCount = 9;
inline const char* roleLabel(int r) {
    static const char* const l[kRoleCount] = {"Background", "Server rail", "Channel sidebar", "Chat area", "Cards and fields", "Text", "Secondary text", "Online / connected", "Danger / mute"};
    return l[r < 0 ? 0 : r >= kRoleCount ? kRoleCount - 1 : r];
}
inline const char* roleHint(int r) {
    static const char* const l[kRoleCount] = {"The screen behind everything, and the TV.", "The strip of server icons.", "The channel list and your panel.", "Where the messages are.",
                                              "Message cards, chips, the composer, switches.", "Names, messages and titles.", "Hints, times and channel names.", "The green of speaking and connected.", "Muted microphones and errors."};
    return l[r < 0 ? 0 : r >= kRoleCount ? kRoleCount - 1 : r];
}

// ---- what is saved -------------------------------------------------------------------------------------------------

struct Prefs {
    int mode = Dark;
    int preset = 0;                       // 0..kPresetCount-1: that gradient; -1: the custom colours below
    Rgb8 accent{0x58, 0x65, 0xF2};        // the accent (kept in step with the preset; edited directly = custom)
    Rgb8 accent2{0xA8, 0x55, 0xF7};       // where the gradient ends
    bool gradient = true;                 // false: the accent alone, flat
    bool glass = false;                   // rounded translucent panels with a thin light edge, floating over the background
    std::string background;               // a file in sd:/wiiu/apps/DiiscordU/backgrounds/ ("" = none)
    int bgOpacity = 55;                   // 0..100: how strongly the picture shows over the background colour
    int panelOpacity = 82;                // 0..100: how solid the panels are while there is a picture (lower: more picture shows through)
    bool custom[kRoleCount] = {};         // has the user changed this colour
    Rgb8 color[kRoleCount] = {};          // ... to this

    bool operator==(const Prefs& o) const {
        if (mode != o.mode || preset != o.preset || gradient != o.gradient || glass != o.glass || background != o.background || bgOpacity != o.bgOpacity || panelOpacity != o.panelOpacity) return false;
        if (accent.r != o.accent.r || accent.g != o.accent.g || accent.b != o.accent.b || accent2.r != o.accent2.r || accent2.g != o.accent2.g || accent2.b != o.accent2.b) return false;
        for (int i = 0; i < kRoleCount; i++) {
            if (custom[i] != o.custom[i]) return false;
            if (custom[i] && (color[i].r != o.color[i].r || color[i].g != o.color[i].g || color[i].b != o.color[i].b)) return false;
        }
        return true;
    }
    bool operator!=(const Prefs& o) const { return !(*this == o); }

    // Brings every value into range (a hand-edited settings file, an older version).
    void sanitize() {
        mode = std::max(0, std::min(kModeCount - 1, mode));
        if (preset >= kPresetCount) preset = kPresetCount - 1;
        if (preset < -1) preset = -1;
        bgOpacity = std::max(0, std::min(100, bgOpacity));
        panelOpacity = std::max(20, std::min(100, panelOpacity));   // never fully see-through: the text must stay readable
        if (background.size() > 120) background.clear();
        for (char c : background) if (c == '/' || c == '\\' || c == ':') { background.clear(); break; }   // a file name, never a path
    }
    // Picks a gradient preset: its two colours become the accent.
    void applyPreset(int i) {
        i = std::max(0, std::min(kPresetCount - 1, i));
        preset = i;
        accent = ui::theme::preset(i).a;
        accent2 = ui::theme::preset(i).b;
    }
    // The user typed / picked an accent colour: the preset no longer describes it. (With no second colour of its own, the gradient
    // ends at the partner hue Ufin's "Auto" uses.)
    void setAccent(Rgb8 c, bool autoSecondColour) {
        accent = c;
        if (autoSecondColour) accent2 = autoSecond(c);
        preset = -1;
    }
    void setAccent2(Rgb8 c) { accent2 = c; preset = -1; }
    void resetColors() { for (int i = 0; i < kRoleCount; i++) custom[i] = false; }
    bool anyCustomColor() const { for (int i = 0; i < kRoleCount; i++) if (custom[i]) return true; return false; }
};

// A file name (not a path) the background picker may list: a picture type stb_image reads.
inline bool isPictureName(const std::string& n) {
    if (n.empty() || n[0] == '.') return false;
    const size_t dot = n.rfind('.');
    if (dot == std::string::npos) return false;
    std::string ext = n.substr(dot + 1);
    for (char& c : ext) c = (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
    return ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "bmp" || ext == "gif" || ext == "tga";
}

} // namespace theme
} // namespace ui
