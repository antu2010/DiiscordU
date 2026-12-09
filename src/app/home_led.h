// What the Home button LED should be doing: lit with the user's animation for a new message until they react to it, animated while a
// call rings, off otherwise. Pure logic: the actual LED is behind a sink (platform/led_wiiu.cpp on the console, a fake in the tests).
//
// Steady, Pulse and Fast blink are the LED's own animations (a hardware slot, see led::HwConfig): the sink is told "on, slot N" once and
// the LED does the rest. Double blink and Custom are on / off timing of our own, always on slot 0.
#pragma once
#include <functional>

#include "../util/led_pattern.h"

namespace app {

struct LedConfig {
    bool message = true;                      // light the LED for a message notification
    int messagePreset = led::Steady;
    bool call = true;                         // animate it while a call rings
    int callPreset = led::FastBlink;
    led::Pattern custom;                      // what the "Custom" preset plays (drawn in Settings > Home LED)
};

class HomeLed {
public:
    using Sink = std::function<void(bool on, int slot)>;
    static const long long kMinShownMs = 1500;     // a message light is not cleared by input sooner than this
    static const long long kMaxShownMs = 60000;    // ...and goes out by itself after this

    void setSink(Sink s) { sink_ = std::move(s); }
    void setConfig(const LedConfig& c) { cfg_ = c; }
    const LedConfig& config() const { return cfg_; }

    void notify(long long nowMs);                  // a message worth a notification arrived
    void acknowledge(long long nowMs);             // the user pressed something: the message light may go out
    // Once per frame. `ringing`: a call is ringing; `suppress`: Do Not Disturb. Drives the sink only when the state changes.
    void update(long long nowMs, bool ringing, bool suppress);
    void preview(const led::Pattern& p, long long nowMs, long long durationMs);          // the editor: play this (our timing) for a while
    void previewPreset(int preset, long long nowMs, long long durationMs);               // a settings button: play this preset for a while
    void stopPreview() { previewUntil_ = 0; }
    void shutdown();                               // off, and forget everything

    bool lit() const { return lit_; }
    int slot() const { return slot_; }

private:
    void apply(bool on, int slot);
    LedConfig cfg_;
    Sink sink_;
    bool lit_ = false, known_ = true;      // the LED starts out as the system left it (off): no needless first call
    int slot_ = 0;
    bool pending_ = false;
    long long pendingSince_ = 0;
    long long runStart_ = 0;
    int mode_ = 0;                                 // 0 off, 1 message, 2 call, 3 preview; a change restarts the animation
    led::Pattern previewPat_;
    int previewPreset_ = -1;                       // -1: previewPat_ is what plays
    long long previewStart_ = 0, previewUntil_ = 0;
};

} // namespace app
