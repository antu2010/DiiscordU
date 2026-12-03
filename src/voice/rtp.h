// RTP + Discord's "aead_aes256_gcm_rtpsize" transport encryption, on fixed buffers.
//
// Packet = 12-byte RTP header [+ CSRCs] [+ 4-byte extension preamble, if the X bit is set] | AES-256-GCM ciphertext | 16-byte tag
// | 4-byte nonce counter. The (unencrypted) header is the AEAD's additional data; the 12-byte GCM nonce is the counter in its
// first 4 bytes, zero after. With an extension, its elements sit at the front of the DECRYPTED body (rtpsize), after which comes the
// Opus frame (or, under DAVE, the DAVE-encrypted frame).
#pragma once
#include <cstddef>
#include <cstdint>

#include <mbedtls/gcm.h>

namespace voice {

constexpr size_t kGcmTag = 16;
constexpr size_t kNonceSuffix = 4;

struct RtpHeader {
    uint8_t payloadType = 0;
    uint16_t seq = 0;
    uint32_t timestamp = 0, ssrc = 0;
    size_t headerLen = 0;    // bytes before the ciphertext (the AEAD's additional data)
    bool extension = false;
    bool padding = false;
    bool marker = false;     // the M bit: the last packet of a video frame
};

// Parses and sanity-checks an incoming datagram's header. false: not an RTP packet for us (RTCP, junk, too short).
bool parseRtp(const uint8_t* pkt, size_t len, RtpHeader& h);

class RtpCrypto {
public:
    RtpCrypto();
    ~RtpCrypto();
    RtpCrypto(const RtpCrypto&) = delete;
    RtpCrypto& operator=(const RtpCrypto&) = delete;

    bool setKey(const uint8_t key[32]);   // from SESSION_DESCRIPTION's secret_key
    void clear();
    bool ready() const { return ready_; }

    // Decrypts a received packet. On success `*payload` points into `plain` at the media frame (extension elements skipped)
    // and *payloadLen is its size. `plain` must hold at least len bytes.
    bool open(const uint8_t* pkt, size_t len, const RtpHeader& h, uint8_t* plain, const uint8_t** payload, size_t* payloadLen);

    // Builds an encrypted packet around one media frame. Returns the datagram size, 0 on failure. `out` needs n + 32 bytes.
    // RTCP (receiver feedback such as a keyframe request): in the rtpsize modes the first 8 bytes (header + sender SSRC) stay in the
    // clear as the additional data, the rest is encrypted, and the nonce counter follows, like RTP. Returns the datagram size, 0 on failure.
    size_t sealRtcp(const uint8_t* rtcp, size_t n, uint8_t* out, size_t cap);
    // Opens a received RTCP datagram (what sealRtcp makes): `plain` gets the whole RTCP packet again, header included; returns its size, 0 on
    // failure. `plain` must hold len bytes.
    size_t openRtcp(const uint8_t* pkt, size_t len, uint8_t* plain);
    size_t seal(uint8_t payloadType, uint16_t seq, uint32_t timestamp, uint32_t ssrc, const uint8_t* payload, size_t n, uint8_t* out, size_t cap, bool marker = false);
    // Like seal(), but includes a padded RFC 8285 one-byte extension block. The fixed RTP header
    // and 4-byte extension preamble are authenticated as clear RTP-size AAD; extension elements
    // are encrypted together with the media payload. extensionBytes must be a multiple of 4.
    size_t sealWithExtensions(uint8_t payloadType, uint16_t seq, uint32_t timestamp, uint32_t ssrc,
                              const uint8_t* extensionBytes, size_t extensionSize,
                              const uint8_t* payload, size_t n, uint8_t* out, size_t cap, bool marker = false);

private:
    mbedtls_gcm_context gcm_;
    bool ready_ = false;
    uint32_t nonce_ = 0;
};

} // namespace voice
