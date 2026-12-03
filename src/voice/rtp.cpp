#include "rtp.h"

#include <cstring>

namespace voice {

bool parseRtp(const uint8_t* p, size_t len, RtpHeader& h) {
    if (len < 12 + kGcmTag + kNonceSuffix) return false;
    if ((p[0] >> 6) != 2) return false;                         // RTP version 2
    const uint8_t pt = p[1] & 0x7F;
    if (pt >= 72 && pt <= 79) return false;                     // RTCP (200-207 with the top bit read as the marker)
    h.payloadType = pt;
    h.marker = (p[1] & 0x80) != 0;
    h.extension = (p[0] & 0x10) != 0;
    h.padding = (p[0] & 0x20) != 0;
    h.headerLen = 12 + (size_t)(p[0] & 0x0F) * 4 + (h.extension ? 4 : 0);
    if (len < h.headerLen + kGcmTag + kNonceSuffix) return false;
    h.seq = (uint16_t)((p[2] << 8) | p[3]);
    h.timestamp = ((uint32_t)p[4] << 24) | ((uint32_t)p[5] << 16) | ((uint32_t)p[6] << 8) | p[7];
    h.ssrc = ((uint32_t)p[8] << 24) | ((uint32_t)p[9] << 16) | ((uint32_t)p[10] << 8) | p[11];
    return true;
}

RtpCrypto::RtpCrypto() { mbedtls_gcm_init(&gcm_); }
RtpCrypto::~RtpCrypto() { mbedtls_gcm_free(&gcm_); }

bool RtpCrypto::setKey(const uint8_t key[32]) {
    mbedtls_gcm_free(&gcm_);
    mbedtls_gcm_init(&gcm_);
    ready_ = mbedtls_gcm_setkey(&gcm_, MBEDTLS_CIPHER_ID_AES, key, 256) == 0;
    nonce_ = 0;
    return ready_;
}

void RtpCrypto::clear() {
    mbedtls_gcm_free(&gcm_);
    mbedtls_gcm_init(&gcm_);
    ready_ = false;
    nonce_ = 0;
}

bool RtpCrypto::open(const uint8_t* pkt, size_t len, const RtpHeader& h, uint8_t* plain, const uint8_t** payload, size_t* payloadLen) {
    if (!ready_ || len < h.headerLen + kGcmTag + kNonceSuffix) return false;
    uint8_t iv[12] = {0};
    memcpy(iv, pkt + len - kNonceSuffix, kNonceSuffix);
    const size_t bodyLen = len - h.headerLen - kNonceSuffix;
    const size_t cipherLen = bodyLen - kGcmTag;
    const uint8_t* cipher = pkt + h.headerLen;
    if (mbedtls_gcm_auth_decrypt(&gcm_, cipherLen, iv, sizeof(iv), pkt, h.headerLen, cipher + cipherLen, kGcmTag, cipher, plain) != 0)
        return false;
    const uint8_t* media = plain;
    size_t mediaLen = cipherLen;

    // RTP padding is encrypted along with the payload in the rtpsize modes. Strip
    // it after transport decryption and before removing any decrypted extensions.
    if (h.padding) {
        if (mediaLen == 0) return false;
        const size_t paddingBytes = media[mediaLen - 1];
        if (paddingBytes == 0 || paddingBytes > mediaLen) return false;
        mediaLen -= paddingBytes;
    }

    if (h.extension) {
        const size_t extBytes = (((size_t)pkt[h.headerLen - 2] << 8) | pkt[h.headerLen - 1]) * 4;
        if (extBytes > mediaLen) return false;
        media += extBytes;
        mediaLen -= extBytes;
    }
    if (mediaLen == 0) return false;
    *payload = media;
    *payloadLen = mediaLen;
    return true;
}

size_t RtpCrypto::seal(uint8_t pt, uint16_t seq, uint32_t ts, uint32_t ssrc, const uint8_t* payload, size_t n, uint8_t* out, size_t cap, bool marker) {
    return sealWithExtensions(pt, seq, ts, ssrc, nullptr, 0, payload, n, out, cap, marker);
}

size_t RtpCrypto::sealWithExtensions(uint8_t pt, uint16_t seq, uint32_t ts, uint32_t ssrc,
                                     const uint8_t* ext, size_t extSize,
                                     const uint8_t* payload, size_t n, uint8_t* out, size_t cap, bool marker) {
    constexpr size_t kFixedHeader = 12;
    constexpr size_t kExtensionPreamble = 4;
    // The media path uses small, fixed extension sets. Keep a bounded stack buffer so
    // this function does not allocate while the realtime thread is sending packets.
    uint8_t body[1500];
    if (!ready_ || (!payload && n) || (!ext && extSize) || (extSize & 3u) != 0 || extSize > sizeof(body) || n > sizeof(body) - extSize) return 0;
    const bool hasExt = extSize != 0;
    const size_t headerLen = kFixedHeader + (hasExt ? kExtensionPreamble : 0);
    const size_t bodyLen = extSize + n;
    if (headerLen + bodyLen + kGcmTag + kNonceSuffix > cap) return 0;

    out[0] = (uint8_t)(0x80 | (hasExt ? 0x10 : 0));
    out[1] = (uint8_t)(pt | (marker ? 0x80 : 0));
    out[2] = (uint8_t)(seq >> 8);
    out[3] = (uint8_t)seq;
    out[4] = (uint8_t)(ts >> 24); out[5] = (uint8_t)(ts >> 16); out[6] = (uint8_t)(ts >> 8); out[7] = (uint8_t)ts;
    out[8] = (uint8_t)(ssrc >> 24); out[9] = (uint8_t)(ssrc >> 16); out[10] = (uint8_t)(ssrc >> 8); out[11] = (uint8_t)ssrc;
    if (hasExt) {
        // RFC 8285 one-byte profile. The preamble remains clear/authenticated in rtpsize modes;
        // the extension element bytes themselves are part of the encrypted body.
        out[12] = 0xBE; out[13] = 0xDE;
        const uint16_t words = (uint16_t)(extSize / 4);
        out[14] = (uint8_t)(words >> 8); out[15] = (uint8_t)words;
        memcpy(body, ext, extSize);
    }
    if (n) memcpy(body + extSize, payload, n);

    uint8_t iv[12] = {0};
    iv[0] = (uint8_t)(nonce_ >> 24); iv[1] = (uint8_t)(nonce_ >> 16); iv[2] = (uint8_t)(nonce_ >> 8); iv[3] = (uint8_t)nonce_;
    uint8_t* cipher = out + headerLen;
    uint8_t* tag = cipher + bodyLen;
    if (mbedtls_gcm_crypt_and_tag(&gcm_, MBEDTLS_GCM_ENCRYPT, bodyLen, iv, sizeof(iv), out, headerLen, body, cipher, kGcmTag, tag) != 0) return 0;
    memcpy(tag + kGcmTag, iv, kNonceSuffix);
    nonce_++;
    return headerLen + bodyLen + kGcmTag + kNonceSuffix;
}

size_t RtpCrypto::openRtcp(const uint8_t* pkt, size_t len, uint8_t* plain) {
    if (!ready_ || len < 8 + kGcmTag + kNonceSuffix) return 0;
    uint8_t iv[12] = {0};
    memcpy(iv, pkt + len - kNonceSuffix, kNonceSuffix);
    const size_t cipherLen = len - 8 - kNonceSuffix - kGcmTag;
    const uint8_t* cipher = pkt + 8;
    if (mbedtls_gcm_auth_decrypt(&gcm_, cipherLen, iv, sizeof(iv), pkt, 8, cipher + cipherLen, kGcmTag, cipher, plain + 8) != 0) return 0;
    memcpy(plain, pkt, 8);
    return 8 + cipherLen;
}

size_t RtpCrypto::sealRtcp(const uint8_t* rtcp, size_t n, uint8_t* out, size_t cap) {
    if (!ready_ || n < 8 || 8 + (n - 8) + kGcmTag + kNonceSuffix > cap) return 0;
    memcpy(out, rtcp, 8);
    uint8_t iv[12] = {0};
    iv[0] = (uint8_t)(nonce_ >> 24); iv[1] = (uint8_t)(nonce_ >> 16); iv[2] = (uint8_t)(nonce_ >> 8); iv[3] = (uint8_t)nonce_;
    uint8_t* cipher = out + 8;
    uint8_t* tag = cipher + (n - 8);
    if (mbedtls_gcm_crypt_and_tag(&gcm_, MBEDTLS_GCM_ENCRYPT, n - 8, iv, sizeof(iv), out, 8, rtcp + 8, cipher, kGcmTag, tag) != 0) return 0;
    memcpy(tag + kGcmTag, iv, kNonceSuffix);
    nonce_++;
    return 8 + (n - 8) + kGcmTag + kNonceSuffix;
}

} // namespace voice
