// Sound effects: the ringtone of an incoming call and the "ding" of a notification.
//
// Clips are 48 kHz stereo 16-bit (what the speakers and the call mixer speak). They come from the SD card
// (sd:/wiiu/apps/DiiscordU/ringtone.wav|mp3 and notification.wav|mp3) and, when no usable file is there, from a built-in
// synthesised fallback, so there is always a sound. Pure code: no SDL, no threads of its own; the platform side
// (platform/sfx_wiiu.cpp) and the call engine just ask the Mixer for samples.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace sfx {

constexpr int kRate = 48000;

struct Clip {
    std::vector<int16_t> pcm;   // interleaved stereo
    size_t frames() const { return pcm.size() / 2; }
    bool ok() const { return pcm.size() >= 2; }
};

// Decoders. They stop after `maxSeconds` of audio so a huge file cannot eat the console's memory.
bool decodeWav(const uint8_t* data, size_t size, Clip& out, double maxSeconds = 20.0);   // PCM 8/16/24/32-bit and 32-bit float, mono or stereo, any rate
bool decodeMp3(const uint8_t* data, size_t size, Clip& out, double maxSeconds = 20.0);
bool decodeAny(const uint8_t* data, size_t size, Clip& out, double maxSeconds = 20.0);   // looks at the first bytes, not the extension
// Reads `<base>.wav` then `<base>.mp3` (base without extension). false when neither exists or decodes.
bool loadClip(const std::string& base, Clip& out, double maxSeconds = 20.0);

// The fallbacks.
Clip synthRingtone();
Clip synthNotification();

// Mixes up to two sounds into a stereo buffer. mix() runs on the audio thread and never blocks: if a control call holds the
// lock at that moment it adds nothing for that one buffer.
class Mixer {
public:
    enum Id { Ringtone = 0, Notification = 1, Count = 2 };
    void setClip(Id id, Clip&& clip);
    bool hasClip(Id id) const;
    void play(Id id, bool loop);
    void stop(Id id);
    void stopAll();
    bool playing(Id id) const;
    bool anyPlaying() const;
    void setVolume(int percent);                 // 0..100
    void mix(int16_t* stereo, size_t frames);    // ADDS to what is already in the buffer, clipping at the ends
private:
    struct Voice { Clip clip; size_t pos = 0; bool on = false, loop = false; };
    mutable std::mutex mu_;
    Voice v_[Count];
    int volume_ = 80;
};

} // namespace sfx
