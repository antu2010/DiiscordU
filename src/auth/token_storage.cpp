#include "token_storage.h"

#include <cstdio>
#include <cstring>

#include <sys/stat.h>

#include "mbedtls/gcm.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"

#include "../net/tls_conn.h"
#include "../util/json_safe.h"
#include "../util/log.h"
#include "../util/secure_zero.h"

#ifdef __WIIU__
#include <mocha/mocha.h>
#endif

namespace auth {

const char kBlobMagic[4] = {'W', 'U', 'D', 'C'};

namespace {

// App-specific salt: keeps this key different from anything else that might hash the same OTP.
const unsigned char kSalt[] = "DiiscordU/token-store/v1/aes-256-gcm";

std::string lowerCopy(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

bool containsAny(const std::string& hay, std::initializer_list<const char*> needles) {
    for (const char* n : needles)
        if (hay.find(n) != std::string::npos) return true;
    return false;
}

void makeDirs(const std::string& path) {
    for (size_t i = 1; i <= path.size(); i++)
        if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0777);
}

bool fileExists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

// The whole file, up to `maxBytes` + 1 (so the caller can tell "too big"). false = cannot open.
bool readFile(const std::string& path, std::vector<uint8_t>& out, size_t maxBytes) {
    out.clear();
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    uint8_t buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        out.insert(out.end(), buf, buf + n);
        if (out.size() > maxBytes) break;
    }
    dcu::secureZero(buf, sizeof(buf));
    fclose(f);
    return true;
}

} // namespace

// ---------------------------------------------------------------------------------------------------- crypto

bool deriveKey(const uint8_t* otp, size_t otpLen, uint8_t key[kKeyBytes]) {
    if (!otp || otpLen != kOtpBytes || !key) return false;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool ok = mbedtls_sha256_starts_ret(&sha, 0) == 0 &&
              mbedtls_sha256_update_ret(&sha, kSalt, sizeof(kSalt) - 1) == 0 &&
              mbedtls_sha256_update_ret(&sha, otp, otpLen) == 0 &&
              mbedtls_sha256_finish_ret(&sha, key) == 0;
    mbedtls_sha256_free(&sha); // zeroes the context
    if (!ok) dcu::secureZero(key, kKeyBytes);
    return ok;
}

bool encryptBlob(const uint8_t key[kKeyBytes], const std::string& plain, std::vector<uint8_t>& out, RandomFn rng, void* rngCtx) {
    out.clear();
    if (!key || !rng || plain.size() > kMaxPlaintextBytes) return false;
    out.assign(kBlobOverhead + plain.size(), 0);
    uint8_t* header = out.data();
    uint8_t* iv = header + kHeaderBytes;
    uint8_t* tag = iv + kIvBytes;
    uint8_t* ct = tag + kTagBytes;
    memcpy(header, kBlobMagic, 4);
    header[4] = kBlobVersion;
    // A fresh IV for every save: never reuse an IV under the same key.
    if (rng(rngCtx, iv, kIvBytes) != 0) { out.clear(); return false; }

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
              mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, plain.size(), iv, kIvBytes, header, kHeaderBytes,
                                        (const unsigned char*)plain.data(), ct, kTagBytes, tag) == 0;
    mbedtls_gcm_free(&gcm); // zeroes the key schedule
    if (!ok) out.clear();
    return ok;
}

BlobStatus decryptBlob(const uint8_t key[kKeyBytes], const uint8_t* blob, size_t len, std::string& plain) {
    plain.clear();
    if (!blob || len < kBlobOverhead || len - kBlobOverhead > kMaxPlaintextBytes || memcmp(blob, kBlobMagic, 4) != 0) return BlobStatus::BadFormat;
    if (blob[4] != kBlobVersion) return BlobStatus::BadVersion;
    const uint8_t* header = blob;
    const uint8_t* iv = blob + kHeaderBytes;
    const uint8_t* tag = iv + kIvBytes;
    const uint8_t* ct = tag + kTagBytes;
    const size_t n = len - kBlobOverhead;

    std::vector<unsigned char> buf(n ? n : 1, 0);
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc == 0) rc = mbedtls_gcm_auth_decrypt(&gcm, n, iv, kIvBytes, header, kHeaderBytes, tag, kTagBytes, ct, buf.data());
    mbedtls_gcm_free(&gcm);
    if (rc != 0) {
        dcu::secureZero(buf);
        return BlobStatus::AuthFailed;
    }
    plain.assign((const char*)buf.data(), n);
    dcu::secureZero(buf);
    return BlobStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------- the OTP

OtpReader consoleOtpReader() {
#ifdef __WIIU__
    return [](uint8_t* out) {
        if (Mocha_InitLibrary() != MOCHA_RESULT_SUCCESS) return false;
        WiiUConsoleOTP otp;
        static_assert(sizeof(WiiUConsoleOTP) == kOtpBytes, "the console OTP is 1024 bytes");
        const bool ok = Mocha_ReadOTP(&otp) == MOCHA_RESULT_SUCCESS;
        if (ok) memcpy(out, &otp, kOtpBytes);
        dcu::secureZero(&otp, sizeof(otp));
        Mocha_DeInitLibrary();
        return ok;
    };
#else
    return [](uint8_t*) { return false; };   // no console, no OTP
#endif
}

// ---------------------------------------------------------------------------------------------------- the policy

bool TokenStorage::isSafeSdPath(const std::string& sdRoot, const std::string& path) {
    if (sdRoot.empty() || path.size() <= sdRoot.size() || path.compare(0, sdRoot.size(), sdRoot) != 0 || path[sdRoot.size()] != '/') return false;
    if (path.find("..") != std::string::npos || path.find('\\') != std::string::npos) return false;
    // Never internal storage (or the SLC / USB drives), whatever the root says.
    const std::string low = lowerCopy(path);
    if (containsAny(low, {"mlc", "storage_slc", "storage_usb", "/slc", "/vol/system", "/vol/storage"})) return false;
#ifdef __WIIU__
    // On the console the SD card has exactly two names.
    if (path.compare(0, 16, "/vol/external01/") != 0 && path.compare(0, 4, "sd:/") != 0) return false;
#endif
    return true;
}

TokenStorage::TokenStorage(const StorageConfig& cfg) : cfg_(cfg) {
    if (!cfg_.readOtp) cfg_.readOtp = consoleOtpReader();
    if (!cfg_.rng) cfg_.rng = &tlsconn::randomFunc;
    while (cfg_.sdRoot.size() > 1 && cfg_.sdRoot.back() == '/') cfg_.sdRoot.pop_back();
    dir_ = cfg_.sdRoot + "/" + cfg_.dir;
    encPath_ = dir_ + "/auth.dat";
    plainPath_ = dir_ + "/auth.json";
    // A directory under sd:/wiiu/ would travel with a zipped wiiu folder: refuse that place too.
    ok_ = !cfg_.dir.empty() && isSafeSdPath(cfg_.sdRoot, encPath_) && isSafeSdPath(cfg_.sdRoot, plainPath_) &&
          lowerCopy(cfg_.dir).compare(0, 4, "wiiu") != 0;
    if (!ok_) dcu::logf("token storage: refusing the configured location (it must be on the SD card, outside wiiu/)");
}

std::string TokenStorage::otpBinPath() const { return cfg_.sdRoot + "/otp.bin"; }

std::vector<std::string> TokenStorage::bootWarnings() const {
    std::vector<std::string> w;
    if (fileExists(otpBinPath()))
        w.push_back("sd:/otp.bin is on your SD card. Move it off the card (to your PC): it is the key to your encrypted login, "
                    "and anyone with the card could decrypt it.");
    return w;
}

bool TokenStorage::readKey(uint8_t key[kKeyBytes]) {
    uint8_t otp[kOtpBytes];
    memset(otp, 0, sizeof(otp));
    bool ok = cfg_.readOtp && cfg_.readOtp(otp);
    if (ok) {
        // A blank or all-ones buffer is not an OTP (a failed read that still reported success): never derive from it.
        bool allZero = true, allOnes = true;
        for (uint8_t b : otp) { if (b != 0x00) allZero = false; if (b != 0xFF) allOnes = false; }
        ok = !allZero && !allOnes;
    }
    if (ok) ok = deriveKey(otp, sizeof(otp), key);
    mbedtls_platform_zeroize(otp, sizeof(otp)); // the raw OTP never stays in RAM
    return ok;
}

bool TokenStorage::writeFileAtomic(const std::string& path, const uint8_t* data, size_t len) {
    if (!ok_ || !isSafeSdPath(cfg_.sdRoot, path)) return false;
    makeDirs(dir_);
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    bool ok = false;
    if (f) {
        ok = fwrite(data, 1, len, f) == len;
        ok = (fclose(f) == 0) && ok;
    }
    if (!ok) { remove(tmp.c_str()); return false; }
    if (rename(tmp.c_str(), path.c_str()) != 0) {   // some FAT layers will not rename over an existing file
        remove(path.c_str());
        if (rename(tmp.c_str(), path.c_str()) != 0) { remove(tmp.c_str()); return false; }
    }
    return true;
}

void TokenStorage::removeSecret(const std::string& path) {
    // Only paths this module owns (or the legacy file it was configured to migrate).
    const bool mine = path == encPath_ || path == plainPath_ || (!cfg_.legacyAccountsPath.empty() && path == cfg_.legacyAccountsPath);
    if (!mine || !fileExists(path)) return;
    struct stat st;
    if (stat(path.c_str(), &st) == 0 && st.st_size > 0 && st.st_size <= (long long)(1 << 20)) {
        if (FILE* f = fopen(path.c_str(), "r+b")) {   // best effort: FAT may still keep the old clusters, but not the text
            uint8_t zeros[256];
            memset(zeros, 0, sizeof(zeros));
            long long left = st.st_size;
            while (left > 0) {
                const size_t n = left > (long long)sizeof(zeros) ? sizeof(zeros) : (size_t)left;
                if (fwrite(zeros, 1, n, f) != n) break;
                left -= (long long)n;
            }
            fclose(f);
        }
    }
    remove(path.c_str());
}

SaveStatus TokenStorage::writeEncrypted(const std::string& plain, const uint8_t key[kKeyBytes]) {
    std::vector<uint8_t> blob;
    if (!encryptBlob(key, plain, blob, cfg_.rng, cfg_.rngCtx)) return SaveStatus::Failed;
    return writeFileAtomic(encPath_, blob.data(), blob.size()) ? SaveStatus::Saved : SaveStatus::Failed;
}

SaveStatus TokenStorage::save(const Accounts& a) {
    if (!ok_) return SaveStatus::Failed;
    if (a.list.empty()) {   // signed out of everything: nothing is kept
        removeSecret(encPath_);
        removeSecret(plainPath_);
        removeSecret(cfg_.legacyAccountsPath);
        return SaveStatus::Saved;
    }
    std::string plain = serializeAccounts(a);
    uint8_t key[kKeyBytes];
    SaveStatus result;
    if (readKey(key)) {
        result = writeEncrypted(plain, key);
        mbedtls_platform_zeroize(key, sizeof(key));
        if (result == SaveStatus::Saved) {
            mode_ = Mode::Encrypted;
            removeSecret(plainPath_);                 // an earlier opt-in or a legacy copy is no longer needed
            removeSecret(cfg_.legacyAccountsPath);
        }
    } else if (cfg_.allowPlaintext) {
        dcu::logf("token storage: no console key, saving PLAIN TEXT as the user opted in");
        result = writeFileAtomic(plainPath_, (const uint8_t*)plain.data(), plain.size()) ? SaveStatus::Saved : SaveStatus::Failed;
        if (result == SaveStatus::Saved) {
            mode_ = Mode::PlaintextOptIn;
            removeSecret(cfg_.legacyAccountsPath);
        }
    } else {
        dcu::logf("token storage: no console key; the login is kept for this session only");
        mode_ = Mode::SessionOnly;
        result = SaveStatus::SessionOnly;
    }
    dcu::secureZero(plain);
    return result;
}

LoadStatus TokenStorage::load(Accounts& out) {
    out = Accounts();
    if (!ok_) return LoadStatus::NoData;

    std::vector<uint8_t> blob;
    if (readFile(encPath_, blob, kMaxPlaintextBytes + kBlobOverhead)) {
        uint8_t key[kKeyBytes];
        if (!readKey(key)) {
            dcu::logf("token storage: an encrypted login exists but the console key cannot be read");
            mode_ = Mode::SessionOnly;
            return LoadStatus::KeyUnavailable;
        }
        std::string plain;
        const BlobStatus st = decryptBlob(key, blob.data(), blob.size(), plain);
        mbedtls_platform_zeroize(key, sizeof(key));
        if (st != BlobStatus::Ok) {
            dcu::logf("token storage: the encrypted login does not decrypt (%s)", st == BlobStatus::AuthFailed ? "wrong console or damaged" : "unknown format");
            return LoadStatus::Corrupt;
        }
        const bool parsed = parseAccounts(plain, out);
        dcu::secureZero(plain);
        mode_ = Mode::Encrypted;
        return parsed ? LoadStatus::Loaded : LoadStatus::NoData;
    }

    // No encrypted file: an opt-in plain-text copy, or the old accounts.json of earlier versions.
    for (const std::string& path : {plainPath_, cfg_.legacyAccountsPath}) {
        if (path.empty() || !fileExists(path)) continue;
        std::vector<uint8_t> raw;
        if (!readFile(path, raw, djson::kMaxSmallPayload)) continue;
        std::string text(raw.begin(), raw.end());
        dcu::secureZero(raw);
        const bool parsed = parseAccounts(text, out);
        dcu::secureZero(text);
        if (!parsed) continue;
        dcu::logf("token storage: found a plain-text login (%s); moving it to the encrypted store if the console key is available",
                  path == plainPath_ ? "opt-in file" : "old accounts.json");
        save(out);   // encrypts + wipes the old file, or leaves it be when there is no key and no opt-in
        return LoadStatus::Loaded;
    }
    return LoadStatus::NoData;
}

} // namespace auth
