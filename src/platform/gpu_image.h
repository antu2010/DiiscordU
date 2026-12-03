// RGBA8 pixels -> a GX2 texture ImGui can draw (ImTextureID). Lifted from DiiscordU (Liquid Glass paths removed).
// The GX2 ImGui backend treats an ImTextureID as a pointer to { GX2Texture, GX2Sampler }.
#pragma once
#include <cstdint>

namespace ui {

uint64_t uploadTexture(const uint8_t* rgba, int width, int height);
// Overwrites a same-sized texture. false (texture unchanged) on any problem. Between frames only.
bool updateTexture(uint64_t handle, const uint8_t* rgba, int width, int height);
// Only between frames: Gfx::frame() ends with GX2DrawDone, so the GPU is finished with it.
void releaseTexture(uint64_t handle);

} // namespace ui
