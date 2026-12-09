// The RSA part of QR login: Discord's remote-auth gateway wants an RSA-2048 public key (SubjectPublicKeyInfo, base64),
// sends back values encrypted with it (RSA-OAEP, SHA-256 for both the hash and MGF1), and the QR login finishes with the
// account token encrypted the same way. Built on the vendored Mbed TLS (key generation + OAEP enabled in its config.h).
//
// DER is written by hand here: the vendored Mbed TLS is trimmed and has no pkwrite.c.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct mbedtls_rsa_context;

namespace auth {

class RsaKey {
public:
    RsaKey();
    ~RsaKey();
    RsaKey(const RsaKey&) = delete;
    RsaKey& operator=(const RsaKey&) = delete;

    bool valid() const { return valid_; }
    // Slow on a console (seconds to a minute or two for 2048 bits): run it on a worker thread.
    // `progress` is told about every stage BEFORE it starts ("searching for prime p ..."), so that a log shows exactly where
    // things stopped if the console dies in the middle. `cancelled` is polled between stages.
    bool generate(int bits, std::string& error, const std::function<void(const std::string&)>& progress = nullptr,
                  const std::function<bool()>& cancelled = nullptr);

    // PKCS#1 RSAPrivateKey DER, so a key can be kept on the SD card and not regenerated every time.
    std::vector<unsigned char> privateDer() const;
    bool loadPrivateDer(const unsigned char* der, size_t len, std::string& error);

    // SubjectPublicKeyInfo DER, and the same as base64 (what "encoded_public_key" carries).
    std::vector<unsigned char> publicKeyDer() const;
    std::string publicKeyBase64() const;
    // base64url(SHA-256(SubjectPublicKeyInfo DER)): the fingerprint Discord puts in the QR link. Checking that the one Discord
    // sends equals this proves it saw our key, unaltered.
    std::string publicKeyFingerprint() const;

    // base64 (standard) -> RSA-OAEP-SHA256 decrypt.
    // Encrypts a made-up message to our own public half and decrypts it again: tells a broken key / broken maths on this machine
    // apart from "Discord sent something we cannot read". `info` gets "2048 bits" or the failing step.
    bool selfTest(std::string& info) const;
    size_t bits() const;
    // Which OAEP hash opened the last message decryptBase64 succeeded on: "sha256" (documented) or "sha1" (fallback). For the log.
    const std::string& lastHash() const { return lastHash_; }
    bool decryptBase64(const std::string& b64, std::string& plain, std::string& error) const;

private:
    std::unique_ptr<mbedtls_rsa_context> rsa_;
    bool valid_ = false;
    mutable std::string lastHash_;
};

// The RSA key QR sign-in uses unless the SD card has its own (qr_key.der). Shipped with the app, so there is nothing to
// generate on the console: see tools/make_qr_key.py for why that is fine.
bool loadDefaultQrKey(RsaKey& key, std::string& error);

// base64url without padding of SHA-256(data) (a fingerprint).
std::string sha256Base64Url(const std::string& data);
// base64url without padding of the bytes themselves: the "nonce proof" is the decrypted nonce in this encoding (NOT a hash of it).
std::string base64UrlNoPad(const std::string& data);
bool base64Decode(const std::string& b64, std::string& out);

} // namespace auth
