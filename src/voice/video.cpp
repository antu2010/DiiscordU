#include "video.h"

#include <algorithm>
#include <cstring>
#include <deque>

#include "../net/net_time.h"

namespace video {

// ====================================================================================================================
// H.264 bits
// ====================================================================================================================

namespace {

struct BitReader {
    const uint8_t* d;
    size_t n;       // bytes
    size_t pos = 0; // bits
    bool bad = false;
    BitReader(const uint8_t* data, size_t bytes) : d(data), n(bytes) {}
    uint32_t bit() {
        if (pos >= n * 8) { bad = true; return 0; }
        const uint32_t b = (d[pos >> 3] >> (7 - (pos & 7))) & 1;
        pos++;
        return b;
    }
    uint32_t bits(int k) { uint32_t v = 0; while (k-- > 0) v = (v << 1) | bit(); return v; }
    uint32_t ue() {
        int zeros = 0;
        while (!bad && bit() == 0) { if (++zeros > 31) { bad = true; return 0; } }
        if (bad) return 0;
        return (1u << zeros) - 1 + bits(zeros);
    }
    int32_t se() {
        const uint32_t k = ue();
        return (k & 1) ? (int32_t)((k + 1) >> 1) : -(int32_t)(k >> 1);
    }
};

void skipScalingList(BitReader& br, int size) {
    int last = 8, next = 8;
    for (int j = 0; j < size && !br.bad; j++) {
        if (next != 0) {
            next = (last + br.se() + 256) % 256;
        }
        last = next == 0 ? last : next;
    }
}

} // namespace

bool parseSps(const uint8_t* nal, size_t n, SpsInfo& out) {
    out = SpsInfo();
    if (n < 5 || (nal[0] & 0x1F) != kNalSps) return false;
    // remove the emulation-prevention bytes (00 00 03 -> 00 00)
    std::vector<uint8_t> rbsp;
    rbsp.reserve(n);
    int zeros = 0;
    for (size_t i = 1; i < n; i++) {
        if (zeros >= 2 && nal[i] == 3) { zeros = 0; continue; }
        rbsp.push_back(nal[i]);
        zeros = nal[i] == 0 ? zeros + 1 : 0;
    }
    BitReader br(rbsp.data(), rbsp.size());
    const int profile = (int)br.bits(8);
    br.bits(8);                                    // constraint flags + reserved
    const int level = (int)br.bits(8);
    br.ue();                                       // sps id
    int chroma = 1;
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 || profile == 86 ||
        profile == 118 || profile == 128 || profile == 138 || profile == 139 || profile == 134 || profile == 135) {
        chroma = (int)br.ue();
        if (chroma == 3) br.bit();
        br.ue();                                   // bit depth luma - 8
        br.ue();                                   // bit depth chroma - 8
        br.bit();                                  // qpprime y zero transform bypass
        if (br.bit()) {                            // scaling matrix present
            for (int i = 0; i < (chroma != 3 ? 8 : 12) && !br.bad; i++)
                if (br.bit()) skipScalingList(br, i < 6 ? 16 : 64);
        }
    }
    br.ue();                                       // log2_max_frame_num - 4
    const uint32_t pocType = br.ue();
    if (pocType == 0) {
        br.ue();
    } else if (pocType == 1) {
        br.bit();
        br.se();
        br.se();
        const uint32_t cycle = br.ue();
        for (uint32_t i = 0; i < cycle && i < 256 && !br.bad; i++) br.se();
    }
    br.ue();                                       // max_num_ref_frames
    br.bit();                                      // gaps_in_frame_num_value_allowed
    const uint32_t mbsW = br.ue() + 1, mapH = br.ue() + 1;
    const bool frameMbsOnly = br.bit() != 0;
    if (!frameMbsOnly) br.bit();                   // mb_adaptive_frame_field
    br.bit();                                      // direct_8x8_inference
    uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
    if (br.bit()) { cl = br.ue(); cr = br.ue(); ct = br.ue(); cb = br.ue(); }
    if (br.bad || mbsW == 0 || mbsW > 1024 || mapH == 0 || mapH > 1024) return false;
    const uint32_t cropX = chroma == 0 ? 1 : 2, cropY = (chroma == 0 ? 1u : 2u) * (frameMbsOnly ? 1u : 2u);
    const uint32_t w = mbsW * 16, h = (frameMbsOnly ? 1u : 2u) * mapH * 16;
    if (cropX * (cl + cr) >= w || cropY * (ct + cb) >= h) return false;
    out.width = (int)(w - cropX * (cl + cr));
    out.height = (int)(h - cropY * (ct + cb));
    out.profile = profile;
    out.level = level;
    out.frameMbsOnly = frameMbsOnly;
    out.ok = true;
    return true;
}

void forEachNal(const uint8_t* d, size_t n, const std::function<void(const uint8_t*, size_t)>& fn) {
    size_t i = 0;
    // find the first start code
    auto findSc = [&](size_t from, size_t* len) -> size_t {
        for (size_t k = from; k + 3 <= n; k++) {
            if (d[k] == 0 && d[k + 1] == 0) {
                if (d[k + 2] == 1) { *len = 3; return k; }
                if (k + 4 <= n && d[k + 2] == 0 && d[k + 3] == 1) { *len = 4; return k; }
            }
        }
        return n;
    };
    size_t scLen = 0;
    i = findSc(0, &scLen);
    while (i < n) {
        const size_t start = i + scLen;
        size_t nextLen = 0;
        size_t next = findSc(start, &nextLen);
        size_t end = next;
        while (end > start && d[end - 1] == 0 && next < n) end--;   // trailing zero bytes belong to the next start code
        if (end > start) fn(d + start, end - start);
        i = next;
        scLen = nextLen;
    }
}

int clampSpsLevel(uint8_t* d, size_t n, int maxLevel) {
    if (maxLevel <= 0 || maxLevel > 255) return 0;
    int replaced = 0;
    forEachNal(d, n, [&](const uint8_t* nal, size_t k) {
        // header, profile_idc, constraint flags, level_idc: the level is the 4th byte of the NAL
        if ((nal[0] & 0x1F) != kNalSps || k < 4) return;
        uint8_t* level = const_cast<uint8_t*>(nal) + 3;
        if (*level > maxLevel) { if (!replaced) replaced = *level; *level = (uint8_t)maxLevel; }
    });
    return replaced;
}

bool containsNalType(const uint8_t* d, size_t n, int type) {
    bool found = false;
    forEachNal(d, n, [&](const uint8_t* nal, size_t) { if ((nal[0] & 0x1F) == type) found = true; });
    return found;
}

// ====================================================================================================================
// RTP -> frames
// ====================================================================================================================

void H264Depacketizer::reset() {
    haveSeq_ = false;
    pending_.clear();
    missing_.clear();
    gapSinceMs_ = 0;
    cur_.clear();
    curHas_ = curBroken_ = curKey_ = curHasSps_ = fuActive_ = false;
    needKey_ = true;
}

void H264Depacketizer::dropCurrent() {
    if (curHas_) stats_.droppedFrames++;
    cur_.clear();
    curHas_ = curBroken_ = curKey_ = curHasSps_ = fuActive_ = false;
    needKey_ = true;
}

void H264Depacketizer::addNal(const uint8_t* nal, size_t n) {
    if (n == 0) return;
    static const uint8_t sc[4] = {0, 0, 0, 1};
    cur_.insert(cur_.end(), sc, sc + 4);
    cur_.insert(cur_.end(), nal, nal + n);
    curHas_ = true;
    const int type = nal[0] & 0x1F;
    if (type == kNalSps) { sps_.assign(nal, nal + n); curHasSps_ = true; }
    else if (type == kNalPps) pps_.assign(nal, nal + n);
    else if (type == kNalIdr) curKey_ = true;
}

void H264Depacketizer::finishFrame(std::vector<Frame>& out) {
    if (!curHas_) return;
    if (curBroken_ || fuActive_) { dropCurrent(); return; }
    if (!curKey_ && needKey_) {          // waiting for a keyframe: a delta frame is no use
        cur_.clear();
        curHas_ = curBroken_ = curKey_ = curHasSps_ = false;
        return;
    }
    Frame f;
    f.timestamp = curTs_;
    f.key = curKey_;
    if (curKey_) {
        needKey_ = false;
        if (!curHasSps_ && !sps_.empty() && !pps_.empty()) {   // a keyframe that came without its parameter sets
            static const uint8_t sc[4] = {0, 0, 0, 1};
            f.annexb.insert(f.annexb.end(), sc, sc + 4);
            f.annexb.insert(f.annexb.end(), sps_.begin(), sps_.end());
            f.annexb.insert(f.annexb.end(), sc, sc + 4);
            f.annexb.insert(f.annexb.end(), pps_.begin(), pps_.end());
        }
        stats_.keyframes++;
    }
    f.annexb.insert(f.annexb.end(), cur_.begin(), cur_.end());
    stats_.frames++;
    out.push_back(std::move(f));
    cur_.clear();
    curHas_ = curBroken_ = curKey_ = curHasSps_ = false;
}

void H264Depacketizer::process(uint16_t seq, uint32_t ts, bool marker, const uint8_t* p, size_t n, std::vector<Frame>& out) {
    (void)seq;
    if (n == 0) { stats_.ignored++; return; }
    if (curHas_ && ts != curTs_) dropCurrent();   // the marker packet of the previous frame never came
    curTs_ = ts;
    const int type = p[0] & 0x1F;
    if (type >= 1 && type <= 23) {
        addNal(p, n);
    } else if (type == kNalStapA) {
        size_t off = 1;
        while (off + 2 <= n) {
            const size_t sz = ((size_t)p[off] << 8) | p[off + 1];
            off += 2;
            if (sz == 0 || off + sz > n) { curBroken_ = true; break; }
            addNal(p + off, sz);
            off += sz;
        }
    } else if (type == kNalFuA) {
        if (n < 2) { stats_.ignored++; return; }
        const uint8_t indicator = p[0], header = p[1];
        const bool start = (header & 0x80) != 0, end = (header & 0x40) != 0;
        const int nalType = header & 0x1F;
        if (start) {
            static const uint8_t sc[4] = {0, 0, 0, 1};
            cur_.insert(cur_.end(), sc, sc + 4);
            cur_.push_back((uint8_t)((indicator & 0xE0) | nalType));
            cur_.insert(cur_.end(), p + 2, p + n);
            curHas_ = true;
            fuActive_ = true;
        } else if (fuActive_) {
            cur_.insert(cur_.end(), p + 2, p + n);
        } else {
            curBroken_ = true;                    // the start fragment was lost
        }
        if (end && fuActive_) {
            fuActive_ = false;
            if (nalType == kNalIdr) curKey_ = true;
            // find the NAL we just finished to remember parameter sets
            if (nalType == kNalSps || nalType == kNalPps) {
                // the NAL starts after the last start code
                size_t last = 0;
                for (size_t q = 0; q + 4 <= cur_.size(); q++)
                    if (cur_[q] == 0 && cur_[q + 1] == 0 && cur_[q + 2] == 0 && cur_[q + 3] == 1) last = q;
                std::vector<uint8_t> nal(cur_.begin() + (long)last + 4, cur_.end());
                if (nalType == kNalSps) { sps_ = nal; curHasSps_ = true; } else pps_ = nal;
            }
        }
    } else {
        stats_.ignored++;
    }
    if (marker) finishFrame(out);
}

void H264Depacketizer::drainPending(std::vector<Frame>& out) {
    for (;;) {
        auto it = pending_.find(next_);
        if (it == pending_.end()) break;
        Pending pk = std::move(it->second);
        pending_.erase(it);
        const auto m = missing_.find(next_);
        if (m != missing_.end()) { if (m->second.tries > 0) stats_.recovered++; missing_.erase(m); }
        process(next_, pk.ts, pk.marker, pk.payload.data(), pk.payload.size(), out);
        next_ = (uint16_t)(next_ + 1);
    }
    if (pending_.empty()) { gapSinceMs_ = 0; missing_.clear(); }
}

// The gap is not closing: those packets are gone. Resume at the earliest one that did arrive.
void H264Depacketizer::giveUpOnGap(std::vector<Frame>& out) {
    if (pending_.empty()) { gapSinceMs_ = 0; return; }
    uint16_t first = pending_.begin()->first;
    int best = 0x7FFFFFFF;
    for (const auto& kv : pending_) {
        const int dist = (int)(uint16_t)(kv.first - next_);
        if (dist < best) { best = dist; first = kv.first; }
    }
    stats_.lostPackets += (uint64_t)best;
    dropCurrent();
    next_ = first;
    missing_.clear();
    gapSinceMs_ = 0;
    drainPending(out);
}

size_t H264Depacketizer::push(uint16_t seq, uint32_t ts, bool marker, const uint8_t* p, size_t n, int64_t nowMs, std::vector<Frame>& out) {
    const size_t before = out.size();
    stats_.packets++;
    if (!haveSeq_) { haveSeq_ = true; next_ = seq; }
    const int16_t d = (int16_t)(uint16_t)(seq - next_);
    if (d < 0) { stats_.late++; return 0; }
    if (d > 0) {
        if (pending_.count(seq)) { stats_.late++; return 0; }
        pending_[seq] = Pending{ts, marker, std::vector<uint8_t>(p, p + n)};
        stats_.reordered++;
        if (gapSinceMs_ == 0) gapSinceMs_ = nowMs != 0 ? nowMs : 1;
        // everything between next_ and the newest packet we hold that has not arrived is wanted
        uint16_t newest = pending_.begin()->first;
        for (const auto& kv : pending_) if ((int16_t)(uint16_t)(kv.first - newest) > 0) newest = kv.first;
        for (uint16_t s = next_; s != newest && (uint16_t)(s - next_) < 1000; s = (uint16_t)(s + 1))
            if (!pending_.count(s) && !missing_.count(s)) missing_[s] = Missing();
        if (pending_.size() > kMaxPending || d >= 1000 || (nowMs != 0 && nowMs - gapSinceMs_ > kGapTimeoutMs)) giveUpOnGap(out);
        return out.size() - before;
    }
    const auto m = missing_.find(seq);
    if (m != missing_.end()) { if (m->second.tries > 0) stats_.recovered++; missing_.erase(m); }   // the packet we were waiting for
    process(seq, ts, marker, p, n, out);
    next_ = (uint16_t)(next_ + 1);
    drainPending(out);
    return out.size() - before;
}

size_t H264Depacketizer::poll(int64_t nowMs, std::vector<Frame>& out) {
    const size_t before = out.size();
    if (gapSinceMs_ != 0 && nowMs != 0 && nowMs - gapSinceMs_ > kGapTimeoutMs) giveUpOnGap(out);
    return out.size() - before;
}

void H264Depacketizer::collectNacks(int64_t nowMs, std::vector<uint16_t>& out) {
    if (nowMs == 0) return;
    for (auto& kv : missing_) {
        Missing& m = kv.second;
        if (m.tries >= kNackTries || nowMs - m.lastAskMs < kNackRetryMs) continue;
        m.lastAskMs = nowMs;
        m.tries++;
        stats_.nacked++;
        out.push_back(kv.first);
        if (out.size() >= 64) break;
    }
}

// ====================================================================================================================
// NV12 -> RGBA
// ====================================================================================================================

int chooseScale(int srcWidth, int maxWidth) {
    if (maxWidth <= 0 || srcWidth <= maxWidth) return 1;
    return (srcWidth + maxWidth - 1) / maxWidth;
}

void nv12ToRgba(const Nv12& in, int scale, Picture& out) {
    if (scale < 1) scale = 1;
    const int w = in.width / scale, h = in.height / scale;
    out.width = w;
    out.height = h;
    out.rgba.resize((size_t)w * (size_t)h * 4);
    if (w <= 0 || h <= 0 || !in.y || !in.uv) return;
    // BT.709 for HD, BT.601 for SD, both limited range, in 8.8 fixed point.
    const bool hd = in.height >= 720;
    const int cr = hd ? 459 : 409, cbG = hd ? 55 : 100, crG = hd ? 136 : 208, cb = hd ? 541 : 516;
    for (int y = 0; y < h; y++) {
        const uint8_t* yrow = in.y + (size_t)(y * scale) * (size_t)in.yPitch;
        const uint8_t* uvrow = in.uv + (size_t)((y * scale) >> 1) * (size_t)in.uvPitch;
        uint8_t* dst = out.rgba.data() + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; x++) {
            const int sx = x * scale;
            const int Y = ((int)yrow[sx] - 16) * 298;
            const int U = (int)uvrow[(sx >> 1) * 2] - 128, V = (int)uvrow[(sx >> 1) * 2 + 1] - 128;
            int r = (Y + cr * V + 128) >> 8;
            int g = (Y - cbG * U - crG * V + 128) >> 8;
            int b = (Y + cb * U + 128) >> 8;
            dst[0] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
            dst[1] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
            dst[2] = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
            dst[3] = 255;
            dst += 4;
        }
    }
}

// ====================================================================================================================
// Receiver
// ====================================================================================================================

Receiver::Receiver(const Config& cfg) : cfg_(cfg) { playoutMs_ = cfg.playoutMs; }

Receiver::~Receiver() { stop(); }

bool Receiver::start() {
    if (running_) return true;
    running_ = true;
    if (!thread_.start(&Receiver::threadMain, this, 256 * 1024, 24)) {
        running_ = false;
        std::lock_guard<std::mutex> l(pmu_);
        status_ = "could not start the video thread";
        return false;
    }
    return true;
}

void Receiver::stop() {
    running_ = false;
    thread_.join();
}

void Receiver::threadMain(void* self) { static_cast<Receiver*>(self)->run(); }

void Receiver::onRtp(uint16_t seq, uint32_t ts, bool marker, const uint8_t* payload, size_t n) {
    std::lock_guard<std::mutex> l(qmu_);
    if (queue_.size() >= cfg_.maxPackets) return;   // the receiver thread will notice the overload and start over
    queue_.push_back(Raw{seq, ts, marker, std::vector<uint8_t>(payload, payload + n)});
}

void Receiver::onRtx(uint32_t ts, bool marker, const uint8_t* payload, size_t n) {
    if (n < 3) return;
    const uint16_t orig = (uint16_t)(((uint16_t)payload[0] << 8) | payload[1]);
    {
        std::lock_guard<std::mutex> pl(pmu_);
        stats_.rtxPackets++;
    }
    std::lock_guard<std::mutex> l(qmu_);
    if (queue_.size() >= cfg_.maxPackets) return;
    queue_.push_back(Raw{orig, ts, marker, std::vector<uint8_t>(payload + 2, payload + n)});
}

bool Receiver::wantsKeyframe(int64_t nowMs) {
    if (!needsKey_.load()) return false;
    if (nowMs - lastKeyRequestMs_ < cfg_.keyframeRetryMs) return false;
    lastKeyRequestMs_ = nowMs;
    return true;
}

void Receiver::takeNacks(std::vector<uint16_t>& out) {
    std::lock_guard<std::mutex> l(pmu_);
    out.insert(out.end(), nacks_.begin(), nacks_.end());
    nacks_.clear();
}

bool Receiver::takePicture(Picture& out) {
    std::lock_guard<std::mutex> l(pmu_);
    if (latest_.seq == 0 || latest_.seq == taken_) return false;
    out.width = latest_.width;
    out.height = latest_.height;
    out.seq = latest_.seq;
    out.rgba = latest_.rgba;   // a copy: the decoder thread keeps writing into latest_
    taken_ = latest_.seq;
    return true;
}

Receiver::Stats Receiver::stats() const {
    std::lock_guard<std::mutex> l(pmu_);
    return stats_;
}

std::string Receiver::status() const {
    std::lock_guard<std::mutex> l(pmu_);
    return status_;
}

// One whole frame: DAVE, then (re)open the decoder if the size changed, decode, convert, publish.
bool Receiver::handleFrame(H264Depacketizer::Frame& f, std::unique_ptr<IDecoder>& dec, int& decW, int& decH, Picture& pic, std::vector<uint8_t>& clear) {
    if (cfg_.decrypt) {
        clear.clear();
        if (!cfg_.decrypt(f.annexb.data(), f.annexb.size(), clear)) {
            std::lock_guard<std::mutex> l(pmu_);
            stats_.decryptFailures++;
            needsKey_ = true;
            return false;
        }
        f.annexb.swap(clear);
    }
    if (f.key) {   // a keyframe says how big the picture is: (re)open the decoder when that changes
        SpsInfo sps;
        std::string spsHex;
        forEachNal(f.annexb.data(), f.annexb.size(), [&](const uint8_t* nal, size_t n) {
            if (!sps.ok && (nal[0] & 0x1F) == kNalSps && parseSps(nal, n, sps)) {
                static const char* hexd = "0123456789abcdef";
                for (size_t i = 0; i < n && i < 16; i++) { spsHex += hexd[nal[i] >> 4]; spsHex += hexd[nal[i] & 15]; spsHex += ' '; }
            }
        });
        if (sps.ok && (!dec || sps.width != decW || sps.height != decH)) {
            note("[Video] keyframe: profile " + std::to_string(sps.profile) + " level " + std::to_string(sps.level) + ", " + std::to_string(sps.width) + "x" +
                 std::to_string(sps.height) + (sps.frameMbsOnly ? "" : ", interlaced") + ", " + std::to_string(f.annexb.size()) + " bytes, SPS " + spsHex);
            dec.reset();
            if (!cfg_.decoder) {
                std::lock_guard<std::mutex> l(pmu_);
                status_ = "no video decoder on this platform";
                return false;
            }
            dec = cfg_.decoder();
            std::string err;
            if (!dec || !dec->open(sps.width, sps.height, &err)) {
                dec.reset();
                std::lock_guard<std::mutex> l(pmu_);
                status_ = err.empty() ? "the video decoder would not open" : err;
                needsKey_ = true;
                return false;
            }
            decW = sps.width;
            decH = sps.height;
            std::lock_guard<std::mutex> l(pmu_);
            status_.clear();
            stats_.width = decW;
            stats_.height = decH;
        }
    }
    if (!dec) { needsKey_ = true; return false; }   // nothing opened yet: only a keyframe can start it
    if (f.key) {
        const int was = clampSpsLevel(f.annexb.data(), f.annexb.size(), cfg_.maxLevel);
        if (was && !levelNoted_) {
            levelNoted_ = true;
            note("[Video] the stream says level " + std::to_string(was) + ", the decoder takes up to " + std::to_string(cfg_.maxLevel) + ": announcing that instead");
        }
    }
    Nv12 nv;
    const int64_t t0 = nettime::nowMs();
    if (!dec->decode(f.annexb.data(), f.annexb.size(), nv)) {
        if (errorsLogged_++ < 4) {   // what the decoder refused: the NALs of the frame, to compare with what a working stream looks like
            std::string nals;
            forEachNal(f.annexb.data(), f.annexb.size(), [&](const uint8_t* nal, size_t n) {
                nals += std::to_string(nal[0] & 0x1F) + "(" + std::to_string(n) + ") ";
            });
            note(std::string("[Video] the decoder refused a ") + (f.key ? "keyframe" : "frame") + " of " + std::to_string(f.annexb.size()) + " bytes, NALs: " + nals);
        }
        std::lock_guard<std::mutex> l(pmu_);
        stats_.decodeErrors++;
        needsKey_ = true;
        return false;
    }
    nv12ToRgba(nv, chooseScale(nv.width, cfg_.maxWidth), pic);
    const int ms = (int)(nettime::nowMs() - t0);
    std::lock_guard<std::mutex> l(pmu_);
    stats_.decoded++;
    stats_.lastDecodeMs = ms;
    pic.seq = latest_.seq + 1;
    latest_ = std::move(pic);
    pic = Picture();
    return true;
}

void Receiver::run() {
    std::unique_ptr<IDecoder> dec;
    int decW = 0, decH = 0;
    Picture pic;
    std::vector<uint8_t> clear;
    std::vector<Raw> batch;
    std::vector<H264Depacketizer::Frame> frames;
    struct Paced { H264Depacketizer::Frame f; int64_t sched; };
    std::deque<Paced> pend;
    bool clockSet = false;
    uint32_t ts0 = 0;
    int64_t baseMs = 0;
    while (running_) {
        batch.clear();
        {
            std::lock_guard<std::mutex> l(qmu_);
            batch.swap(queue_);
        }
        const int64_t now = nettime::nowMs();
        if (batch.size() >= cfg_.maxPackets) {   // the receiver cannot keep up (or was stopped by a slow decode): start over at a keyframe
            depack_.reset();
            needsKey_ = true;
            std::lock_guard<std::mutex> l(pmu_);
            stats_.droppedBacklog++;
            batch.clear();
        }
        frames.clear();
        for (const Raw& r : batch) depack_.push(r.seq, r.ts, r.marker, r.payload.data(), r.payload.size(), now, frames);
        depack_.poll(now, frames);
        std::vector<uint16_t> nk;
        depack_.collectNacks(now, nk);
        {
            std::lock_guard<std::mutex> l(pmu_);
            stats_.rtp = depack_.stats();
            if (!nk.empty() && nacks_.size() < 256) nacks_.insert(nacks_.end(), nk.begin(), nk.end());
        }
        // Playout: frames come out of the network in bursts (a whole frame or two at once, then nothing for a while). Showing them as
        // they come looks like stutter, so each is held until its place in the sender's rhythm (RTP clock, 90 kHz) plus a cushion.
        // A frame that arrives later than its place pushes the whole schedule back; a schedule that ran far ahead eases back.
        const int playout = playoutMs_.load();
        bool decodedOk = false;
        bool anyDecoded = false;
        if (playout <= 0) {
            for (Paced& p : pend) { decodedOk = handleFrame(p.f, dec, decW, decH, pic, clear); anyDecoded = true; }
            pend.clear();
            clockSet = false;
            for (H264Depacketizer::Frame& f : frames) { decodedOk = handleFrame(f, dec, decW, decH, pic, clear); anyDecoded = true; }
        } else {
            for (H264Depacketizer::Frame& f : frames) {
                const int64_t offs = clockSet ? (int64_t)(int32_t)(f.timestamp - ts0) / 90 : 0;
                if (!clockSet || offs < -1000 || offs > 600000) {   // the first frame, or the sender's clock jumped
                    clockSet = true;
                    ts0 = f.timestamp;
                    baseMs = now + playout;
                }
                const int64_t o = (int64_t)(int32_t)(f.timestamp - ts0) / 90;
                int64_t sched = baseMs + o;
                if (now > sched) { baseMs += now - sched; sched = now; }                          // late: the schedule moves back
                else if (sched - now > playout + 60) baseMs -= (sched - now - playout) / 8 + 1;   // running ahead: ease back
                if (!pend.empty() && sched < pend.back().sched) sched = pend.back().sched;       // never out of order
                pend.push_back(Paced{std::move(f), sched});
            }
            if (pend.size() > 90) { baseMs = now; for (Paced& p : pend) p.sched = now; }          // far too much waiting: catch up at once
            while (!pend.empty() && now >= pend.front().sched) {
                decodedOk = handleFrame(pend.front().f, dec, decW, decH, pic, clear);
                anyDecoded = true;
                pend.pop_front();
            }
        }
        if (depack_.wantsKeyframe()) needsKey_ = true;
        else if (decodedOk) needsKey_ = false;   // the last frame decoded: what was missing is back
        if (batch.empty() && !anyDecoded) nettime::sleepMs(pend.empty() ? 3 : 2);
    }
}


} // namespace video
