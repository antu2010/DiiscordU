// Plays the ringtone and the notification sound: loads the clips, opens the speakers when something has to sound (and closes them
// again when it is quiet, so the call audio can have them), and while a call runs hands the sounds to the call engine instead.
//
// Threads: every method is meant for the UI / app thread (they are quick). Only the Mixer is touched from the audio thread.
#pragma once
#include <memory>
#include <string>

#include "sfx.h"
#include "sfx_device.h"

namespace sfx {

class Player {
public:
    // `dev` may be null (a PC / the host tests): the sounds are then only mixed, nobody listens.
    explicit Player(std::unique_ptr<Device> dev);
    ~Player();

    // Loads <dataDir>/ringtone.(wav|mp3) and notification.(wav|mp3); whatever is missing or unreadable gets the built-in sound.
    // Returns what was used, for the log: e.g. "ringtone: file, notification: built-in".
    std::string load(const std::string& dataDir);
    void setVolume(int percent) { mixer_.setVolume(percent); }

    void startRingtone();      // loops until stopRingtone()
    void stopRingtone();
    void playNotification();
    void previewRingtone();    // once, not looping (Settings > Notifications > test)
    void releaseDevice();      // a call is about to open the speakers itself: stop everything, let go of them
    void tick();               // once per frame: lets go of the speakers after a moment of quiet (unless start() was called)
    // Takes the speakers now and keeps them (silent until something sounds): an app that never starts the console's audio leaves
    // the Wii U menu's loading music playing. A call still gets them (they are released for it and taken back after it).
    void start();

    Mixer& mixer() { return mixer_; }
    bool deviceOpen() const { return dev_ && dev_->isOpen(); }
    bool ringing() const { return mixer_.playing(Mixer::Ringtone); }

private:
    void ensureOutput();       // the speakers, unless a call is running (then the engine mixes us)
    Mixer mixer_;
    std::unique_ptr<Device> dev_;
    int quietFrames_ = 0;
    bool keepOpen_ = false;
    int holdFrames_ = 0;       // after releaseDevice() / a call: do not take the speakers back yet
};

} // namespace sfx
