#include "sfx.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "../vendor/minimp3/minimp3.h"

namespace sfx {
namespace {

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

int16_t clip16(float v) { return (int16_t)std::max(-32768.0f, std::min(32767.0f, v)); }

// Linear resampling of interleaved stereo from `rate` to 48 kHz. Good enough for a ringtone.
void resampleTo48k(const std::vector<int16_t>& in, int rate, Clip& out) {
    out.pcm.clear();
    if (rate <= 0 || in.size() < 2) return;
    if (rate == kRate) { out.pcm = in; return; }
    const size_t inFrames = in.size() / 2;
    const size_t outFrames = (size_t)((double)inFrames * kRate / rate);
    out.pcm.resize(outFrames * 2);
    const double step = (double)rate / kRate;
    for (size_t i = 0; i < outFrames; i++) {
        const double pos = (double)i * step;
        const size_t a = std::min((size_t)pos, inFrames - 1), b = std::min(a + 1, inFrames - 1);
        const float f = (float)(pos - (double)a);
        for (int c = 0; c < 2; c++) out.pcm[i * 2 + c] = clip16(in[a * 2 + c] * (1.0f - f) + in[b * 2 + c] * f);
    }
}

} // namespace

bool decodeWav(const uint8_t* d, size_t n, Clip& out, double maxSeconds) {
    out.pcm.clear();
    if (n < 44 || memcmp(d, "RIFF", 4) != 0 || memcmp(d + 8, "WAVE", 4) != 0) return false;
    int format = 0, channels = 0, rate = 0, bits = 0;
    const uint8_t* data = nullptr;
    size_t dataLen = 0;
    size_t p = 12;
    while (p + 8 <= n) {
        const uint32_t len = le32(d + p + 4);
        const uint8_t* body = d + p + 8;
        const size_t avail = n - (p + 8);
        if (memcmp(d + p, "fmt ", 4) == 0 && len >= 16 && avail >= 16) {
            format = le16(body);
            channels = le16(body + 2);
            rate = (int)le32(body + 4);
            bits = le16(body + 14);
            if (format == 0xFFFE && len >= 26 && avail >= 26) format = le16(body + 24);   // WAVE_FORMAT_EXTENSIBLE: the real format is the sub-format's first word
        } else if (memcmp(d + p, "data", 4) == 0) {
            data = body;
            dataLen = std::min<size_t>(len, avail);
            break;
        }
        p += 8 + (size_t)len + (len & 1);
    }
    if (!data || channels < 1 || channels > 2 || rate < 4000 || rate > 192000) return false;
    const bool isFloat = format == 3 && bits == 32;
    if (!(format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) && !isFloat) return false;
    const size_t bytes = (size_t)bits / 8, frameBytes = bytes * (size_t)channels;
    size_t frames = dataLen / frameBytes;
    frames = std::min(frames, (size_t)(maxSeconds * rate));
    if (frames == 0) return false;
    std::vector<int16_t> pcm(frames * 2);
    for (size_t i = 0; i < frames; i++) {
        float s[2] = {0, 0};
        for (int c = 0; c < channels; c++) {
            const uint8_t* q = data + i * frameBytes + (size_t)c * bytes;
            float v;
            if (bits == 8) v = ((int)q[0] - 128) * 256.0f;
            else if (bits == 16) v = (float)(int16_t)le16(q);
            else if (bits == 24) v = (float)((int32_t)(((uint32_t)q[0] << 8) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 24)) >> 16);
            else if (isFloat) { uint32_t u = le32(q); float f; memcpy(&f, &u, 4); v = f * 32767.0f; }
            else v = (float)((int32_t)le32(q) >> 16);
            s[c] = v;
        }
        if (channels == 1) s[1] = s[0];
        pcm[i * 2] = clip16(s[0]);
        pcm[i * 2 + 1] = clip16(s[1]);
    }
    resampleTo48k(pcm, rate, out);
    return out.ok();
}

bool decodeMp3(const uint8_t* data, size_t size, Clip& out, double maxSeconds) {
    out.pcm.clear();
    if (size < 4) return false;
    std::unique_ptr<mp3dec_t> dec(new mp3dec_t());
    mp3dec_init(dec.get());
    std::vector<int16_t> pcm;
    int rate = 0;
    size_t pos = 0;
    mp3d_sample_t frame[MINIMP3_MAX_SAMPLES_PER_FRAME];
    while (pos < size) {
        mp3dec_frame_info_t info;
        const int samples = mp3dec_decode_frame(dec.get(), data + pos, (int)std::min<size_t>(size - pos, 1u << 20), frame, &info);
        if (info.frame_bytes <= 0) break;   // nothing that looks like a frame is left
        pos += (size_t)info.frame_bytes;
        if (samples <= 0) continue;         // skipped a tag or a damaged frame
        if (rate == 0) rate = info.hz;
        if (info.hz != rate) break;         // a stream that changes rate half-way: stop at what we have
        for (int i = 0; i < samples; i++) {
            if (info.channels == 1) { pcm.push_back(frame[i]); pcm.push_back(frame[i]); }
            else { pcm.push_back(frame[i * info.channels]); pcm.push_back(frame[i * info.channels + 1]); }
        }
        if (pcm.size() / 2 >= (size_t)(maxSeconds * rate)) break;
    }
    if (rate == 0 || pcm.size() < 2) return false;
    resampleTo48k(pcm, rate, out);
    return out.ok();
}

bool decodeAny(const uint8_t* data, size_t size, Clip& out, double maxSeconds) {
    if (size >= 12 && memcmp(data, "RIFF", 4) == 0) return decodeWav(data, size, out, maxSeconds);
    return decodeMp3(data, size, out, maxSeconds);   // "ID3" tags and bare frames alike
}

bool loadClip(const std::string& base, Clip& out, double maxSeconds) {
    for (const char* ext : {".wav", ".mp3"}) {
        FILE* f = fopen((base + ext).c_str(), "rb");
        if (!f) continue;
        std::vector<uint8_t> bytes;
        uint8_t buf[4096];
        size_t got;
        while ((got = fread(buf, 1, sizeof(buf), f)) > 0 && bytes.size() < (24u << 20)) bytes.insert(bytes.end(), buf, buf + got);
        fclose(f);
        if (decodeAny(bytes.data(), bytes.size(), out, maxSeconds)) return true;
    }
    return false;
}

// ---- the fallbacks -------------------------------------------------------------------------------------------------------

namespace {
// A soft bell note: a sine and its octave, with a quick attack and an exponential fade. Adds into `pcm` at `startFrame`.
void bell(std::vector<int16_t>& pcm, double startSec, double lengthSec, double hz, float level) {
    const size_t start = (size_t)(startSec * kRate), n = (size_t)(lengthSec * kRate);
    for (size_t i = 0; i < n && (start + i) * 2 + 1 < pcm.size(); i++) {
        const double t = (double)i / kRate;
        const double env = std::min(1.0, t / 0.004) * std::exp(-t * (4.5 / lengthSec) * 1.2);
        const double v = (std::sin(2 * M_PI * hz * t) + 0.35 * std::sin(4 * M_PI * hz * t)) * env * level;
        const int16_t s = clip16((float)(v * 32767.0));
        for (int c = 0; c < 2; c++) {
            const int mixed = pcm[(start + i) * 2 + (size_t)c] + s;
            pcm[(start + i) * 2 + (size_t)c] = (int16_t)std::max(-32768, std::min(32767, mixed));
        }
    }
}
} // namespace

Clip synthNotification() {
    Clip c;
    c.pcm.assign((size_t)(0.55 * kRate) * 2, 0);
    bell(c.pcm, 0.00, 0.30, 1318.5, 0.32f);   // E6
    bell(c.pcm, 0.11, 0.42, 1760.0, 0.32f);   // A6
    return c;
}

Clip synthRingtone() {
    Clip c;
    c.pcm.assign((size_t)(3.0 * kRate) * 2, 0);   // one loop: a little arpeggio twice, then a pause
    const double notes[4] = {1046.5, 1318.5, 1568.0, 1318.5};   // C6 E6 G6 E6
    for (int rep = 0; rep < 2; rep++)
        for (int i = 0; i < 4; i++) bell(c.pcm, rep * 0.80 + i * 0.18, 0.45, notes[i], 0.30f);
    return c;
}

// ---- mixer ---------------------------------------------------------------------------------------------------------------

void Mixer::setClip(Id id, Clip&& clip) {
    std::lock_guard<std::mutex> l(mu_);
    v_[id].clip = std::move(clip);
    v_[id].pos = 0;
    v_[id].on = false;
}
bool Mixer::hasClip(Id id) const { std::lock_guard<std::mutex> l(mu_); return v_[id].clip.ok(); }
void Mixer::play(Id id, bool loop) {
    std::lock_guard<std::mutex> l(mu_);
    if (!v_[id].clip.ok()) return;
    v_[id].pos = 0;
    v_[id].loop = loop;
    v_[id].on = true;
}
void Mixer::stop(Id id) { std::lock_guard<std::mutex> l(mu_); v_[id].on = false; }
void Mixer::stopAll() { std::lock_guard<std::mutex> l(mu_); for (Voice& v : v_) v.on = false; }
bool Mixer::playing(Id id) const { std::lock_guard<std::mutex> l(mu_); return v_[id].on; }
bool Mixer::anyPlaying() const { std::lock_guard<std::mutex> l(mu_); for (const Voice& v : v_) if (v.on) return true; return false; }
void Mixer::setVolume(int percent) { std::lock_guard<std::mutex> l(mu_); volume_ = std::max(0, std::min(100, percent)); }

void Mixer::mix(int16_t* stereo, size_t frames) {
    std::unique_lock<std::mutex> l(mu_, std::try_to_lock);
    if (!l.owns_lock()) return;
    const int gain = volume_ * volume_ * 256 / 10000;   // a squared curve: the slider feels even
    for (Voice& v : v_) {
        if (!v.on) continue;
        const size_t total = v.clip.frames();
        for (size_t i = 0; i < frames; i++) {
            if (v.pos >= total) {
                if (!v.loop) { v.on = false; break; }
                v.pos = 0;
            }
            for (int c = 0; c < 2; c++) {
                const int mixed = stereo[i * 2 + (size_t)c] + ((int)v.clip.pcm[v.pos * 2 + (size_t)c] * gain >> 8);
                stereo[i * 2 + (size_t)c] = (int16_t)std::max(-32768, std::min(32767, mixed));
            }
            v.pos++;
        }
    }
}

} // namespace sfx
