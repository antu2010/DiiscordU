#include "fonts.h"

#include <imgui.h>

#ifdef __WIIU__
#include <coreinit/memory.h>
#include <sys/stat.h>
#include "../auth/token_store.h" // DCU_DATA_DIR
#endif

#include "../util/log.h"

#include "font_symbols.inc"

namespace ui {

void addFallbackFonts(ImGuiIO& io, float size) {
    ImFontConfig cfg;
    cfg.MergeMode = true;               // behind the font added just before: only glyphs it lacks come from here
    cfg.FontDataOwnedByAtlas = false;   // static data / system memory: not the atlas's to free
    io.Fonts->AddFontFromMemoryTTF((void*)kSymbolsFont, (int)kSymbolsFontSize, size, &cfg);

    dcu::logf("fonts: embedded symbols font, %u bytes", kSymbolsFontSize);
#ifdef __WIIU__
    // The Wii U's other shared fonts (0 Chinese simplified, 1 Korean, 3 Chinese traditional; 2 is the standard font the
    // caller already added) cover CJK names. They are OFF unless a file called "cjk" exists in
    // sd:/wiiu/apps/DiiscordU/ : a console that dies right after the first screen with real data on it is the kind of
    // thing a big system font can cause, so they are opt-in until that is ruled out. Create the file to try them.
    struct stat st;
    if (stat(DCU_DATA_DIR "/cjk", &st) != 0) {
        dcu::logf("fonts: system CJK fonts are off (create an empty file called \"cjk\" next to the log to enable them)");
        return;
    }
    const int kTypes[3] = {0, 3, 1};
    for (int type : kTypes) {
        void* data = nullptr;
        uint32_t bytes = 0;
        const bool got = OSGetSharedData((OSSharedDataType)type, 0, &data, &bytes) && data && bytes;
        dcu::logf("fonts: system shared font %d: %s (%u bytes)", type, got ? "adding" : "not available", got ? (unsigned)bytes : 0u);
        if (got) io.Fonts->AddFontFromMemoryTTF(data, (int)bytes, size, &cfg);
    }
#endif
}

} // namespace ui
