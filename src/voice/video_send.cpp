#include "video_send.h"

#include <algorithm>
#include <cstring>

#include "../net/net_time.h"

namespace video {

// ---- scaling ---------------------------------------------------------------------------------------------------------------------

// Averages the source block that each destination sample covers (a box filter: no aliasing, and cheap enough for 640x480 -> 320x240 at
// 30 pictures a second on the console's CPU).
static void scalePlane(const uint8_t* src, int srcPitch, int sw, int sh, int step, int off, uint8_t* dst, int dstPitch, int dw, int dh) {
    for (int y = 0; y < dh; y++) {
        const int y0 = (int)((int64_t)y * sh / dh), y1 = std::max(y0 + 1, (int)((int64_t)(y + 1) * sh / dh));
        for (int x = 0; x < dw; x++) {
            const int x0 = (int)((int64_t)x * sw / dw), x1 = std::max(x0 + 1, (int)((int64_t)(x + 1) * sw / dw));
            uint32_t sum = 0;
            for (int yy = y0; yy < y1; yy++) {
                const uint8_t* row = src + (size_t)yy * srcPitch + off;
                for (int xx = x0; xx < x1; xx++) sum += row[xx * step];
            }
            const uint32_t cnt = (uint32_t)((y1 - y0) * (x1 - x0));
            dst[(size_t)y * dstPitch + (size_t)x * step] = (uint8_t)((sum + cnt / 2) / cnt);
        }
    }
}

void scaleNv12(const Nv12& src, int dstW, int dstH, std::vector<uint8_t>& dst) {
    dst.assign((size_t)dstW * dstH * 3 / 2, 128);
    if (!src.y || !src.uv || src.width < 2 || src.height < 2 || dstW < 2 || dstH < 2) return;
    scalePlane(src.y, src.yPitch, src.width, src.height, 1, 0, dst.data(), dstW, dstW, dstH);
    uint8_t* uv = dst.data() + (size_t)dstW * dstH;
    for (int c = 0; c < 2; c++)
        scalePlane(src.uv, src.uvPitch, src.width / 2, src.height / 2, 2, c, uv + c, dstW, dstW / 2, dstH / 2);
}

// ---- packetization ---------------------------------------------------------------------------------------------------------------

void packetizeH264(const uint8_t* annexb, size_t n, size_t maxPayload, std::vector<std::vector<uint8_t>>& out) {
    out.clear();
    if (maxPayload < 64) maxPayload = 64;
    struct Nal { const uint8_t* p; size_t n; };
    std::vector<Nal> nals;
    forEachNal(annexb, n, [&](const uint8_t* p, size_t k) { if (k > 0) nals.push_back({p, k}); });
    for (size_t i = 0; i < nals.size(); i++) {
        const Nal& a = nals[i];
        // SPS + PPS travel together in one STAP-A, so a receiver that joins at a keyframe has both from its first packet.
        if ((a.p[0] & 0x1F) == kNalSps && i + 1 < nals.size() && (nals[i + 1].p[0] & 0x1F) == kNalPps &&
            1 + 2 + a.n + 2 + nals[i + 1].n <= maxPayload) {
            const Nal& b = nals[i + 1];
            std::vector<uint8_t> p;
            p.push_back((uint8_t)((a.p[0] & 0x60) | kNalStapA));
            p.push_back((uint8_t)(a.n >> 8)); p.push_back((uint8_t)a.n);
            p.insert(p.end(), a.p, a.p + a.n);
            p.push_back((uint8_t)(b.n >> 8)); p.push_back((uint8_t)b.n);
            p.insert(p.end(), b.p, b.p + b.n);
            out.push_back(std::move(p));
            i++;
            continue;
        }
        if (a.n <= maxPayload) { out.emplace_back(a.p, a.p + a.n); continue; }
        // FU-A: the NAL header byte is replaced by an indicator (its F/NRI bits, type 28) and an FU header (start / end, the real type).
        const uint8_t indicator = (uint8_t)((a.p[0] & 0xE0) | kNalFuA), type = a.p[0] & 0x1F;
        const size_t chunk = maxPayload - 2;
        size_t off = 1;
        while (off < a.n) {
            const size_t take = std::min(chunk, a.n - off);
            std::vector<uint8_t> p;
            p.reserve(take + 2);
            p.push_back(indicator);
            p.push_back((uint8_t)((off == 1 ? 0x80 : 0) | (off + take == a.n ? 0x40 : 0) | type));
            p.insert(p.end(), a.p + off, a.p + off + take);
            out.push_back(std::move(p));
            off += take;
        }
    }
}

// ---- RTCP ------------------------------------------------------------------------------------------------------------------------

void parseRtcpFeedback(const uint8_t* p, size_t n, uint32_t mediaSsrc, RtcpFeedback& out) {
    size_t off = 0;
    while (off + 4 <= n) {
        if ((p[off] >> 6) != 2) return;
        const int fmt = p[off] & 0x1F, pt = p[off + 1];
        const size_t len = ((size_t)((p[off + 2] << 8) | p[off + 3]) + 1) * 4;
        if (off + len > n) return;
        if (len >= 12) {
            const uint32_t target = ((uint32_t)p[off + 8] << 24) | ((uint32_t)p[off + 9] << 16) | ((uint32_t)p[off + 10] << 8) | p[off + 11];
            if (target == mediaSsrc) {
                if (pt == 206 && (fmt == 1 || fmt == 4)) out.pli = true;                      // PLI / FIR
                else if (pt == 205 && fmt == 1) {                                             // generic NACK: (pid, blp) pairs
                    for (size_t q = off + 12; q + 4 <= off + len; q += 4) {
                        const uint16_t pid = (uint16_t)((p[q] << 8) | p[q + 1]), blp = (uint16_t)((p[q + 2] << 8) | p[q + 3]);
                        out.nacks.push_back(pid);
                        for (int b = 0; b < 16; b++) if (blp & (1u << b)) out.nacks.push_back((uint16_t)(pid + 1 + b));
                    }
                }
            }
        }
        off += len;
    }
}

size_t buildSenderReport(uint32_t ssrc, uint64_t ntpMicros, uint32_t rtpTimestamp, uint32_t packets, uint32_t octets, uint8_t out[28]) {
    auto put32 = [&](size_t at, uint32_t v) { out[at] = (uint8_t)(v >> 24); out[at + 1] = (uint8_t)(v >> 16); out[at + 2] = (uint8_t)(v >> 8); out[at + 3] = (uint8_t)v; };
    out[0] = 0x80;          // version 2, no report blocks
    out[1] = 200;           // SR
    out[2] = 0; out[3] = 6; // 28 bytes = 6 words after the first
    put32(4, ssrc);
    // NTP time: seconds since 1900 and a 32-bit fraction
    const uint64_t secs = ntpMicros / 1000000 + 2208988800ull;
    const uint64_t frac = ((ntpMicros % 1000000) << 32) / 1000000;
    put32(8, (uint32_t)secs);
    put32(12, (uint32_t)frac);
    put32(16, rtpTimestamp);
    put32(20, packets);
    put32(24, octets);
    return 28;
}

// ---- the sender ------------------------------------------------------------------------------------------------------------------

VideoSender::VideoSender(const Config& cfg) : cfg_(cfg) {}
VideoSender::~VideoSender() { stop(); }

bool VideoSender::start(std::string* error) {
    if (running_) return true;
    if (!cfg_.encoder) { if (error) *error = "no video encoder in this build"; return false; }
    running_ = true;
    wantKey_ = true;
    if (!thread_.start(&VideoSender::threadMain, this, 512 * 1024)) {
        running_ = false;
        if (error) *error = "could not start the video encoder thread";
        return false;
    }
    return true;
}

void VideoSender::stop() {
    running_ = false;
    thread_.join();
}

void VideoSender::submit(const Nv12& f, int64_t nowMs) {
    if (!running_ || !f.y || !f.uv) return;
    std::lock_guard<std::mutex> l(inMu_);
    // The camera runs at 15 or 30 pictures a second; ask for fewer than that and the rest are skipped, evenly (a schedule that
    // catches up, not "at least 1/fps since the last one", which would turn 30 into 15 for a 24 fps target).
    const int64_t step = 1000 / std::max(1, cfg_.fps);
    if (nextAcceptMs_ != 0 && nowMs + 3 < nextAcceptMs_) return;
    nextAcceptMs_ = (nextAcceptMs_ == 0 || nowMs - nextAcceptMs_ > step) ? nowMs + step : nextAcceptMs_ + step;
    inW_ = cfg_.width;
    inH_ = cfg_.height;
    if (f.width == inW_ && f.height == inH_) {          // already the right size: pack the pitches away
        inFrame_.resize((size_t)inW_ * inH_ * 3 / 2);
        for (int y = 0; y < inH_; y++) memcpy(&inFrame_[(size_t)y * inW_], f.y + (size_t)y * f.yPitch, (size_t)inW_);
        uint8_t* uv = &inFrame_[(size_t)inW_ * inH_];
        for (int y = 0; y < inH_ / 2; y++) memcpy(uv + (size_t)y * inW_, f.uv + (size_t)y * f.uvPitch, (size_t)inW_);
    } else {
        scaleNv12(f, inW_, inH_, inFrame_);
    }
    if (inFresh_) { std::lock_guard<std::mutex> o(outMu_); stats_.framesDropped++; }   // the encoder never got to the last one
    inFresh_ = true;
    inMs_ = nowMs;
    std::lock_guard<std::mutex> o(outMu_);
    stats_.framesIn++;
}

void VideoSender::threadMain(void* self) { static_cast<VideoSender*>(self)->run(); }

void VideoSender::run() {
    std::unique_ptr<IEncoder> enc = cfg_.encoder();
    std::string err;
    if (!enc || !enc->open(cfg_.width, cfg_.height, cfg_.fps, cfg_.bitrateKbps, &err)) {
        if (cfg_.log) cfg_.log("[Camera] the encoder did not open: " + err);
        running_ = false;
        return;
    }
    if (cfg_.log) cfg_.log("[Camera] encoder open: " + std::to_string(cfg_.width) + "x" + std::to_string(cfg_.height) + " @ " +
                           std::to_string(cfg_.fps) + " fps, " + std::to_string(cfg_.bitrateKbps) + " kbit/s");
    std::vector<uint8_t> frame, annexb;
    startMs_ = -1;
    while (running_) {
        int64_t ms = 0;
        {
            std::lock_guard<std::mutex> l(inMu_);
            if (inFresh_) { frame.swap(inFrame_); inFresh_ = false; ms = inMs_; }
        }
        if (frame.empty() || ms == 0) { nettime::sleepMs(2); continue; }
        if (startMs_ < 0) { startMs_ = ms; lastKeyMs_ = ms - cfg_.keyIntervalMs; }
        Nv12 pic;
        pic.width = cfg_.width; pic.height = cfg_.height;
        pic.y = frame.data(); pic.yPitch = cfg_.width;
        pic.uv = frame.data() + (size_t)cfg_.width * cfg_.height; pic.uvPitch = cfg_.width;
        const bool key = wantKey_.exchange(false) || ms - lastKeyMs_ >= cfg_.keyIntervalMs;
        bool isKey = false;
        const int64_t t0 = nettime::nowMs();
        const bool ok = enc->encode(pic, key, annexb, isKey);
        const int took = (int)(nettime::nowMs() - t0);
        frame.clear();
        {
            std::lock_guard<std::mutex> o(outMu_);
            stats_.lastEncodeMs = took;
            if (!ok) { stats_.encodeErrors++; wantKey_ = true; continue; }
            if (annexb.empty()) continue;
            stats_.framesEncoded++;
            if (isKey) stats_.keyframes++;
        }
        if (isKey) lastKeyMs_ = ms;
        produce(annexb, tsBase_ + (uint32_t)((ms - startMs_) * 90));   // 90 kHz clock
    }
}

void VideoSender::produce(std::vector<uint8_t>& annexb, uint32_t ts) {
    std::vector<uint8_t> enc;
    const std::vector<uint8_t>* au = &annexb;
    if (cfg_.encrypt) {
        if (!cfg_.encrypt(annexb.data(), annexb.size(), enc) || enc.empty()) {
            std::lock_guard<std::mutex> o(outMu_);
            stats_.encryptFailures++;
            wantKey_ = true;       // this frame never left, so what follows depends on a picture nobody has
            return;
        }
        au = &enc;
    }
    std::vector<std::vector<uint8_t>> payloads;
    packetizeH264(au->data(), au->size(), cfg_.maxPayload, payloads);
    if (payloads.empty()) return;
    std::lock_guard<std::mutex> o(outMu_);
    if (out_.size() + payloads.size() > 600) {          // the media thread is not draining (socket trouble): start over at a keyframe
        out_.clear();
        stats_.queueOverflows++;
        wantKey_ = true;
        return;
    }
    for (size_t i = 0; i < payloads.size(); i++) {
        SendPacket p;
        p.seq = nextSeq_++;
        p.timestamp = ts;
        p.marker = i + 1 == payloads.size();
        p.payload = std::move(payloads[i]);
        stats_.packets++;
        stats_.bytes += p.payload.size();
        history_.push_back(p);
        if (history_.size() > cfg_.historyPackets) history_.pop_front();
        out_.push_back(std::move(p));
    }
    lastTs_ = ts;
}

bool VideoSender::pop(SendPacket& out) {
    std::lock_guard<std::mutex> o(outMu_);
    if (out_.empty()) return false;
    out = std::move(out_.front());
    out_.pop_front();
    if (!out.rtx) { packetsSent_++; octetsSent_ += (uint32_t)out.payload.size(); }
    return true;
}

void VideoSender::onNack(const std::vector<uint16_t>& seqs) {
    std::lock_guard<std::mutex> o(outMu_);
    int missed = 0;
    for (uint16_t s : seqs) {
        const SendPacket* found = nullptr;
        for (const SendPacket& h : history_) if (h.seq == s) { found = &h; break; }
        if (!found || out_.size() > 300) { stats_.nacksUnanswered++; missed++; continue; }
        SendPacket r;
        r.rtx = true;
        r.seq = s;
        r.timestamp = found->timestamp;
        r.marker = found->marker;
        r.payload.reserve(found->payload.size() + 2);
        r.payload.push_back((uint8_t)(s >> 8));
        r.payload.push_back((uint8_t)s);
        r.payload.insert(r.payload.end(), found->payload.begin(), found->payload.end());
        out_.push_back(std::move(r));
        stats_.retransmitted++;
    }
    if (missed > 0) wantKey_ = true;      // what they need is gone from the history: a keyframe fixes everything at once
}

VideoSender::Stats VideoSender::stats() const {
    std::lock_guard<std::mutex> o(outMu_);
    Stats s = stats_;
    s.bitrateKbps = cfg_.bitrateKbps;
    return s;
}

} // namespace video
