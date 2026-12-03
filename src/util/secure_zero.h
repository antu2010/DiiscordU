// Wipes memory in a way the optimiser may not remove (Mbed TLS's mbedtls_platform_zeroize), for keys, the console OTP
// and plaintext tokens.
#pragma once
#include <cstddef>
#include <string>
#include <vector>

#include "mbedtls/platform_util.h"

namespace dcu {

inline void secureZero(void* p, size_t n) {
    if (p && n) mbedtls_platform_zeroize(p, n);
}
// Zeroes the string's whole buffer (capacity, not only size) and empties it.
inline void secureZero(std::string& s) {
    if (!s.empty()) mbedtls_platform_zeroize(&s[0], s.size());
    s.clear();
}
inline void secureZero(std::vector<unsigned char>& v) {
    if (!v.empty()) mbedtls_platform_zeroize(v.data(), v.size());
    v.clear();
}

} // namespace dcu
