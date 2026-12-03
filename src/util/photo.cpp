#include "photo.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

namespace util {

namespace {
void sink(void* ctx, void* data, int size) {
    std::vector<uint8_t>* v = static_cast<std::vector<uint8_t>*>(ctx);
    if (size > 0) v->insert(v->end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
}
} // namespace

bool encodeJpeg(const uint8_t* rgba, int w, int h, int quality, std::vector<uint8_t>& out) {
    out.clear();
    if (!rgba || w < 1 || h < 1 || w > 8192 || h > 8192) return false;
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;
    if (!stbi_write_jpg_to_func(&sink, &out, w, h, 4, rgba, quality)) { out.clear(); return false; }
    return !out.empty();
}

} // namespace util
