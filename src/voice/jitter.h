// One speaker's receive buffer: a few packets in fixed slots, put back in order, handed out one per 20 ms tick.
//
// push() files a packet by sequence number (late and duplicate ones are dropped). pop() is called every 20 ms and answers with
// the next frame, "lost" (the caller runs the decoder's concealment), or "nothing" (the speaker has stopped). A speaker starts
// playing only after kJitterPrefill frames are in, which absorbs normal network jitter at a cost of ~40 ms.
#pragma once
#include <cstdint>
#include <cstring>

#include "config.h"

namespace voice {

class Jitter {
public:
    enum Result { Nothing = 0, Frame = 1, Lost = 2 };

    void reset() { *this = Jitter(); }

    void push(uint16_t seq, const uint8_t* data, size_t len) {
        if (len == 0 || len > kSlotBytes) return;
        if (started_ && (int16_t)(seq - next_) < 0) { late_++; return; }   // too late: its slot has already played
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
    }

    // Writes the frame's address to *data/*len when the result is Frame; the pointer stays valid until the next push/pop.
    Result pop(const uint8_t** data, size_t* len) {
        if (!started_) return Nothing;
        if (!playing_) {
            if (held_ < kJitterPrefill) return Nothing;
            playing_ = true;
        }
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
            return Lost;
        }
        // Nothing buffered: conceal briefly (the next packet may just be late), then call the speaker finished.
        if (++idle_ <= 3) { next_++; lost_++; return Lost; }
        playing_ = false;
        started_ = false;
        return Nothing;
    }

    bool active() const { return playing_ || held_ > 0; }
    int held() const { return held_; }
    uint32_t lost() const { return lost_; }
    uint32_t late() const { return late_; }

private:
    struct Slot { bool used = false; uint16_t seq = 0, len = 0; uint8_t data[kSlotBytes]; };
    void clearSlots() { for (auto& s : slots_) s.used = false; held_ = 0; }
    Slot slots_[kJitterSlots];
    uint16_t next_ = 0;
    bool started_ = false, playing_ = false;
    int held_ = 0, idle_ = 0;
    uint32_t lastLen_ = 0, lost_ = 0, late_ = 0;
};

} // namespace voice
