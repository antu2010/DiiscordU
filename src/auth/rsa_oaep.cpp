#include "rsa_oaep.h"

#include <cstdio>
#include <cstring>
#include <mutex>

#include <mbedtls/asn1.h>
#include <mbedtls/base64.h>
#include <mbedtls/bignum.h>
#include <mbedtls/md.h>
#include <mbedtls/rsa.h>
#include <mbedtls/sha256.h>

#include "../net/ws_frame.h"
#include "../net/tls_conn.h"

namespace auth {

namespace {

typedef std::vector<unsigned char> Bytes;

void derLength(Bytes& out, size_t len) {
    if (len < 128) {
        out.push_back((unsigned char)len);
    } else if (len < 256) {
        out.push_back(0x81);
        out.push_back((unsigned char)len);
    } else {
        out.push_back(0x82);
        out.push_back((unsigned char)(len >> 8));
        out.push_back((unsigned char)len);
    }
}

Bytes derWrap(unsigned char tag, const Bytes& body) {
    Bytes out;
    out.push_back(tag);
    derLength(out, body.size());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

void append(Bytes& a, const Bytes& b) { a.insert(a.end(), b.begin(), b.end()); }

// A non-negative INTEGER from an mpi: minimal big-endian bytes, a leading 0 when the top bit is set.
Bytes derInteger(const mbedtls_mpi* m) {
    const size_t n = mbedtls_mpi_size(m);
    Bytes mag(n ? n : 1, 0);
    if (n) mbedtls_mpi_write_binary(m, mag.data(), n);
    Bytes body;
    if (mag[0] & 0x80) body.push_back(0);
    append(body, mag);
    return derWrap(0x02, body);
}

Bytes derSmallInt(unsigned v) {
    Bytes body;
    body.push_back((unsigned char)v);
    return derWrap(0x02, body);
}

} // namespace

bool base64Decode(const std::string& b64, std::string& out) {
    std::string clean;
    for (char c : b64)
        if (c != '\n' && c != '\r' && c != ' ') clean += c;
    while (clean.size() % 4) clean += '='; // tolerate missing padding
    out.assign(clean.size(), '\0');
    size_t olen = 0;
    if (mbedtls_base64_decode((unsigned char*)&out[0], out.size(), &olen, (const unsigned char*)clean.data(), clean.size()) != 0) return false;
    out.resize(olen);
    return true;
}

static std::string toBase64Url(const unsigned char* data, size_t len) {
    std::string b64 = net::ws::base64(data, len);
    for (char& c : b64) {
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
    }
    while (!b64.empty() && b64.back() == '=') b64.pop_back();
    return b64;
}

std::string base64UrlNoPad(const std::string& data) { return toBase64Url((const unsigned char*)data.data(), data.size()); }

std::string sha256Base64Url(const std::string& data) {
    unsigned char digest[32];
    mbedtls_sha256_ret((const unsigned char*)data.data(), data.size(), digest, 0);
    return toBase64Url(digest, sizeof(digest));
}

RsaKey::RsaKey() : rsa_(new mbedtls_rsa_context) {
    mbedtls_rsa_init(rsa_.get(), MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);
}

RsaKey::~RsaKey() { mbedtls_rsa_free(rsa_.get()); }

bool RsaKey::generate(int bits, std::string& error, const std::function<void(const std::string&)>& progress,
                      const std::function<bool()>& cancelled) {
    // The same recipe as mbedtls_rsa_gen_key (two primes of bits/2, N of exactly `bits` bits, e coprime with phi), written
    // out so every stage can be reported and the work can be abandoned between stages.
    auto say = [&](const std::string& s) { if (progress) progress(s); };
    valid_ = false;
    mbedtls_rsa_free(rsa_.get());
    mbedtls_rsa_init(rsa_.get(), MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);

    mbedtls_mpi P, Q, N, E, H, G, T;
    mbedtls_mpi_init(&P); mbedtls_mpi_init(&Q); mbedtls_mpi_init(&N); mbedtls_mpi_init(&E);
    mbedtls_mpi_init(&H); mbedtls_mpi_init(&G); mbedtls_mpi_init(&T);
    int rc = 0;
    bool ok = false;
    const int primeBits = bits / 2;

    say("random generator");
    unsigned char probe[16];
    rc = tlsconn::randomFunc(nullptr, probe, sizeof(probe)); // seeds the generator now, so a failure there is its own line
    if (rc != 0) { error = "random generator failed (" + std::to_string(rc) + ")"; goto done; }

    rc = mbedtls_mpi_lset(&E, 65537);
    if (rc != 0) { error = "bignum error (" + std::to_string(rc) + ")"; goto done; }

    for (int attempt = 1; attempt <= 40; attempt++) {
        if (cancelled && cancelled()) { error = "cancelled"; goto done; }
        say("attempt " + std::to_string(attempt) + ": searching for prime p (" + std::to_string(primeBits) + " bits)");
        if ((rc = mbedtls_mpi_gen_prime(&P, (size_t)primeBits, 0, tlsconn::randomFunc, nullptr)) != 0) { error = "prime search failed (" + std::to_string(rc) + ")"; goto done; }
        if (cancelled && cancelled()) { error = "cancelled"; goto done; }
        say("attempt " + std::to_string(attempt) + ": p found, searching for prime q");
        if ((rc = mbedtls_mpi_gen_prime(&Q, (size_t)primeBits, 0, tlsconn::randomFunc, nullptr)) != 0) { error = "prime search failed (" + std::to_string(rc) + ")"; goto done; }
        say("attempt " + std::to_string(attempt) + ": q found, checking the pair");

        if (mbedtls_mpi_cmp_mpi(&P, &Q) == 0) continue;
        if (mbedtls_mpi_cmp_mpi(&P, &Q) < 0) mbedtls_mpi_swap(&P, &Q);
        if (mbedtls_mpi_mul_mpi(&N, &P, &Q) != 0) { error = "bignum error"; goto done; }
        if (mbedtls_mpi_bitlen(&N) != (size_t)bits) continue;
        // p and q must not be close together (Fermat factoring): their difference needs to be about as large as they are.
        if (mbedtls_mpi_sub_mpi(&T, &P, &Q) != 0) { error = "bignum error"; goto done; }
        if (mbedtls_mpi_bitlen(&T) < (size_t)primeBits - 100) continue;
        // gcd(e, (p-1)(q-1)) must be 1
        if (mbedtls_mpi_sub_int(&H, &P, 1) != 0 || mbedtls_mpi_sub_int(&T, &Q, 1) != 0 || mbedtls_mpi_mul_mpi(&H, &H, &T) != 0 ||
            mbedtls_mpi_gcd(&G, &E, &H) != 0) { error = "bignum error"; goto done; }
        if (mbedtls_mpi_cmp_int(&G, 1) != 0) continue;

        say("completing the key (d, dp, dq, qinv)");
        if ((rc = mbedtls_rsa_import(rsa_.get(), nullptr, &P, &Q, nullptr, &E)) != 0 || (rc = mbedtls_rsa_complete(rsa_.get())) != 0) {
            error = "could not complete the key (" + std::to_string(rc) + ")";
            goto done;
        }
        say("checking the key");
        if ((rc = mbedtls_rsa_check_privkey(rsa_.get())) != 0) { error = "the generated key failed its own check (" + std::to_string(rc) + ")"; goto done; }
        ok = true;
        break;
    }
    if (!ok && error.empty()) error = "no suitable prime pair found";
done:
    mbedtls_mpi_free(&P); mbedtls_mpi_free(&Q); mbedtls_mpi_free(&N); mbedtls_mpi_free(&E);
    mbedtls_mpi_free(&H); mbedtls_mpi_free(&G); mbedtls_mpi_free(&T);
    valid_ = ok;
    return ok;
}

Bytes RsaKey::privateDer() const {
    if (!valid_) return Bytes();
    mbedtls_mpi N, P, Q, D, E, DP, DQ, QP;
    mbedtls_mpi_init(&N); mbedtls_mpi_init(&P); mbedtls_mpi_init(&Q); mbedtls_mpi_init(&D);
    mbedtls_mpi_init(&E); mbedtls_mpi_init(&DP); mbedtls_mpi_init(&DQ); mbedtls_mpi_init(&QP);
    Bytes out;
    if (mbedtls_rsa_export(rsa_.get(), &N, &P, &Q, &D, &E) == 0 && mbedtls_rsa_export_crt(rsa_.get(), &DP, &DQ, &QP) == 0) {
        Bytes body = derSmallInt(0);
        for (const mbedtls_mpi* m : {&N, &E, &D, &P, &Q, &DP, &DQ, &QP}) append(body, derInteger(m));
        out = derWrap(0x30, body);
    }
    mbedtls_mpi_free(&N); mbedtls_mpi_free(&P); mbedtls_mpi_free(&Q); mbedtls_mpi_free(&D);
    mbedtls_mpi_free(&E); mbedtls_mpi_free(&DP); mbedtls_mpi_free(&DQ); mbedtls_mpi_free(&QP);
    return out;
}

bool RsaKey::loadPrivateDer(const unsigned char* der, size_t len, std::string& error) {
    valid_ = false;
    unsigned char* p = const_cast<unsigned char*>(der); // (mbedtls' ASN.1 reader advances a non-const cursor; it never writes)
    const unsigned char* end = der + len;
    size_t seqLen = 0;
    if (mbedtls_asn1_get_tag(&p, end, &seqLen, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) != 0 || p + seqLen != end) {
        error = "not a PKCS#1 private key";
        return false;
    }
    int version = -1;
    if (mbedtls_asn1_get_int(&p, end, &version) != 0 || version != 0) {
        error = "unsupported key version";
        return false;
    }
    mbedtls_mpi N, E, D, P, Q;
    mbedtls_mpi_init(&N); mbedtls_mpi_init(&E); mbedtls_mpi_init(&D); mbedtls_mpi_init(&P); mbedtls_mpi_init(&Q);
    bool ok = mbedtls_asn1_get_mpi(&p, end, &N) == 0 && mbedtls_asn1_get_mpi(&p, end, &E) == 0 &&
              mbedtls_asn1_get_mpi(&p, end, &D) == 0 && mbedtls_asn1_get_mpi(&p, end, &P) == 0 &&
              mbedtls_asn1_get_mpi(&p, end, &Q) == 0;
    if (ok) {
        mbedtls_rsa_free(rsa_.get());
        mbedtls_rsa_init(rsa_.get(), MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);
        ok = mbedtls_rsa_import(rsa_.get(), &N, &P, &Q, &D, &E) == 0 && mbedtls_rsa_complete(rsa_.get()) == 0 &&
             mbedtls_rsa_check_privkey(rsa_.get()) == 0;
    }
    mbedtls_mpi_free(&N); mbedtls_mpi_free(&E); mbedtls_mpi_free(&D); mbedtls_mpi_free(&P); mbedtls_mpi_free(&Q);
    if (!ok) {
        error = "the saved key is damaged";
        return false;
    }
    valid_ = true;
    return true;
}

std::string RsaKey::publicKeyBase64() const {
    const Bytes der = publicKeyDer();
    return der.empty() ? std::string() : net::ws::base64(der.data(), der.size());
}

std::string RsaKey::publicKeyFingerprint() const {
    const Bytes der = publicKeyDer();
    return der.empty() ? std::string() : sha256Base64Url(std::string((const char*)der.data(), der.size()));
}

std::vector<unsigned char> RsaKey::publicKeyDer() const {
    if (!valid_) return Bytes();
    mbedtls_mpi N, E;
    mbedtls_mpi_init(&N);
    mbedtls_mpi_init(&E);
    Bytes out;
    if (mbedtls_rsa_export(rsa_.get(), &N, nullptr, nullptr, nullptr, &E) == 0) {
        // RSAPublicKey ::= SEQUENCE { n INTEGER, e INTEGER }
        Bytes pub = derInteger(&N);
        append(pub, derInteger(&E));
        const Bytes rsaPublicKey = derWrap(0x30, pub);
        // AlgorithmIdentifier ::= SEQUENCE { rsaEncryption OID, NULL }
        static const unsigned char kAlg[] = {0x30, 0x0D, 0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01, 0x05, 0x00};
        Bytes spki(kAlg, kAlg + sizeof(kAlg));
        Bytes bits;
        bits.push_back(0x00); // no unused bits
        append(bits, rsaPublicKey);
        append(spki, derWrap(0x03, bits));
        out = derWrap(0x30, spki);
    }
    mbedtls_mpi_free(&N);
    mbedtls_mpi_free(&E);
    return out;
}

size_t RsaKey::bits() const { return valid_ ? mbedtls_rsa_get_len(rsa_.get()) * 8 : 0; }

bool RsaKey::selfTest(std::string& info) const {
    if (!valid_) { info = "no key"; return false; }
    const size_t len = mbedtls_rsa_get_len(rsa_.get());
    static const unsigned char msg[] = "dcu-qr-selftest-0123456789abcdef";
    std::vector<unsigned char> ct(len), pt(len);
    int rc = mbedtls_rsa_rsaes_oaep_encrypt(rsa_.get(), tlsconn::randomFunc, nullptr, MBEDTLS_RSA_PUBLIC, nullptr, 0, sizeof(msg) - 1, msg, ct.data());
    if (rc != 0) { info = "encrypt step failed (" + std::to_string(rc) + ")"; return false; }
    size_t olen = 0;
    rc = mbedtls_rsa_rsaes_oaep_decrypt(rsa_.get(), tlsconn::randomFunc, nullptr, MBEDTLS_RSA_PRIVATE, nullptr, 0, &olen, ct.data(), pt.data(), pt.size());
    if (rc != 0) { info = "decrypt step failed (" + std::to_string(rc) + ")"; return false; }
    if (olen != sizeof(msg) - 1 || memcmp(pt.data(), msg, olen) != 0) { info = "decrypted to something else"; return false; }
    info = std::to_string(len * 8) + " bits";
    return true;
}

bool RsaKey::decryptBase64(const std::string& b64, std::string& plain, std::string& error) const {
    if (!valid_) { error = "no key"; return false; }
    std::string raw;
    if (!base64Decode(b64, raw)) { error = "bad base64 from Discord"; return false; }
    if (raw.size() != mbedtls_rsa_get_len(rsa_.get())) { error = "unexpected ciphertext size"; return false; }
    std::vector<unsigned char> out(raw.size());
    size_t olen = 0;
    int rc = mbedtls_rsa_rsaes_oaep_decrypt(rsa_.get(), tlsconn::randomFunc, nullptr, MBEDTLS_RSA_PRIVATE, nullptr, 0, &olen,
                                            (const unsigned char*)raw.data(), out.data(), out.size());
    if (rc != 0) {
        // Discord documents SHA-256 for the OAEP hash and the MGF1 hash. If that does not open it, try SHA-1 (the common default of
        // other RSA libraries) before giving up, so a change on Discord's side does not lock everyone out.
        static std::mutex m;
        std::lock_guard<std::mutex> l(m);
        mbedtls_rsa_set_padding(rsa_.get(), MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA1);
        olen = 0;
        const int rc1 = mbedtls_rsa_rsaes_oaep_decrypt(rsa_.get(), tlsconn::randomFunc, nullptr, MBEDTLS_RSA_PRIVATE, nullptr, 0, &olen,
                                                       (const unsigned char*)raw.data(), out.data(), out.size());
        mbedtls_rsa_set_padding(rsa_.get(), MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);
        if (rc1 == 0) {
            lastHash_ = "sha1";
            plain.assign((const char*)out.data(), olen);
            return true;
        }
    }
    if (rc == 0) lastHash_ = "sha256";
    if (rc != 0) { char hex[16];
        snprintf(hex, sizeof hex, "-0x%04X", (unsigned)-rc);
        error = "could not decrypt what Discord sent (" + std::to_string(rc) + " = " + hex + ", " + std::to_string(raw.size()) + " bytes, " + std::to_string(raw.size() * 8) + "-bit key)";
        return false; }
    plain.assign((const char*)out.data(), olen);
    return true;
}

} // namespace auth
