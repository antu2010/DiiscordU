// A small QR Code encoder (ISO 18004): byte mode, versions 1-10, error correction L and M. That is plenty for the
// ~65-character link QR login shows (a version 4 or 5 code). The structure follows the usual reference algorithm
// (function patterns, Reed-Solomon over GF(256), zig-zag placement, eight masks scored by penalty); the host tests decode
// the output with OpenCV for many lengths, versions and both levels.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace auth {

class QrCode {
public:
    enum Ecc { Low = 0, Medium = 1 };

    // false when the text does not fit version 10 at that level.
    static bool encode(const std::string& text, Ecc ecc, QrCode& out);

    int size() const { return size_; }          // modules per side (21 for version 1 ... 57 for version 10)
    int version() const { return (size_ - 17) / 4; }
    bool dark(int x, int y) const { return x >= 0 && y >= 0 && x < size_ && y < size_ && modules_[(size_t)y * (size_t)size_ + (size_t)x] != 0; }

private:
    int size_ = 0;
    std::vector<uint8_t> modules_;
    friend struct QrBuilder;
};

} // namespace auth
