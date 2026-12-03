// libdave's video path with real H.264: the sender's Encryptor (Annex B frames, codec-aware) against the Decryptor the receiver uses.
// This pins down what a video frame looks like on the wire (parameter sets stay readable, slices are encrypted) and that the
// receiver's frame (start-code framed NALs, as the depacketizer builds them) is what libdave wants.
#include "check.h"

#include <cstring>
#include <vector>

#include <bytes/bytes.h>

#include "decryptor.h"
#include "encryptor.h"
#include "voice/video.h"

#include "video_test_a.inc"
#include "video_test_b.inc"

namespace d = discord::dave;
using Bytes = std::vector<uint8_t>;
static d::ArrayView<const uint8_t> cv(const Bytes& b) { return d::MakeArrayView(static_cast<const uint8_t*>(b.data()), b.size()); }
static d::ArrayView<uint8_t> mv(Bytes& b) { return d::MakeArrayView(b.data(), b.size()); }

// A key ratchet with one fixed key for every generation (what two ends that agreed on a group derive).
struct FixedRatchet : d::IKeyRatchet {
    uint8_t seed;
    explicit FixedRatchet(uint8_t s) : seed(s) {}
    d::EncryptionKey GetKey(d::KeyGeneration) noexcept override {
        std::vector<uint8_t> k(16);
        for (size_t i = 0; i < k.size(); i++) k[i] = (uint8_t)(seed + i * 7);
        return d::EncryptionKey(k);
    }
    void DeleteKey(d::KeyGeneration) noexcept override {}
};

static std::vector<Bytes> accessUnitsAnnexB(const uint8_t* data, size_t n) {
    std::vector<Bytes> aus;
    Bytes cur;
    video::forEachNal(data, n, [&](const uint8_t* nal, size_t k) {
        static const uint8_t sc[4] = {0, 0, 0, 1};
        cur.insert(cur.end(), sc, sc + 4);
        cur.insert(cur.end(), nal, nal + k);
        const int t = nal[0] & 0x1F;
        if (t == 1 || t == 5) { aus.push_back(cur); cur.clear(); }
    });
    return aus;
}

static void run(const uint8_t* stream, size_t len, uint32_t ssrc, bool expectParamSets) {
    const auto aus = accessUnitsAnnexB(stream, len);
    CHECK(aus.size() >= 2);
    d::Encryptor enc;
    enc.SetKeyRatchet(std::make_unique<FixedRatchet>(3));
    enc.AssignSsrcToCodec(ssrc, d::Codec::H264);
    d::Decryptor dec;
    dec.TransitionToKeyRatchet(std::make_unique<FixedRatchet>(3));

    for (size_t i = 0; i < aus.size(); i++) {
        const Bytes& plain = aus[i];
        Bytes cipher(enc.GetMaxCiphertextByteSize(d::MediaType::Video, plain.size()));
        size_t cn = 0;
        const auto er = enc.Encrypt(d::MediaType::Video, ssrc, cv(plain), mv(cipher), &cn);
        CHECK(er == d::Encryptor::ResultCode::Success);
        cipher.resize(cn);
        CHECK(cn > plain.size());                              // the tag, the nonce and the ranges are added
        CHECK(cipher != plain);

        // what the sender's packetizer and the SFU see: still a sequence of NALs, with the same types in the same order,
        // and the parameter sets readable (the SFU and the decoder-less hops rely on that)
        std::vector<int> typesPlain, typesCipher;
        video::forEachNal(plain.data(), plain.size(), [&](const uint8_t* n, size_t) { typesPlain.push_back(n[0] & 0x1F); });
        video::forEachNal(cipher.data(), cipher.size(), [&](const uint8_t* n, size_t) { typesCipher.push_back(n[0] & 0x1F); });
        CHECK(typesPlain == typesCipher);
        if (i == 0 && expectParamSets) {
            bool sps = false;
            video::forEachNal(cipher.data(), cipher.size(), [&](const uint8_t* n, size_t k) {
                video::SpsInfo s;
                if ((n[0] & 0x1F) == 7 && video::parseSps(n, k, s)) sps = s.ok && s.width > 0;
            });
            CHECK(sps);
        }

        Bytes out(dec.GetMaxPlaintextByteSize(d::MediaType::Video, cipher.size()));
        size_t pn = 0;
        const auto dr = dec.Decrypt(d::MediaType::Video, cv(cipher), mv(out), &pn);
        CHECK(dr == d::Decryptor::ResultCode::Success);
        out.resize(pn);
        CHECK(out == plain);

        // another key does not open it
        d::Decryptor other;
        other.TransitionToKeyRatchet(std::make_unique<FixedRatchet>(99));
        Bytes junk(other.GetMaxPlaintextByteSize(d::MediaType::Video, cipher.size()));
        size_t jn = 0;
        CHECK(other.Decrypt(d::MediaType::Video, cv(cipher), mv(junk), &jn) != d::Decryptor::ResultCode::Success);
    }
}

int main() {
    run(kVideoA, sizeof(kVideoA), 555, true);    // baseline 640x360
    run(kVideoB, sizeof(kVideoB), 556, true);    // High 854x480

    // Audio and video of one sender keep separate counters: one decryptor for both would reject frames whose nonce is far behind
    // the other stream's. Two decryptors (what DaveSession keeps per person) have no such problem.
    {
        d::Encryptor audioEnc, videoEnc;
        audioEnc.SetKeyRatchet(std::make_unique<FixedRatchet>(5));
        videoEnc.SetKeyRatchet(std::make_unique<FixedRatchet>(5));
        videoEnc.AssignSsrcToCodec(777, d::Codec::H264);
        audioEnc.AssignSsrcToCodec(776, d::Codec::Opus);
        d::Decryptor audioDec, videoDec;
        audioDec.TransitionToKeyRatchet(std::make_unique<FixedRatchet>(5));
        videoDec.TransitionToKeyRatchet(std::make_unique<FixedRatchet>(5));
        const auto aus = accessUnitsAnnexB(kVideoA, sizeof(kVideoA));
        const Bytes opus = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        int okAudio = 0, okVideo = 0;
        for (int round = 0; round < 3; round++) {
            for (int k = 0; k < 2000 && round == 0; k++) {       // the audio counter runs far ahead
                Bytes c(audioEnc.GetMaxCiphertextByteSize(d::MediaType::Audio, opus.size()));
                size_t n = 0;
                audioEnc.Encrypt(d::MediaType::Audio, 776, cv(opus), mv(c), &n);
                c.resize(n);
                Bytes o(audioDec.GetMaxPlaintextByteSize(d::MediaType::Audio, n));
                size_t pn = 0;
                if (audioDec.Decrypt(d::MediaType::Audio, cv(c), mv(o), &pn) == d::Decryptor::ResultCode::Success) okAudio++;
            }
            const Bytes& plain = aus[(size_t)round];
            Bytes c(videoEnc.GetMaxCiphertextByteSize(d::MediaType::Video, plain.size()));
            size_t n = 0;
            videoEnc.Encrypt(d::MediaType::Video, 777, cv(plain), mv(c), &n);
            c.resize(n);
            Bytes o(videoDec.GetMaxPlaintextByteSize(d::MediaType::Video, n));
            size_t pn = 0;
            if (videoDec.Decrypt(d::MediaType::Video, cv(c), mv(o), &pn) == d::Decryptor::ResultCode::Success) okVideo++;
        }
        CHECK_EQ(okAudio, 2000);
        CHECK_EQ(okVideo, 3);
    }
    return check::finish("test_dave_video");
}
