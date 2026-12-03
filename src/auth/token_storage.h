// Hardware-bound storage for the Discord token(s).
//
//   key   = SHA-256( app salt || the console's 1024-byte OTP )         (the OTP comes from libmocha: Mocha_ReadOTP)
//   file  = "WUDC" | 0x01 | IV (12, random per save) | GCM tag (16) | ciphertext        sd:/diiscordu/auth.dat
//   crypto = AES-256-GCM (mbedtls_gcm); the 5 header bytes (magic + version) are authenticated as additional data.
//
// What it protects against: somebody who ends up with the SD card contents (a zipped-up SD card, a shared homebrew kit)
// cannot read the token, because the key is derived from a secret that never leaves the console. What it does not
// protect against: other homebrew running on the same console (it can read the OTP too) -- the OTP is a hardware-bound
// key, not a password.
//
// Rules this module enforces:
//   * Only the SD card is ever touched (never mlc / slc / usb); every path is checked.
//   * The files live in sd:/diiscordu/, outside sd:/wiiu/, so zipping the wiiu folder does not carry them along.
//   * The OTP buffer, the derived key and every plaintext buffer are zeroed (mbedtls_platform_zeroize) as soon as they
//     have been used, and none of it is ever logged.
//   * When the OTP cannot be read, nothing is written: the token stays in RAM for this session, unless the user has
//     explicitly opted in to plain-text storage (Settings), which goes to sd:/diiscordu/auth.json.
//   * An sd:/otp.bin next to the encrypted file would hand over the key: bootWarnings() reports it.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "token_store.h"

namespace auth {

#ifndef DCU_SD_ROOT
#define DCU_SD_ROOT "/vol/external01"      // "sd:/" in libmocha / Aroma's naming
#endif
#ifndef DCU_TOKEN_DIR_NAME
#define DCU_TOKEN_DIR_NAME "diiscordu"     // sd:/diiscordu/ : deliberately NOT under sd:/wiiu/
#endif

constexpr size_t kOtpBytes = 1024;
constexpr size_t kKeyBytes = 32;
constexpr size_t kIvBytes = 12;
constexpr size_t kTagBytes = 16;
constexpr size_t kHeaderBytes = 5;                                          // magic + version
constexpr size_t kBlobOverhead = kHeaderBytes + kIvBytes + kTagBytes;
constexpr size_t kMaxPlaintextBytes = 64 * 1024;
constexpr uint8_t kBlobVersion = 0x01;
extern const char kBlobMagic[4];                                            // "WUDC"

// ---- the pure crypto (host-tested; no Mocha, no files) ----------------------------------------------------------

typedef int (*RandomFn)(void* ctx, unsigned char* out, size_t len);        // mbedtls_ctr_drbg_random's shape

// SHA-256(salt || otp). false on bad input.
bool deriveKey(const uint8_t* otp, size_t otpLen, uint8_t key[kKeyBytes]);
// plain -> header | IV | tag | ciphertext. A fresh random IV every call (from `rng`: the app's seeded mbedtls_ctr_drbg).
bool encryptBlob(const uint8_t key[kKeyBytes], const std::string& plain, std::vector<uint8_t>& out, RandomFn rng, void* rngCtx);
enum class BlobStatus { Ok, BadFormat, BadVersion, AuthFailed };
// Checks the format, then the tag, and only then hands out plaintext (never any on failure).
BlobStatus decryptBlob(const uint8_t key[kKeyBytes], const uint8_t* blob, size_t len, std::string& plain);

// ---- where the OTP comes from --------------------------------------------------------------------------------------

// Fills `out` (kOtpBytes) and returns true, or returns false when the OTP cannot be read.
typedef std::function<bool(uint8_t* out)> OtpReader;
// libmocha on the console (Mocha_InitLibrary / Mocha_ReadOTP / Mocha_DeInitLibrary); always false on a PC.
OtpReader consoleOtpReader();

// ---- the policy ----------------------------------------------------------------------------------------------------

struct StorageConfig {
    std::string sdRoot = DCU_SD_ROOT;
    std::string dir = DCU_TOKEN_DIR_NAME;       // below sdRoot
    std::string legacyAccountsPath;             // an old plain-text accounts.json to migrate and then wipe ("" = none)
    OtpReader readOtp;                          // empty = consoleOtpReader()
    RandomFn rng = nullptr;                     // null = the app's seeded generator (tlsconn::randomFunc)
    void* rngCtx = nullptr;
    bool allowPlaintext = false;                // the user's explicit opt-in (Settings)
};

enum class Mode { Unknown, Encrypted, PlaintextOptIn, SessionOnly };
enum class LoadStatus {
    NoData,          // nothing stored yet
    Loaded,          // accounts are in `out`
    KeyUnavailable,  // an encrypted file exists but the OTP cannot be read: nothing to load
    Corrupt,         // an encrypted file exists but does not decrypt (another console, damaged, or tampered with); left untouched
};
enum class SaveStatus {
    Saved,
    SessionOnly,     // no console key and no opt-in: nothing was written
    Failed,          // writing failed
};

class TokenStorage {
public:
    explicit TokenStorage(const StorageConfig& cfg);

    void setAllowPlaintext(bool on) { cfg_.allowPlaintext = on; }

    // Messages for the user, from what is on the card right now (an sd:/otp.bin sitting next to the encrypted file).
    std::vector<std::string> bootWarnings() const;

    // Reads the encrypted file; when there is none, the opt-in plain-text file or the legacy accounts.json, which are
    // then moved into the encrypted store (and wiped) if the console key is available.
    LoadStatus load(Accounts& out);
    // Encrypted when the console key is available; else plain text if the user opted in; else nothing (SessionOnly).
    // An empty list removes the stored files.
    SaveStatus save(const Accounts& a);

    void purgePlaintext() { removeSecret(plainPath_); }         // the user withdrew the plain-text opt-in

    Mode mode() const { return mode_; }
    bool pathsOk() const { return ok_; }                        // false: the configured location was refused, nothing is touched
    const std::string& encryptedPath() const { return encPath_; }
    const std::string& plaintextPath() const { return plainPath_; }
    std::string otpBinPath() const;

    // True when `path` is a place this module may write: under the SD card root, no "..", not an internal-storage path.
    static bool isSafeSdPath(const std::string& sdRoot, const std::string& path);

private:
    bool readKey(uint8_t key[kKeyBytes]);                       // OTP -> key; the OTP buffer is zeroed before this returns
    SaveStatus writeEncrypted(const std::string& plain, const uint8_t key[kKeyBytes]);
    bool writeFileAtomic(const std::string& path, const uint8_t* data, size_t len);
    void removeSecret(const std::string& path);                 // overwrite with zeros, then delete

    StorageConfig cfg_;
    bool ok_ = false;
    std::string dir_, encPath_, plainPath_;
    Mode mode_ = Mode::Unknown;
};

} // namespace auth
