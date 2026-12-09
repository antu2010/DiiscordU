// RSA for QR login. Phase "gen": make a key, write its public key (SPKI base64) and private DER; rsa_check.py (using the
// `cryptography` library) validates both encodings and encrypts messages with RSA-OAEP-SHA256 to our public key.
// Phase "check": decrypt them, reload the saved private key, and check the nonce proof.
#include "check.h"
#include "auth/rsa_oaep.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

static std::string slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const std::string phase = argv[1], dir = argv[2];
    std::string err;
    if (phase == "gen") {
        auth::RsaKey key;
        CHECK(!key.valid());
        CHECK(key.generate(2048, err));
        CHECK(key.valid());
        const std::string pub = key.publicKeyBase64();
        CHECK(pub.size() > 300);
        const auto der = key.privateDer();
        CHECK(der.size() > 1000);
        std::ofstream(dir + "/pub.b64") << pub;
        auth::RsaKey builtin;
        CHECK(auth::loadDefaultQrKey(builtin, err));
        CHECK(builtin.valid() && builtin.publicKeyBase64().size() > 300);
        std::ofstream(dir + "/default_pub.b64") << builtin.publicKeyBase64();
        std::ofstream(dir + "/priv.der", std::ios::binary).write((const char*)der.data(), (std::streamsize)der.size());
        return check::finish("test_rsa gen");
    }
    // check
    const auto derStr = slurp(dir + "/priv.der");
    auth::RsaKey key;
    CHECK(key.loadPrivateDer((const unsigned char*)derStr.data(), derStr.size(), err));
    CHECK_STR(key.publicKeyBase64(), slurp(dir + "/pub.b64")); // the reloaded key is the same key
    std::string plain;
    CHECK(key.selfTest(err));
    CHECK(key.decryptBase64(slurp(dir + "/msg1.b64"), plain, err));
    CHECK_STR(plain, "42:0:abcdef:Test Alt");
    CHECK(key.decryptBase64(slurp(dir + "/msg2.b64"), plain, err));
    CHECK_STR(plain, "a-fairly-long-token.with.dots_and-dashes-0123456789abcdefghijklmnopqrstuvwxyz");
    CHECK_STR(key.lastHash(), "sha256");
    CHECK(key.decryptBase64(slurp(dir + "/msg4.b64"), plain, err));            // the SHA-1 fallback
    CHECK_STR(plain, "sha1-flavoured");
    CHECK_STR(key.lastHash(), "sha1");
    CHECK(key.decryptBase64(slurp(dir + "/msg1.b64"), plain, err));            // ...and the key is back on SHA-256 afterwards
    CHECK_STR(key.lastHash(), "sha256");
    CHECK(!key.decryptBase64(slurp(dir + "/msg1.b64").substr(4), plain, err)); // damaged input fails cleanly
    CHECK(!key.decryptBase64("AAAA", plain, err));
    CHECK(!key.decryptBase64(slurp(dir + "/wrongkey.b64"), plain, err));        // encrypted to somebody else's key
    // nonce proof: base64url(sha256(nonce)), no padding. sha256("abc") = ungWv48B...
    {   // the built-in key: same key every time, and it decrypts what the `cryptography` library encrypted to its public key
        auth::RsaKey builtin;
        CHECK(auth::loadDefaultQrKey(builtin, err));
        CHECK_STR(builtin.publicKeyBase64(), slurp(dir + "/default_pub.b64"));
        CHECK(builtin.decryptBase64(slurp(dir + "/msg3.b64"), plain, err));
        CHECK_STR(plain, "ticket-for-the-built-in-key");
        auth::RsaKey again;
        CHECK(auth::loadDefaultQrKey(again, err) && again.publicKeyBase64() == builtin.publicKeyBase64());
    }
    // the nonce proof is plain base64url of the bytes (no hash, no padding); the fingerprint is base64url(sha256(SPKI DER)),
    // here cross-checked against what the `cryptography` library computes for the same key
    CHECK_STR(auth::base64UrlNoPad("abc"), "YWJj");
    CHECK_STR(auth::base64UrlNoPad(std::string("\xfb\xff", 2)), "-_8");
    CHECK_STR(auth::base64UrlNoPad("ab"), "YWI");
    CHECK_STR(auth::base64UrlNoPad(""), "");
    CHECK_STR(key.publicKeyFingerprint(), slurp(dir + "/fp.txt"));
    CHECK_EQ(key.publicKeyDer().size() > 250, 1);
    CHECK_STR(auth::sha256Base64Url("abc"), "ungWv48Bz-pBQUDeXa4iI7ADYaOWF3qctBD_YfIAFa0");
    auth::RsaKey blank;
    CHECK(!blank.decryptBase64("AAAA", plain, err));
    CHECK(blank.publicKeyBase64().empty());
    return check::finish("test_rsa check");
}
