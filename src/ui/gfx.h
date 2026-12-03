// The one owner of the display: GX2 (via WHBGfx) + Dear ImGui, set up once and kept for the whole run (lifted from
// Ufin's Gfx, minus the Liquid Glass snapshots and the CRT overlay). Two independent ImGui frames per tick: the TV
// gets the message view, the GamePad the server list -- see frameTvDrc().
#pragma once
#include <cstdint>
#include <functional>

namespace ui {

class Gfx {
public:
    bool init();
    void shutdown();
    bool ready() const { return ready_; }

    // Draws one tick: `tvBuild` and `drcBuild` each add their display's ImGui draw calls (in the virtual 1280x720
    // space of layout.h; the renderer scales to the TV mode and the GamePad's 854x480).
    void frameTvDrc(const std::function<void()>& tvBuild, const std::function<void()>& drcBuild);

private:
    bool ready_ = false;
    uint64_t lastTime_ = 0;
};

Gfx& gfx();

} // namespace ui
