#include "gfx.h"

#include "dsn.h"
#include "fonts.h"
#include "layout.h"
#include "../util/log.h"

#include <cstdlib>

#include <coreinit/debug.h>
#include "../platform/dcu_log.h" // OSReport -> also the SD-card log file
#include <coreinit/memory.h>
#include <coreinit/time.h>
#include <gx2/event.h>
#include <gx2/swap.h>
#include <whb/gfx.h>

#include <imgui.h>
#include <imgui_internal.h> // (ImGuiContext::Time, to keep the two passes from running the clock twice)
#include <backends/imgui_impl_gx2.h>

namespace ui {

// ImGui's IM_ASSERT (see vendor/imgui/imconfig.h) and the GX2 backend's warnings end up here: write them to the log FIRST
// (the log flushes every line), because what follows a failed check on a console is a hang with nothing to read.
extern "C" void dcuImGuiAssert(const char* expr, const char* file, int line) {
    dcu::logf("ImGui ASSERT FAILED: %s   (%s:%d)", expr, file, line);
    abort();
}
extern "C" void dcuImGuiWarn(const char* message) { dcu::logf("gx2 backend: %s", message); }

namespace {
// The first ticks log before and after every GX2 call: if the GPU hangs, the last line says which call never came back.
unsigned g_ticks = 0;
void crumb(const char* what) {
    if (g_ticks < 8) dcu::logf("gfx tick %u: %s", g_ticks, what);
}

// Logs when the glyph atlas texture changes size and when a frame needs a new record number of vertices: if the console
// dies after the first busy frame, these lines say how big that frame was.
void logRenderStats(const char* which) {
    static int atlasW = 0, atlasH = 0, maxVtx = 0;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (atlas && atlas->TexList.Size > 0) {
        const ImTextureData* t = atlas->TexList.back();
        if (t && (t->Width != atlasW || t->Height != atlasH)) {
            atlasW = t->Width;
            atlasH = t->Height;
            dcu::logf("gfx: glyph atlas is now %dx%d", atlasW, atlasH);
        }
    }
    const ImDrawData* dd = ImGui::GetDrawData();
    if (dd && dd->TotalVtxCount > maxVtx + maxVtx / 2 + 64) {
        maxVtx = dd->TotalVtxCount;
        dcu::logf("gfx: %s frame with %d vertices, %d indices, %d draw lists", which, dd->TotalVtxCount, dd->TotalIdxCount, dd->CmdListsCount);
    }
}
} // namespace

Gfx& gfx() {
    static Gfx instance;
    return instance;
}

bool Gfx::init() {
    if (ready_) return true;
    if (!WHBGfxInit()) {
        OSReport("DiiscordU: WHBGfxInit failed\n");
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;

    // Start the glyph atlas big (1024x1024 RGBA = 4 MB) so it never has to grow while the app is running. Growing means
    // building a new texture, copying, and retiring the old one mid-session; the screens' text needs a few hundred glyphs
    // at a handful of sizes, which fits with room to spare. (The log said: 512x128 -> 512x256 on the first main screen,
    // right before the console hung.)
    io.Fonts->TexMinWidth = 1024;
    io.Fonts->TexMinHeight = 1024;

    // The console's own UI font, straight from system memory: nothing to ship. ImGui 1.92 rasterises glyphs on demand
    // at whatever size each draw call asks for.
    void* fontData = nullptr;
    uint32_t fontSize = 0;
    ImFont* font = nullptr;
    if (OSGetSharedData(OS_SHAREDDATATYPE_FONT_STANDARD, 0, &fontData, &fontSize) && fontData && fontSize) {
        ImFontConfig cfg;
        cfg.FontDataOwnedByAtlas = false; // system memory, not ours to free
        font = io.Fonts->AddFontFromMemoryTTF(fontData, (int)fontSize, 24.0f, &cfg);
        dcu::logf("fonts: system standard font, %u bytes, %s", (unsigned)fontSize, font ? "added" : "REJECTED by ImGui");
    } else {
        dcu::logf("fonts: system standard font not available");
    }
    if (!font) {
        OSReport("DiiscordU: system font unavailable, using ImGui's built-in font\n");
        io.Fonts->AddFontDefault();
    }
    ui::addFallbackFonts(io, 24.0f); // accents, Greek, Cyrillic, symbols; CJK from the system's other shared fonts

    dsn::setAccent({0x58, 0x65, 0xF2}, false); // Discord's blurple; the whole palette is derived from it

    if (!ImGui_ImplGX2_Init()) {
        OSReport("DiiscordU: ImGui_ImplGX2_Init failed\n");
        ImGui::DestroyContext();
        WHBGfxShutdown();
        return false;
    }
    lastTime_ = (uint64_t)OSGetSystemTime();
    ready_ = true;
    OSReport("DiiscordU: GX2 + ImGui %s ready\n", ImGui::GetVersion());
    return true;
}

void Gfx::shutdown() {
    if (!ready_) return;
    ImGui_ImplGX2_Shutdown();
    ImGui::DestroyContext();
    WHBGfxShutdown();
    ready_ = false;
}

void Gfx::frameTvDrc(const std::function<void()>& tvBuild, const std::function<void()>& drcBuild) {
    if (!ready_) return;

    GX2ColorBuffer* tv = WHBGfxGetTVColourBuffer();
    GX2ColorBuffer* drc = WHBGfxGetDRCColourBuffer();
    const uint32_t tvW = tv ? tv->surface.width : 1280;
    const uint32_t tvH = tv ? tv->surface.height : 720;
    const uint32_t drcW = drc ? drc->surface.width : 854;
    const uint32_t drcH = drc ? drc->surface.height : 480;

    ImGuiIO& io = ImGui::GetIO();
    const uint64_t now = (uint64_t)OSGetSystemTime();
    float dt = (float)(now - lastTime_) / (float)OSTimerClockSpeed;
    dt = (dt > 0.0f && dt < 1.0f) ? dt : 1.0f / 60.0f;
    lastTime_ = now;

    crumb("WHBGfxBeginRender");
    WHBGfxBeginRender();

    // First render: the TV.
    io.DisplaySize = ImVec2(layout::W, layout::H);
    io.DisplayFramebufferScale = ImVec2(tvW / layout::W, tvH / layout::H);
    io.DeltaTime = dt;
    crumb("TV: building the UI");
    ImGui_ImplGX2_NewFrame();
    ImGui::NewFrame();
    if (tvBuild) tvBuild();
    ImGui::Render();
    logRenderStats("TV");

    crumb("TV: UI built, drawing it (GX2)");
    WHBGfxBeginRenderTV();
    WHBGfxClearColor(0.05f, 0.05f, 0.07f, 1.0f);
    ImGui_ImplGX2_RenderDrawData(ImGui::GetDrawData());
    crumb("TV: drawn, finishing");
    WHBGfxFinishRenderTV();

    // Real-hardware fix (found in Ufin): the GX2 ImGui backend keeps ONE scratch vertex/index buffer per context,
    // refilled by memcpy on every RenderDrawData() with no double-buffering. With two passes before the frame's
    // GX2DrawDone(), the CPU could overwrite the TV pass's geometry while the GPU was still reading it, corrupting the
    // GamePad's draws. Cemu's GX2 timing never shows it. A real stall, but only once per tick, and worth it.
    crumb("TV: waiting for the GPU (GX2DrawDone)");
    GX2DrawDone();
    crumb("TV: the GPU is done");

    // Second render: the GamePad, its own ImGui frame.
    io.DisplaySize = ImVec2(layout::W, layout::H);
    io.DisplayFramebufferScale = ImVec2(drcW / layout::W, drcH / layout::H);
    io.DeltaTime = dt;
    crumb("GamePad: building the UI");
    ImGui_ImplGX2_NewFrame();
    ImGui::NewFrame();
    // Two NewFrame() calls in one tick would advance ImGui's clock twice and run every time-driven animation (the
    // loader, the cookie's slow spin) at double speed: take the first pass's step back.
    if (ImGuiContext* ctx = ImGui::GetCurrentContext()) ctx->Time -= (double)dt;
    if (drcBuild) drcBuild();
    ImGui::Render();
    logRenderStats("GamePad");

    crumb("GamePad: UI built, drawing it (GX2)");
    WHBGfxBeginRenderDRC();
    WHBGfxClearColor(0.05f, 0.05f, 0.07f, 1.0f);
    ImGui_ImplGX2_RenderDrawData(ImGui::GetDrawData());
    crumb("GamePad: drawn, finishing");
    WHBGfxFinishRenderDRC();

    // Swaps both scan buffers; no TV -> GamePad copy happens here.
    crumb("swapping the buffers (WHBGfxFinishRender)");
    WHBGfxFinishRender();
    crumb("tick complete");
    g_ticks++;
}

} // namespace ui
