#include "home_led.h"

namespace app {

void HomeLed::notify(long long nowMs) {
    if (!cfg_.message) return;
    pending_ = true;
    pendingSince_ = nowMs;
}

void HomeLed::acknowledge(long long nowMs) {
    if (pending_ && nowMs - pendingSince_ >= kMinShownMs) pending_ = false;
}

void HomeLed::preview(const led::Pattern& p, long long nowMs, long long durationMs) {
    previewPat_ = led::clamped(p);
    previewPreset_ = -1;
    previewStart_ = nowMs;
    previewUntil_ = nowMs + durationMs;
    mode_ = 0;   // restart
}

void HomeLed::previewPreset(int preset, long long nowMs, long long durationMs) {
    previewPreset_ = preset;
    previewStart_ = nowMs;
    previewUntil_ = nowMs + durationMs;
    mode_ = 0;
}

void HomeLed::apply(bool on, int slot) {
    if (known_ && on == lit_ && (!on || slot == slot_)) return;
    known_ = true;
    lit_ = on;
    if (on) slot_ = slot;
    if (sink_) sink_(on, slot);
}

void HomeLed::update(long long nowMs, bool ringing, bool suppress) {
    if (pending_ && nowMs - pendingSince_ > kMaxShownMs) pending_ = false;
    int mode = 0;
    int preset = -1;
    if (previewUntil_ > nowMs) { mode = 3; preset = previewPreset_; }
    else if (!suppress && ringing && cfg_.call) { mode = 2; preset = cfg_.callPreset; }
    else if (!suppress && pending_ && cfg_.message) { mode = 1; preset = cfg_.messagePreset; }
    if (mode != mode_) { mode_ = mode; runStart_ = nowMs; }
    if (mode == 0) { apply(false, 0); return; }
    if (mode == 3 && previewPreset_ < 0) { apply(led::stateAt(previewPat_, nowMs - previewStart_), 0); return; }
    const int slot = led::hardwareSlot(preset);
    if (slot >= 0) { apply(true, slot); return; }
    const long long start = mode == 3 ? previewStart_ : runStart_;
    apply(led::stateAt(led::presetPattern(preset, cfg_.custom), nowMs - start), 0);
}

void HomeLed::shutdown() {
    pending_ = false;
    mode_ = 0;
    previewUntil_ = 0;
    if (known_ && lit_) apply(false, 0);
}

} // namespace app
