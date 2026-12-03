#include "qr_code.h"

#include <algorithm>
#include <cstdlib>

namespace auth {

namespace {

// Indexed [ecc][version 1..10]
const int kEccPerBlock[2][11] = {{0, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18},
                                 {0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26}};
const int kBlocks[2][11] = {{0, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4},
                            {0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5}};

int rawDataModules(int ver) {
    int r = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        const int numAlign = ver / 7 + 2;
        r -= (25 * numAlign - 10) * numAlign - 55;
        if (ver >= 7) r -= 36;
    }
    return r;
}

int dataCodewords(int ver, int ecc) { return rawDataModules(ver) / 8 - kEccPerBlock[ecc][ver] * kBlocks[ecc][ver]; }

std::vector<int> alignPositions(int ver) {
    if (ver == 1) return {};
    const int n = ver / 7 + 2;
    const int size = ver * 4 + 17;
    const int step = (ver * 4 + n * 2 + 1) / (n * 2 - 2) * 2; // (ver 32 is the one special case; not reached below version 11)
    std::vector<int> pos(1, 6);
    std::vector<int> rest;
    for (int p = size - 7; (int)rest.size() < n - 1; p -= step) rest.insert(rest.begin(), p);
    pos.insert(pos.end(), rest.begin(), rest.end());
    return pos;
}

uint8_t gfMul(uint8_t x, uint8_t y) {
    int z = 0;
    for (int i = 7; i >= 0; i--) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return (uint8_t)z;
}

std::vector<uint8_t> rsDivisor(int degree) {
    std::vector<uint8_t> result((size_t)degree, 0);
    result[(size_t)degree - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; i++) {
        for (size_t j = 0; j < result.size(); j++) {
            result[j] = gfMul(result[j], root);
            if (j + 1 < result.size()) result[j] ^= result[j + 1];
        }
        root = gfMul(root, 0x02);
    }
    return result;
}

std::vector<uint8_t> rsRemainder(const std::vector<uint8_t>& data, const std::vector<uint8_t>& divisor) {
    std::vector<uint8_t> result(divisor.size(), 0);
    for (uint8_t b : data) {
        const uint8_t factor = b ^ result[0];
        result.erase(result.begin());
        result.push_back(0);
        for (size_t i = 0; i < result.size(); i++) result[i] ^= gfMul(divisor[i], factor);
    }
    return result;
}

} // namespace

struct QrBuilder {
    int ver, size, ecc;
    std::vector<uint8_t> mod, fn; // modules, "is a function pattern"

    QrBuilder(int v, int e) : ver(v), size(v * 4 + 17), ecc(e), mod((size_t)size * size, 0), fn((size_t)size * size, 0) {}

    void set(int x, int y, bool dark, bool isFn = true) {
        mod[(size_t)y * size + x] = dark;
        if (isFn) fn[(size_t)y * size + x] = 1;
    }
    bool get(int x, int y) const { return mod[(size_t)y * size + x] != 0; }

    void finder(int cx, int cy) {
        for (int dy = -4; dy <= 4; dy++)
            for (int dx = -4; dx <= 4; dx++) {
                const int x = cx + dx, y = cy + dy;
                if (x < 0 || y < 0 || x >= size || y >= size) continue;
                const int dist = std::max(std::abs(dx), std::abs(dy));
                set(x, y, dist != 2 && dist != 4);
            }
    }
    void alignment(int cx, int cy) {
        for (int dy = -2; dy <= 2; dy++)
            for (int dx = -2; dx <= 2; dx++) set(cx + dx, cy + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
    }

    void formatBits(int mask) {
        const int eccBits = ecc == 0 ? 1 : 0; // L = 01, M = 00
        const int data = eccBits << 3 | mask;
        int rem = data;
        for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
        const int bits = (data << 10 | rem) ^ 0x5412;
        auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };
        for (int i = 0; i <= 5; i++) set(8, i, bit(i));
        set(8, 7, bit(6));
        set(8, 8, bit(7));
        set(7, 8, bit(8));
        for (int i = 9; i < 15; i++) set(14 - i, 8, bit(i));
        for (int i = 0; i < 8; i++) set(size - 1 - i, 8, bit(i));
        for (int i = 8; i < 15; i++) set(8, size - 15 + i, bit(i));
        set(8, size - 8, true); // the always-dark module
    }

    void versionBits() {
        if (ver < 7) return;
        int rem = ver;
        for (int i = 0; i < 12; i++) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
        const long bits = (long)ver << 12 | rem;
        for (int i = 0; i < 18; i++) {
            const bool b = ((bits >> i) & 1) != 0;
            const int a = size - 11 + i % 3, c = i / 3;
            set(a, c, b);
            set(c, a, b);
        }
    }

    void drawFunctionPatterns() {
        for (int i = 0; i < size; i++) {
            set(6, i, i % 2 == 0);
            set(i, 6, i % 2 == 0);
        }
        finder(3, 3);
        finder(size - 4, 3);
        finder(3, size - 4);
        const std::vector<int> pos = alignPositions(ver);
        const int n = (int)pos.size();
        for (int i = 0; i < n; i++)
            for (int j = 0; j < n; j++) {
                if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) continue;
                alignment(pos[(size_t)i], pos[(size_t)j]);
            }
        formatBits(0); // placeholder so the area is marked as function modules
        versionBits();
    }

    void placeCodewords(const std::vector<uint8_t>& all) {
        size_t i = 0;
        const size_t total = all.size() * 8;
        for (int right = size - 1; right >= 1; right -= 2) {
            if (right == 6) right = 5;
            for (int vert = 0; vert < size; vert++)
                for (int j = 0; j < 2; j++) {
                    const int x = right - j;
                    const bool upward = ((right + 1) & 2) == 0;
                    const int y = upward ? size - 1 - vert : vert;
                    if (!fn[(size_t)y * size + x] && i < total) {
                        mod[(size_t)y * size + x] = (all[i >> 3] >> (7 - (i & 7))) & 1;
                        i++;
                    }
                }
        }
    }

    void applyMask(int mask) {
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++) {
                bool inv = false;
                switch (mask) {
                case 0: inv = (x + y) % 2 == 0; break;
                case 1: inv = y % 2 == 0; break;
                case 2: inv = x % 3 == 0; break;
                case 3: inv = (x + y) % 3 == 0; break;
                case 4: inv = (x / 3 + y / 2) % 2 == 0; break;
                case 5: inv = x * y % 2 + x * y % 3 == 0; break;
                case 6: inv = (x * y % 2 + x * y % 3) % 2 == 0; break;
                default: inv = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
                }
                if (!fn[(size_t)y * size + x] && inv) mod[(size_t)y * size + x] ^= 1;
            }
    }

    long penalty() const {
        long result = 0;
        // rule 1 and 3 across rows and columns, rule 2 for 2x2 blocks
        for (int dir = 0; dir < 2; dir++) {
            for (int a = 0; a < size; a++) {
                int run = 1;
                std::vector<int> line((size_t)size);
                for (int b = 0; b < size; b++) line[(size_t)b] = dir ? get(a, b) : get(b, a);
                for (int b = 1; b < size; b++) {
                    if (line[(size_t)b] == line[(size_t)b - 1]) {
                        run++;
                        if (run == 5) result += 3;
                        else if (run > 5) result++;
                    } else {
                        run = 1;
                    }
                }
                // rule 3: 1:1:3:1:1 finder-like pattern with 4 light modules on a side
                static const int p1[11] = {1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0};
                static const int p2[11] = {0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1};
                for (int b = 0; b + 11 <= size; b++) {
                    bool m1 = true, m2 = true;
                    for (int k = 0; k < 11; k++) {
                        m1 = m1 && line[(size_t)(b + k)] == p1[k];
                        m2 = m2 && line[(size_t)(b + k)] == p2[k];
                    }
                    if (m1) result += 40;
                    if (m2) result += 40;
                }
            }
        }
        for (int y = 0; y + 1 < size; y++)
            for (int x = 0; x + 1 < size; x++) {
                const bool c = get(x, y);
                if (c == get(x + 1, y) && c == get(x, y + 1) && c == get(x + 1, y + 1)) result += 3;
            }
        long dark = 0;
        for (uint8_t m : mod) dark += m;
        const long total = (long)size * size;
        const long k = (std::labs(dark * 20 - total * 10) + total - 1) / total - 1;
        result += k * 10;
        return result;
    }
};

bool QrCode::encode(const std::string& text, Ecc eccLevel, QrCode& out) {
    const int ecc = (int)eccLevel;
    int ver = 0;
    for (int v = 1; v <= 10; v++) {
        const int countBits = 8; // byte mode, versions 1-9; 16 bits from version 10
        const int needed = 4 + (v >= 10 ? 16 : countBits) + (int)text.size() * 8;
        if (needed <= dataCodewords(v, ecc) * 8) { ver = v; break; }
    }
    if (ver == 0) return false;

    // bit stream: mode 0100, character count, bytes, terminator, padding
    std::vector<uint8_t> bits;
    auto put = [&](unsigned value, int count) {
        for (int i = count - 1; i >= 0; i--) bits.push_back((value >> i) & 1);
    };
    put(0x4, 4);
    put((unsigned)text.size(), ver >= 10 ? 16 : 8);
    for (unsigned char c : text) put(c, 8);
    const size_t capacity = (size_t)dataCodewords(ver, ecc) * 8;
    for (int i = 0; i < 4 && bits.size() < capacity; i++) bits.push_back(0);
    while (bits.size() % 8) bits.push_back(0);
    std::vector<uint8_t> data(bits.size() / 8, 0);
    for (size_t i = 0; i < bits.size(); i++) data[i >> 3] |= (uint8_t)(bits[i] << (7 - (i & 7)));
    for (uint8_t pad = 0xEC; data.size() < capacity / 8; pad ^= 0xEC ^ 0x11) data.push_back(pad);

    // split into blocks, add Reed-Solomon, interleave
    const int numBlocks = kBlocks[ecc][ver], eccLen = kEccPerBlock[ecc][ver];
    const int rawCodewords = rawDataModules(ver) / 8;
    const int shortBlocks = numBlocks - rawCodewords % numBlocks;
    const int shortLen = rawCodewords / numBlocks;
    std::vector<std::vector<uint8_t>> blocks;
    const std::vector<uint8_t> divisor = rsDivisor(eccLen);
    for (int i = 0, k = 0; i < numBlocks; i++) {
        const int len = shortLen - eccLen + (i < shortBlocks ? 0 : 1);
        std::vector<uint8_t> dat(data.begin() + k, data.begin() + k + len);
        k += len;
        const std::vector<uint8_t> ec = rsRemainder(dat, divisor);
        if (i < shortBlocks) dat.push_back(0); // placeholder so all blocks are the same length when interleaving
        dat.insert(dat.end(), ec.begin(), ec.end());
        blocks.push_back(dat);
    }
    std::vector<uint8_t> all;
    for (size_t i = 0; i < blocks[0].size(); i++)
        for (size_t j = 0; j < blocks.size(); j++)
            if (i != (size_t)(shortLen - eccLen) || (int)j >= shortBlocks) all.push_back(blocks[j][i]);

    QrBuilder b(ver, ecc);
    b.drawFunctionPatterns();
    b.placeCodewords(all);

    int bestMask = 0;
    long bestPenalty = -1;
    for (int mask = 0; mask < 8; mask++) {
        b.applyMask(mask);
        b.formatBits(mask);
        const long p = b.penalty();
        if (bestPenalty < 0 || p < bestPenalty) { bestPenalty = p; bestMask = mask; }
        b.applyMask(mask); // XOR again: undo
    }
    b.applyMask(bestMask);
    b.formatBits(bestMask);

    out.size_ = b.size;
    out.modules_ = b.mod;
    return true;
}

} // namespace auth
