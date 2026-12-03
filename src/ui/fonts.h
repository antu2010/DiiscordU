// Font fallbacks. The primary font (the console's own UI font; a TTF on a PC) is added by the caller; this merges the
// extras behind it, so a name like "Mëllow ✧ Ωmega ♥ Привет" shows its accents, Greek, Cyrillic, arrows and symbols
// instead of '?':
//   1. an embedded subset of DejaVu Sans (Latin extended, Greek, Cyrillic, punctuation, arrows, maths, boxes, shapes,
//      symbols, dingbats, braille), renamed as its licence asks for modified fonts (tools/make_font.py)
//   2. on the console: the system's Chinese, Taiwanese and Korean shared fonts, for CJK names
// Colour emoji are not in any of them: they show as a replacement mark (see README, known gaps).
#pragma once

struct ImGuiIO;

namespace ui {

void addFallbackFonts(ImGuiIO& io, float size);

} // namespace ui
