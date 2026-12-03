// Bytes of a PNG / JPEG / GIF (first frame) -> RGBA8 pixels, downscaled so neither side exceeds `maxDim`. Refuses images
// whose header claims a huge size BEFORE allocating anything (a few KB of PNG can claim gigapixels).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace util {

bool decodeImage(const uint8_t* data, size_t len, int maxDim, std::vector<uint8_t>& rgba, int& width, int& height, std::string& error);

} // namespace util
