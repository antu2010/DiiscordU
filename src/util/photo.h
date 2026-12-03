// Encoding pictures for upload: RGBA pixels -> JPEG (stb_image_write, a camera photo is only ever kept as a JPEG).
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace util {

// `rgba`: w * h * 4 bytes. quality 1..100. false on bad input or when the encoder fails.
bool encodeJpeg(const uint8_t* rgba, int w, int h, int quality, std::vector<uint8_t>& out);

} // namespace util
