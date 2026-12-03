// Writes QR codes for many texts / levels to a file; qr_verify.py decodes them with OpenCV and compares. This binary
// itself checks sizes, capacity limits and the finder patterns.
#include "check.h"
#include "auth/qr_code.h"

#include <cstdio>
#include <string>

using auth::QrCode;

static std::string hex(const std::string& s) {
    static const char* d = "0123456789abcdef";
    std::string o;
    for (unsigned char c : s) { o += d[c >> 4]; o += d[c & 15]; }
    return o.empty() ? "-" : o;
}

int main(int argc, char** argv) {
    const char* outPath = argc > 1 ? argv[1] : nullptr;
    FILE* f = outPath ? fopen(outPath, "w") : nullptr;

    std::vector<std::string> texts = {"A", "hello", "https://discord.com/ra/aBcDeFgHiJkLmNoPqRsTuVwXyZ0123456789-_abcdefghi",
                                      "https://discord.com/ra/short", "The quick brown fox jumps over the lazy dog 0123456789"};
    unsigned x = 12345;
    for (int len = 1; len <= 300; len += 7) {          // many lengths: every version 1-10 is crossed for both levels
        std::string s;
        for (int i = 0; i < len; i++) {
            x = x * 1664525u + 1013904223u;
            s += (char)(33 + (x >> 24) % 90);
        }
        texts.push_back(s);
    }
    int encoded = 0, tooLong = 0;
    int maxVer[2] = {0, 0};
    for (const std::string& t : texts) {
        for (int e = 0; e < 2; e++) {
            QrCode qr;
            if (!QrCode::encode(t, (QrCode::Ecc)e, qr)) { tooLong++; continue; }
            encoded++;
            if (qr.version() > maxVer[e]) maxVer[e] = qr.version();
            CHECK_EQ(qr.size(), qr.version() * 4 + 17);
            // finder pattern corners: the 7x7 rings must be there
            for (int d = 0; d < 7; d++) {
                CHECK(qr.dark(d, 0) && qr.dark(0, d) && qr.dark(6, d) && qr.dark(d, 6));
                CHECK(qr.dark(qr.size() - 1 - d, 0) && qr.dark(0, qr.size() - 1 - d));
            }
            CHECK(!qr.dark(7, 0) && !qr.dark(0, 7)); // separator
            CHECK(qr.dark(8, qr.size() - 8));        // the always-dark module
            if (f) {
                fprintf(f, "%d %s %d\n", e, hex(t).c_str(), qr.size());
                for (int y = 0; y < qr.size(); y++) {
                    for (int xx = 0; xx < qr.size(); xx++) fputc(qr.dark(xx, y) ? '1' : '0', f);
                    fputc('\n', f);
                }
            }
        }
    }
    if (f) fclose(f);
    CHECK(encoded > 40);
    CHECK_EQ(maxVer[0], 10); // L reaches version 10, and
    CHECK_EQ(maxVer[1], 10); // so does M
    CHECK(tooLong > 0);      // and the longest ones are refused rather than mangled
    // the real thing: the link QR login shows is a version 4 or 5 code at level L
    QrCode link;
    CHECK(QrCode::encode("https://discord.com/ra/aBcDeFgHiJkLmNoPqRsTuVwXyZ0123456789-_abcdefghi", QrCode::Low, link));
    CHECK(link.version() >= 4 && link.version() <= 6);
    return check::finish("test_qr");
}
