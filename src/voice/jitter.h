// One speaker's receive buffer: a few packets in fixed slots, put back in order, handed out one per 20 ms tick.
//
// push() files a packet by sequence number (late and duplicate ones are dropped). pop() is called every 20 ms and answers with
// the next frame, "lost" (the caller runs the decoder's concealment), or "nothing" (the speaker has stopped). A speaker starts
// playing only after `depth` frames are in, which absorbs network jitter at a cost of depth x 20 ms. The depth adapts: a frame that
// arrives after its turn means the buffer was too shallow (depth + 1, up to the limit); a long quiet stretch lets it shrink again
// (down to the floor). A buffer that has grown deep after a burst drops its oldest frames, so the delay does not stay.
#pragma once
#include <cstdint>
#include <cstring>

#include "config.h"

namespace voice {

class Jitter {
public:
    enum Result { Nothing = 0, Frame = 1, Lost = 2 };

    void reset() { const int lo = lo_, hi = hi_; *this = Jitter(); setLimits(lo, hi); }

    // Floor and ceiling of the adaptive depth, in frames (the ceiling must leave room in the slots).
    void setLimits(int lo, int hi) {
        lo_ = lo < 1 ? 1 : lo;
        hi_ = hi < lo_ ? lo_ : hi > kJitterSlots - 3 ? kJitterSlots - 3 : hi;
        if (lo_ > hi_) lo_ = hi_;
        if (depth_ < lo_) depth_ = lo_;
        if (depth_ > hi_) depth_ = hi_;
    }
    int depth() const { return depth_; }
    int jitterMs() const { return jit16_ / 16; }

    // nowMs (optional, 0 = unknown): when the packet arrived. With it the buffer measures how unevenly packets come in (RFC 3550's
    // interarrival jitter) and sizes itself to that: deeper at once when the network turns rough, shallower again after ~3 s of calm,
    // instead of waiting out a fixed 10 s per frame after every late packet.
    void push(uint16_t seq, const uint8_t* data, size_t len, uint32_t nowMs = 0) {
        if (len == 0 || len > kSlotBytes) return;
        if (started_ && (int16_t)(seq - next_) < 0) { late_++; grow(); return; }   // too late: its slot has already played
        if (!started_) { next_ = seq; started_ = true; }
        // A jump far beyond the window: the stream restarted (or we missed a lot): follow it.
        if ((int16_t)(seq - next_) >= kJitterSlots) { clearSlots(); next_ = seq; }
        Slot& s = slots_[seq & (kJitterSlots - 1)];
        if (s.used && s.seq == seq) return;                                // duplicate
        if (s.used) held_--;                                               // an older packet that never played: replaced
        s.used = true;
        s.seq = seq;
        s.len = (uint16_t)len;
        memcpy(s.data, data, len);
        held_++;
        idle_ = 0;
        observe(seq, nowMs);
    }

    // Writes the frame's address to *data/*len when the result is Frame; the pointer stays valid until the next push/pop.
    Result pop(const uint8_t** data, size_t* len) {
        if (!started_) return Nothing;
        if (!playing_) {
            if (held_ < depth_) return Nothing;
            playing_ = true;
        }
        // Too much waiting (a burst arrived): drop the oldest so the delay comes back down.
        while (held_ > depth_ + 2) {
            Slot& o = slots_[next_ & (kJitterSlots - 1)];
            if (o.used && o.seq == next_) { o.used = false; held_--; }
            next_++;
            skipped_++;
        }
        if (haveEst_) {
            const int want = targetDepth();
            if (want > depth_) { depth_ = want; quiet_ = 0; }
            else if (++quiet_ >= kShrinkAfterEst) { quiet_ = 0; if (want < depth_ && depth_ > lo_) depth_--; }
        } else if (++quiet_ >= kShrinkAfter) { quiet_ = 0; if (depth_ > lo_) depth_--; }
        Slot& s = slots_[next_ & (kJitterSlots - 1)];
        if (s.used && s.seq == next_) {
            s.used = false;
            held_--;
            next_++;
            lastLen_ = 0;
            *data = s.data;
            *len = s.len;
            idle_ = 0;
            return Frame;
        }
        if (held_ > 0) {                      // something newer is waiting: this one is lost, conceal and move on
            next_++;
            lost_++;
            quiet_ = 0;
            return Lost;
        }
        // Nothing buffered: conceal briefly (the next packet may just be late), then call the speaker finished.
        if (++idle_ <= 3) { next_++; lost_++; quiet_ = 0; return Lost; }
        playing_ = false;
        started_ = false;
        grow();                               // the stream ran dry: start the next burst with a deeper cushion
        return Nothing;
    }

    // After pop() answered Lost: the frame after the lost one, if it is already here (it carries Opus's in-band recovery of the lost one).
    bool peekNext(const uint8_t** data, size_t* len) const {
        const Slot& s = slots_[next_ & (kJitterSlots - 1)];
        if (!s.used || s.seq != next_) return false;
        *data = s.data;
        *len = s.len;
        return true;
    }

    bool active() const { return playing_ || held_ > 0; }
    int held() const { return held_; }
    uint32_t lost() const { return lost_; }
    uint32_t late() const { return late_; }
    uint32_t skipped() const { return skipped_; }

private:
    struct Slot { bool used = false; uint16_t seq = 0, len = 0; uint8_t data[kSlotBytes]; };
    void observe(uint16_t seq, uint32_t nowMs) {
        if (nowMs == 0) return;
        if (!haveArr_) { haveArr_ = true; lastSeq_ = seq; lastArr_ = nowMs; return; }
        const int ds = (int16_t)(seq - lastSeq_);
        if (ds <= 0 || ds > 50) { lastSeq_ = seq; lastArr_ = nowMs; return; }   // a reordered packet or a restart: no sample
        const int d = (int)(nowMs - lastArr_) - ds * kFrameMs;                   // how much later (or earlier) than the 20 ms rhythm
        const int a = d < 0 ? -d : d;
        jit16_ += (a * 16 - jit16_) / 16;
        lastSeq_ = seq;
        lastArr_ = nowMs;
        if (++samples_ >= 25) haveEst_ = true;                                   // half a second of packets before it is trusted
    }
    int targetDepth() const {
        const int ms = 3 * (jit16_ / 16) + 10;                                   // three times the usual deviation, plus a little for tick timing
        int f = (ms + kFrameMs - 1) / kFrameMs;
        return f < lo_ ? lo_ : f > hi_ ? hi_ : f;
    }
    void grow() { quiet_ = 0; if (depth_ < hi_) depth_++; }
    static constexpr int kShrinkAfterEst = 150;   // ticks (3 s) the measured jitter has to stay below the depth before it drops by one
    static constexpr int kShrinkAfter = 500;   // ticks (10 s) without a late or lost frame before the depth drops by one
    void clearSlots() { for (auto& s : slots_) s.used = false; held_ = 0; }
    Slot slots_[kJitterSlots];
    uint16_t next_ = 0;
    bool started_ = false, playing_ = false;
    int held_ = 0, idle_ = 0;
    bool haveArr_ = false, haveEst_ = false;
    uint16_t lastSeq_ = 0;
    uint32_t lastArr_ = 0;
    int jit16_ = 0, samples_ = 0;                      // jitter in 1/16 ms
    uint32_t lastLen_ = 0, lost_ = 0, late_ = 0, skipped_ = 0;
    int lo_ = kJitterPrefill, hi_ = kJitterAdaptMax, depth_ = kJitterPrefill, quiet_ = 0;
};

} // namespace voice
