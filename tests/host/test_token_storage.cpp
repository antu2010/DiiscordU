// Host test for auth/token_storage: the OTP-derived key, the AES-256-GCM file format, tamper detection, and the storage
// policy (SD only, outside wiiu/, session-only without a console key unless the user opted in, legacy migration).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "auth/token_storage.h"
#include "auth/token_store.h"
#include "net/tls_conn.h"

using namespace auth;

static bool otpA(uint8_t* out) { for (size_t i = 0; i < kOtpBytes; i++) out[i] = (uint8_t)(i * 7 + 3); return true; }
static bool otpB(uint8_t* out) { for (size_t i = 0; i < kOtpBytes; i++) out[i] = (uint8_t)(i * 5 + 1); return true; }
static bool otpNone(uint8_t*) { return false; }
static bool otpZeros(uint8_t* out) { memset(out, 0, kOtpBytes); return true; }
static bool otpOnes(uint8_t* out) { memset(out, 0xFF, kOtpBytes); return true; }

static std::string hex(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}
static std::vector<uint8_t> unhex(const std::string& h) {
    std::vector<uint8_t> v;
    for (size_t i = 0; i + 1 < h.size(); i += 2) v.push_back((uint8_t)strtol(h.substr(i, 2).c_str(), nullptr, 16));
    return v;
}
static std::string slurp(const std::string& path) {
    std::string s;
    if (FILE* f = fopen(path.c_str(), "rb")) { char b[512]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n); fclose(f); }
    return s;
}
static bool exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }
static void put(const std::string& path, const std::string& data) { FILE* f = fopen(path.c_str(), "wb"); fwrite(data.data(), 1, data.size(), f); fclose(f); }

static int fakeRng(void*, unsigned char* out, size_t n) { static unsigned c = 1; for (size_t i = 0; i < n; i++) out[i] = (unsigned char)(c++ * 31); return 0; }
static int failingRng(void*, unsigned char*, size_t) { return -1; }

static StorageConfig cfgFor(const std::string& root, OtpReader otp, bool plaintext = false) {
    StorageConfig c;
    c.sdRoot = root;
    c.dir = "diiscordu";
    c.readOtp = otp;
    c.allowPlaintext = plaintext;
    c.legacyAccountsPath = root + "/wiiu/apps/DiiscordU/accounts.json";
    return c;
}

static Accounts oneAccount(const char* name = "Test Alt", const char* token = "mfa.SECRET-TOKEN-0123456789") {
    Accounts a;
    addAccount(a, name, token);
    return a;
}

int main() {
    // ---- key derivation: SHA-256(salt || OTP), checked against an independent implementation (Python hashlib) ----
    uint8_t otp[kOtpBytes];
    otpA(otp);
    uint8_t key[kKeyBytes];
    CHECK(deriveKey(otp, sizeof(otp), key));
    CHECK_STR(hex(key, kKeyBytes), "746f128dd818525d9194530812a9f13845bf1e9125ea779f1d88786ff71b4e60");
    CHECK(!deriveKey(otp, 1023, key));   // the OTP is exactly 1024 bytes
    CHECK(!deriveKey(nullptr, kOtpBytes, key));

    // ---- file format: "WUDC" | 0x01 | IV(12) | tag(16) | ciphertext, AAD = the first 5 bytes (vector made with Python's AESGCM) ----
    const std::string plain = R"({"accounts":[{"name":"a","token":"tok"}],"last":0})";
    const std::vector<uint8_t> vec = unhex("5755444301000102030405060708090a0b3ba08696e7dda4fa7e120d6fa348c005855d164f361cefc50758c4d9d5f59134dbed425bbd121c8ff84cadcf982916c37331e7e25d98cd881ec479cd455f61ca8f4b");
    {
        std::string out;
        CHECK(decryptBlob(key, vec.data(), vec.size(), out) == BlobStatus::Ok);
        CHECK_STR(out, plain);
    }
    // ---- encrypt / decrypt round trip, layout, fresh IV every time ----
    std::vector<uint8_t> b1, b2;
    CHECK(encryptBlob(key, plain, b1, &tlsconn::randomFunc, nullptr));
    CHECK(encryptBlob(key, plain, b2, &tlsconn::randomFunc, nullptr));
    CHECK_EQ(b1.size(), kBlobOverhead + plain.size());
    CHECK(memcmp(b1.data(), "WUDC", 4) == 0 && b1[4] == 0x01);
    CHECK(memcmp(b1.data() + 5, b2.data() + 5, kIvBytes) != 0);                 // a new IV per save
    CHECK(b1 != b2);
    CHECK(std::string(b1.begin() + kBlobOverhead, b1.end()).find("tok") == std::string::npos);   // not plaintext
    {
        std::string out;
        CHECK(decryptBlob(key, b1.data(), b1.size(), out) == BlobStatus::Ok && out == plain);
        // the wrong console: a different OTP gives a different key, and the tag does not verify
        uint8_t otp2[kOtpBytes], key2[kKeyBytes];
        otpB(otp2);
        CHECK(deriveKey(otp2, sizeof(otp2), key2) && memcmp(key, key2, kKeyBytes) != 0);
        CHECK(decryptBlob(key2, b1.data(), b1.size(), out) == BlobStatus::AuthFailed);
        CHECK(out.empty());   // no plaintext is ever handed out on failure
        // any flipped bit anywhere fails: magic, version, IV, tag, ciphertext
        for (size_t i = 0; i < b1.size(); i++) {
            std::vector<uint8_t> t = b1;
            t[i] ^= 0x01;
            const BlobStatus s = decryptBlob(key, t.data(), t.size(), out);
            CHECK(s != BlobStatus::Ok);
            CHECK(out.empty());
        }
        // truncated / garbage
        CHECK(decryptBlob(key, b1.data(), kBlobOverhead - 1, out) == BlobStatus::BadFormat);
        CHECK(decryptBlob(key, b1.data(), 0, out) == BlobStatus::BadFormat);
        std::vector<uint8_t> v2 = b1;
        v2[4] = 0x02;
        CHECK(decryptBlob(key, v2.data(), v2.size(), out) == BlobStatus::BadVersion);
        // empty plaintext is representable
        std::vector<uint8_t> e;
        CHECK(encryptBlob(key, "", e, &tlsconn::randomFunc, nullptr) && e.size() == kBlobOverhead);
        CHECK(decryptBlob(key, e.data(), e.size(), out) == BlobStatus::Ok && out.empty());
    }
    CHECK(!encryptBlob(key, plain, b1, &failingRng, nullptr) && b1.empty());   // no randomness, no ciphertext
    CHECK(!encryptBlob(key, std::string(kMaxPlaintextBytes + 1, 'x'), b1, &tlsconn::randomFunc, nullptr));

    // ---- paths: SD only, never internal storage, never wiiu/ ----
    CHECK(TokenStorage::isSafeSdPath("/vol/external01", "/vol/external01/diiscordu/auth.dat"));
    CHECK(!TokenStorage::isSafeSdPath("/vol/external01", "/vol/external01/../x/auth.dat"));
    CHECK(!TokenStorage::isSafeSdPath("/vol/external01", "/vol/storage_mlc01/usr/auth.dat"));
    CHECK(!TokenStorage::isSafeSdPath("/vol/external01", "/vol/external01x/auth.dat"));
    CHECK(!TokenStorage::isSafeSdPath("/vol/external01", "/tmp/auth.dat"));
    CHECK(!TokenStorage::isSafeSdPath("/vol/storage_mlc01", "/vol/storage_mlc01/diiscordu/auth.dat"));
    CHECK(!TokenStorage::isSafeSdPath("/mnt/mlc", "/mnt/mlc/diiscordu/auth.dat"));
    {
        TokenStorage ts(cfgFor("/vol/storage_mlc01", otpA));   // an internal-storage root is refused outright
        CHECK(!ts.pathsOk());
        CHECK(ts.save(oneAccount()) == SaveStatus::Failed);
        StorageConfig w = cfgFor("/tmp", otpA);
        w.dir = "wiiu/apps/DiiscordU";                          // inside the wiiu folder: refused
        CHECK(!TokenStorage(w).pathsOk());
        StorageConfig dots = cfgFor("/tmp", otpA);
        dots.dir = "../etc";
        CHECK(!TokenStorage(dots).pathsOk());
    }

    // ---- the policy, on a temp "SD card" ----
    char tmpl[] = "/tmp/dcu_tokstore_XXXXXX";
    const std::string root = mkdtemp(tmpl) ? tmpl : "";
    CHECK(!root.empty());
    const std::string encFile = root + "/diiscordu/auth.dat", plainFile = root + "/diiscordu/auth.json";
    const std::string legacy = root + "/wiiu/apps/DiiscordU/accounts.json";
    const std::string tokenText = "mfa.SECRET-TOKEN-0123456789";

    {   // save with a console key: sealed, readable back, nothing in plain text anywhere
        TokenStorage ts(cfgFor(root, otpA));
        CHECK(ts.pathsOk());
        CHECK(ts.save(oneAccount()) == SaveStatus::Saved);
        CHECK(ts.mode() == Mode::Encrypted);
        const std::string raw = slurp(encFile);
        CHECK(raw.compare(0, 4, "WUDC") == 0 && (uint8_t)raw[4] == 1);
        CHECK(raw.find(tokenText) == std::string::npos && raw.find("Test Alt") == std::string::npos);
        CHECK(!exists(plainFile) && !exists(encFile + ".tmp"));
        Accounts back;
        TokenStorage rd(cfgFor(root, otpA));
        CHECK(rd.load(back) == LoadStatus::Loaded && back.list.size() == 1 && back.list[0].token == tokenText && back.list[0].name == "Test Alt");
        // a second save uses a new IV
        const std::string iv1 = raw.substr(5, kIvBytes);
        CHECK(ts.save(oneAccount()) == SaveStatus::Saved);
        CHECK(slurp(encFile).substr(5, kIvBytes) != iv1);
    }
    {   // another console cannot read it, and the file is left alone
        const std::string before = slurp(encFile);
        Accounts back;
        TokenStorage other(cfgFor(root, otpB));
        CHECK(other.load(back) == LoadStatus::Corrupt && back.list.empty());
        CHECK_STR(slurp(encFile), before);
        // no console key at all: nothing to load, and nothing is overwritten by a save
        TokenStorage nokey(cfgFor(root, otpNone));
        CHECK(nokey.load(back) == LoadStatus::KeyUnavailable && nokey.mode() == Mode::SessionOnly);
        CHECK(nokey.save(oneAccount("x", "y")) == SaveStatus::SessionOnly);
        CHECK_STR(slurp(encFile), before);
        // a blank or all-ones "OTP" is a failed read, not a key
        CHECK(TokenStorage(cfgFor(root, otpZeros)).load(back) == LoadStatus::KeyUnavailable);
        CHECK(TokenStorage(cfgFor(root, otpOnes)).load(back) == LoadStatus::KeyUnavailable);
    }
    {   // a damaged file is reported, not loaded
        std::string raw = slurp(encFile);
        raw[raw.size() - 1] ^= 0x40;
        put(encFile, raw);
        Accounts back;
        CHECK(TokenStorage(cfgFor(root, otpA)).load(back) == LoadStatus::Corrupt && back.list.empty());
        put(encFile, "not an encrypted file at all");
        CHECK(TokenStorage(cfgFor(root, otpA)).load(back) == LoadStatus::Corrupt);
    }
    {   // signing out of everything removes the files
        TokenStorage ts(cfgFor(root, otpA));
        CHECK(ts.save(oneAccount()) == SaveStatus::Saved && exists(encFile));
        CHECK(ts.save(Accounts()) == SaveStatus::Saved);
        CHECK(!exists(encFile) && !exists(plainFile));
        Accounts back;
        CHECK(ts.load(back) == LoadStatus::NoData);
    }
    {   // no console key and no opt-in: RAM only, NOTHING written
        TokenStorage ts(cfgFor(root, otpNone));
        CHECK(ts.save(oneAccount()) == SaveStatus::SessionOnly && ts.mode() == Mode::SessionOnly);
        CHECK(!exists(encFile) && !exists(plainFile));
        // ... until the user opts in to plain text
        ts.setAllowPlaintext(true);
        CHECK(ts.save(oneAccount()) == SaveStatus::Saved && ts.mode() == Mode::PlaintextOptIn);
        CHECK(exists(plainFile) && !exists(encFile));
        CHECK(slurp(plainFile).find(tokenText) != std::string::npos);
        Accounts back;
        CHECK(TokenStorage(cfgFor(root, otpNone, true)).load(back) == LoadStatus::Loaded && back.list.size() == 1);
        // withdrawing the opt-in wipes the plain copy
        ts.purgePlaintext();
        CHECK(!exists(plainFile));
        // a plain-text copy is upgraded as soon as the console key is available
        ts.setAllowPlaintext(true);
        CHECK(ts.save(oneAccount()) == SaveStatus::Saved && exists(plainFile));
        TokenStorage up(cfgFor(root, otpA));
        CHECK(up.load(back) == LoadStatus::Loaded && back.list[0].token == tokenText);
        CHECK(exists(encFile) && !exists(plainFile));
        CHECK(slurp(encFile).find(tokenText) == std::string::npos);
        TokenStorage(cfgFor(root, otpA)).save(Accounts());
    }
    {   // legacy sd:/wiiu/.../accounts.json: moved into the sealed file, and wiped
        system(("mkdir -p " + root + "/wiiu/apps/DiiscordU").c_str());
        CHECK(save(legacy, oneAccount()));
        CHECK(exists(legacy));
        Accounts back;
        TokenStorage ts(cfgFor(root, otpA));
        CHECK(ts.load(back) == LoadStatus::Loaded && back.list.size() == 1 && back.list[0].token == tokenText);
        CHECK(!exists(legacy) && exists(encFile) && ts.mode() == Mode::Encrypted);
        TokenStorage(cfgFor(root, otpA)).save(Accounts());
        // without a console key it is loaded for this session but left where it is (deleting it would lose the login)
        CHECK(save(legacy, oneAccount()));
        TokenStorage nokey(cfgFor(root, otpNone));
        CHECK(nokey.load(back) == LoadStatus::Loaded && back.list.size() == 1);
        CHECK(exists(legacy) && !exists(encFile) && !exists(plainFile) && nokey.mode() == Mode::SessionOnly);
        // with the opt-in it goes to sd:/diiscordu/auth.json and the wiiu copy is removed
        TokenStorage opted(cfgFor(root, otpNone, true));
        CHECK(opted.load(back) == LoadStatus::Loaded);
        CHECK(!exists(legacy) && exists(plainFile));
        remove(plainFile.c_str());
    }
    {   // an sd:/otp.bin next to the sealed file is called out
        TokenStorage ts(cfgFor(root, otpA));
        CHECK(ts.bootWarnings().empty());
        put(root + "/otp.bin", "x");
        const std::vector<std::string> w = ts.bootWarnings();
        CHECK(w.size() == 1 && w[0].find("otp.bin") != std::string::npos);
        remove((root + "/otp.bin").c_str());
    }
    {   // the RNG must work: a failing generator means nothing is written
        StorageConfig c = cfgFor(root, otpA);
        c.rng = &failingRng;
        TokenStorage ts(c);
        CHECK(ts.save(oneAccount()) == SaveStatus::Failed && !exists(encFile));
        c.rng = &fakeRng;
        CHECK(TokenStorage(c).save(oneAccount()) == SaveStatus::Saved);
    }
    // accounts JSON: bounds
    {
        Accounts out;
        CHECK(!parseAccounts("not json", out) && out.list.empty());
        CHECK(!parseAccounts(R"({"accounts":[{"name":"n"},{"token":5}]})", out));            // no usable token
        CHECK(parseAccounts(R"({"accounts":[{"token":"t1"},{"name":"b","token":"t2"}],"last":7})", out) && out.last == 0 && out.list[0].name == "Account");
        const std::string longTok(5000, 'a');
        CHECK(parseAccounts(R"({"accounts":[{"name":"n","token":")" + longTok + R"("}]})", out) && out.list[0].token.size() <= 512);
    }
    system(("rm -rf " + root).c_str());
    return check::finish("test_token_storage");
}
