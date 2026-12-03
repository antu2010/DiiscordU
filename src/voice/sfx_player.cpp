#include "sfx_player.h"

#include "engine.h"

namespace sfx {

namespace {
void mixThunk(void* ctx, int16_t* stereo, size_t frames) { static_cast<Mixer*>(ctx)->mix(stereo, frames); }
} // namespace

Player::Player(std::unique_ptr<Device> dev) : dev_(std::move(dev)) {
    voice::Engine::instance().setExtraMix(&mixThunk, &mixer_);
}

Player::~Player() {
    voice::Engine::instance().setExtraMix(nullptr, nullptr);
    mixer_.stopAll();
    if (dev_) dev_->close();
}

std::string Player::load(const std::string& dataDir) {
    Clip ring, ding;
    const bool ringFile = loadClip(dataDir + "/ringtone", ring, 20.0);
    const bool dingFile = loadClip(dataDir + "/notification", ding, 8.0);
    mixer_.setClip(Mixer::Ringtone, ringFile ? std::move(ring) : synthRingtone());
    mixer_.setClip(Mixer::Notification, dingFile ? std::move(ding) : synthNotification());
    return std::string("ringtone: ") + (ringFile ? "file" : "built-in") + ", notification: " + (dingFile ? "file" : "built-in");
}

void Player::ensureOutput() {
    if (!dev_ || dev_->isOpen()) return;
    if (voice::Engine::instance().active()) return;   // the call's own speakers play it
    dev_->open(mixer_);
}

void Player::startRingtone() {
    ensureOutput();
    if (!mixer_.playing(Mixer::Ringtone)) mixer_.play(Mixer::Ringtone, true);
    quietFrames_ = 0;
}

void Player::stopRingtone() { mixer_.stop(Mixer::Ringtone); }

void Player::playNotification() {
    ensureOutput();
    mixer_.play(Mixer::Notification, false);
    quietFrames_ = 0;
}

void Player::previewRingtone() {
    ensureOutput();
    mixer_.play(Mixer::Ringtone, false);
    quietFrames_ = 0;
}

void Player::start() {
    keepOpen_ = true;
    ensureOutput();
}

void Player::releaseDevice() {
    holdFrames_ = 600;          // the call is opening the speakers: stay away for up to ten seconds
    mixer_.stopAll();
    if (dev_) dev_->close();
}

void Player::tick() {
    if (keepOpen_ && dev_) {
        if (voice::Engine::instance().active()) { if (dev_->isOpen()) dev_->close(); holdFrames_ = 120; return; }   // the call has them
        if (!dev_->isOpen()) { if (holdFrames_ > 0) holdFrames_--; else ensureOutput(); }
        return;     // kept open: silence is mixed while nothing plays
    }
    if (!dev_ || !dev_->isOpen()) return;
    if (voice::Engine::instance().active()) { dev_->close(); return; }
    if (mixer_.anyPlaying()) { quietFrames_ = 0; return; }
    if (++quietFrames_ > 120) { dev_->close(); quietFrames_ = 0; }   // about two seconds of quiet
}

} // namespace sfx
