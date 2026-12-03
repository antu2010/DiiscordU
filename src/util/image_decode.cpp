#include "image_decode.h"

// stb_image keeps its error text and a few flags in thread_local variables by default. The Wii U's RPX format cannot hold
// thread-local storage at all (the link fails with "Unsupported relocation type 72/70"), so they become plain globals.
// That is safe here: only the image worker thread ever decodes.
#define STBI_NO_THREAD_LOCALS
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_MAX_DIMENSIONS (1 << 13)
#include <stb_image.h>

#include <algorithm>

namespace util {

bool decodeImage(const uint8_t* data, size_t len, int maxDim, std::vector<uint8_t>& rgba, int& width, int& height, std::string& error) {
    int w = 0, h = 0, comp = 0;
    if (len < 8 || len > 0x7FFFFFFF || !stbi_info_from_memory(data, (int)len, &w, &h, &comp)) {
        error = "not a PNG, JPEG or GIF picture";
        return false;
    }
    // 4096 x 4096 x 4 bytes = 64 MB: far too much for a console with ~1 GB shared by everything.
    if (w <= 0 || h <= 0 || (long long)w * h > 6000000LL) {
        error = "picture too large (" + std::to_string(w) + "x" + std::to_string(h) + ")";
        return false;
    }
    int cw = 0, ch = 0, cc = 0;
    uint8_t* px = stbi_load_from_memory(data, (int)len, &cw, &ch, &cc, 4);
    if (!px) {
        error = std::string("could not decode the picture: ") + (stbi_failure_reason() ? stbi_failure_reason() : "unknown");
        return false;
    }
    // Integer box-filter downscale (area average): cheap, no ringing, good enough for thumbnails.
    int factor = 1;
    while (std::max(cw, ch) / factor > maxDim) factor++;
    if (factor == 1) {
        rgba.assign(px, px + (size_t)cw * ch * 4);
        width = cw;
        height = ch;
    } else {
        const int nw = std::max(1, cw / factor), nh = std::max(1, ch / factor);
        rgba.assign((size_t)nw * nh * 4, 0);
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++) {
                unsigned sum[4] = {0, 0, 0, 0};
                for (int dy = 0; dy < factor; dy++)
                    for (int dx = 0; dx < factor; dx++) {
                        const uint8_t* s = px + ((size_t)(y * factor + dy) * cw + (size_t)(x * factor + dx)) * 4;
                        for (int k = 0; k < 4; k++) sum[k] += s[k];
                    }
                for (int k = 0; k < 4; k++) rgba[((size_t)y * nw + x) * 4 + k] = (uint8_t)(sum[k] / (unsigned)(factor * factor));
            }
        width = nw;
        height = nh;
    }
    stbi_image_free(px);
    return true;
}

} // namespace util
