// DiiscordU's design layer: Material 3 Expressive drawing on ImGui draw lists, built on Ufin's pure M3E maths
// (m3e_core.h: accent-derived tonal palette, cookie / loader shapes, springs). Everything draws in the virtual
// 1280x720 space (layout.h), to whichever ImDrawList the caller passes, so the same code serves the TV and the GamePad.
//
// No allocation per call, no GPU resources: just geometry.
#pragma once
#include <imgui.h>

#include <cstdint>
#include <functional>
#include <string>

#include "m3e_core.h"
#include "theme.h"

namespace ui {
namespace dsn {

// ---- palette -------------------------------------------------------------------------------------------------

struct Colors {
    ImU32 primary, onPrimary, primaryContainer, onPrimaryContainer, secondaryContainer, onSecondaryContainer;
    ImU32 tertiary, tertiaryContainer, onTertiaryContainer;
    ImU32 surface, surfaceLow, surfaceContainer, surfaceHigh, surfaceHighest;
    ImU32 onSurface, onSurfaceVariant, outline;
    ImU32 errorContainer, onErrorContainer, error;
    ImU32 online, scrim;
    // The GamePad's three columns (by default the surface, surfaceLow and surfaceContainer steps, unless the user picked colours).
    ImU32 rail, sidebar, chat;
    // The accent as the user chose it, saturated: where the gradient starts and ends, and the ink that reads on it (flat accent: both ends equal).
    ImU32 gradA, gradB, onGrad;
    bool light = false, glass = false;
};

// Discord's blurple is the default accent: the whole palette is derived from it.
void setAccent(m3e::Rgb8 accent, bool light = false);
// The whole look: mode (Dark / OLED / Light), accent and gradient, colours the user changed. See theme.h.
void setTheme(const theme::Prefs& p);
const theme::Prefs& currentTheme();
const Colors& c();
ImU32 rgb(m3e::Rgb8 c, int alpha = 255);
ImU32 alpha(ImU32 color, float a); // same colour, alpha scaled by a (0..1)

// ---- gradients, panels and the background picture ------------------------------------------------------------------------
// The accent gradient (theme.h): a colour along it, 0 = start, 1 = end.
ImU32 gradAt(float t, float alphaMul = 1.0f);
// A rounded rectangle filled with the gradient (horizontal: left to right, otherwise top to bottom), edges smoothed like ImGui's own.
void gradRoundRect(ImDrawList* d, float x0, float y0, float x1, float y1, float radius, bool horizontal = true, float alphaMul = 1.0f);
void gradRoundRectColors(ImDrawList* d, float x0, float y0, float x1, float y1, float radius, ImU32 a, ImU32 b, bool horizontal = true);   // any two colours (the preset swatches)
void gradPill(ImDrawList* d, float x0, float y0, float x1, float y1, bool horizontal = true, float alphaMul = 1.0f);
void gradCircle(ImDrawList* d, float cx, float cy, float r, bool horizontal = true);
// A plain (square-cornered) bar, for thin lines and slider fills.
void gradBar(ImDrawList* d, float x0, float y0, float x1, float y1, bool horizontal = true, float alphaMul = 1.0f);
// The picture behind everything (cover-fitted into the virtual 1280x720). tex 0 = none.
void setBackground(uint64_t tex, int w, int h, int opacityPercent, int panelOpacityPercent);
bool hasBackground();
// The screen's base: the background colour, then the picture over it.
void background(ImDrawList* d);
// A column / bar of the interface. Translucent while a picture is behind it; with glass panels it floats as a rounded card with a
// thin light edge. `corners`: ImDrawFlags_RoundCorners* (0 = all four). Always fills (x0..x1, y0..y1) when not glass.
ImU32 panelFill(ImU32 col);     // `col` as it should look on a panel (see-through when a picture is shown)
void panel(ImDrawList* d, float x0, float y0, float x1, float y1, ImU32 col, float radius = 28.0f, int corners = 0);

// ---- frame bookkeeping -----------------------------------------------------------------------------------------

// Call once at the start of every ImGui frame (each of the TV and GamePad passes): reads the delta time and counts frames
// for the focus-morph / animation tables.
void beginFrame();
float dt();
uint64_t frameNo();
// Resets animation memory (a different screen was opened).
void resetMotion();

// ---- text ------------------------------------------------------------------------------------------------------

enum TextSize { XS = 18, S = 22, M = 26, L = 32, XL = 44 };

// Emoji in any string drawn below (text, wrapped, textSize, fit...) are drawn as pictures: there is no colour-emoji font on
// the console. `fn` gets one emoji (the UTF-8 of a single cluster, e.g. "\xF0\x9F\x91\x8D") and returns a texture handle, or 0 while
// the picture is not there yet (then the slot stays empty; the picture appears when it arrives). Without a provider emoji
// take up their slot and draw nothing. See emoji_text.h.
void setEmojiProvider(std::function<uint64_t(const std::string&)> fn);

ImVec2 textSize(float size, const std::string& s);
std::string fit(float size, const std::string& s, float maxWidth); // "long te..." to fit
// Height of `s` wrapped to `width` (lines separated by \n are honoured).
float wrappedHeight(float size, const std::string& s, float width);
void text(ImDrawList* d, float size, float x, float y, ImU32 col, const std::string& s, float maxWidth = 0.0f, bool bold = false);
void textRight(ImDrawList* d, float size, float right, float y, ImU32 col, const std::string& s);
void textCentered(ImDrawList* d, float size, float cx, float y, ImU32 col, const std::string& s);
void wrapped(ImDrawList* d, float size, float x, float y, float width, ImU32 col, const std::string& s);

// Like wrapped / wrappedHeight, but Discord markdown is shown as formatting (bold, italic, underline, strikethrough, code, spoilers,
// links, headings, quotes, lists; see markdown.h). Text without any markdown takes the plain path, so it looks exactly as before.
// `reveal`: spoilers show their text.
float richHeight(float size, const std::string& s, float width);
void rich(ImDrawList* d, float size, float x, float y, float width, ImU32 col, const std::string& s, bool reveal = false);

// ---- surfaces and shapes -----------------------------------------------------------------------------------------

void roundRect(ImDrawList* d, float x0, float y0, float x1, float y1, float radius, ImU32 col);
void roundRectOutline(ImDrawList* d, float x0, float y0, float x1, float y1, float radius, ImU32 col, float thickness);
void pill(ImDrawList* d, float x0, float y0, float x1, float y1, ImU32 col);
// The M3E focus: a primary-container pill whose corners spring open when focus lands on it, plus a primary ring.
// `key` identifies the surface (m3e::hashRect of its position is fine); 0 = draw it already settled, no spring (the
// display that does not run the animation, so a two-display tick does not step it twice).
void focusSurface(ImDrawList* d, float x0, float y0, float x1, float y1, float restRadius, uint32_t key);
void cookie(ImDrawList* d, float cx, float cy, float r, int lobes, float amp, float rot, ImU32 col);
void loader(ImDrawList* d, float cx, float cy, float r, ImU32 col);
void scrollbar(ImDrawList* d, float x, float y0, float y1, float viewH, float contentH, float scroll, ImU32 col);

// ---- icons (vector, no font) -----------------------------------------------------------------------------------

enum class Icon { Hash, Chat, Send, Attach, Back, Alert, Person, Menu, Refresh, Key, Mail, Check, Logout, Server, Reply, Dot, Image, Smiley, Plus, Edit, Trash, Heart, Mic, Headset, Video, Phone, Speaker, Gear, Monitor, Sliders, Signal, Chevron, Gamepad, Close, Tv, Expand, Grid, Spotlight, Palette, DoubleCheck, Jump };
void icon(ImDrawList* d, Icon i, float cx, float cy, float size, ImU32 col);

// ---- Discord bits ------------------------------------------------------------------------------------------------

// A coloured cookie with the first letter: the stand-in for an avatar / server icon until pictures are loaded.
void avatar(ImDrawList* d, float cx, float cy, float r, const std::string& id, const std::string& name, bool selected);
// Colour for an author's name, stable per id and readable on the surface.
ImU32 nameColor(const std::string& id);
// "A", "B"... for the keys of the on-screen hint row (a rounded chip with the label inside).
float hintChip(ImDrawList* d, float x, float y, const std::string& key, const std::string& label);

} // namespace dsn
} // namespace ui
