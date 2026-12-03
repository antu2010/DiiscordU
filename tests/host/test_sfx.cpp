// Sounds (ringtone / notification): the WAV and MP3 decoders, the built-in fallbacks, the mixer, the player's file loading, and the
// settings that go with them (sound switches, volumes, per-person volume).
#include "check.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

#include "app/settings.h"
#include "voice/sfx.h"
#include "voice/sfx_player.h"

#include "sfx_test_mp3.inc"   // 0.2 s of 880 Hz, mono, 22.05 kHz

using namespace sfx;

static void put16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(x & 255); v.push_back(x >> 8); }
static void put32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; i++) v.push_back((x >> (8 * i)) & 255); }

// A WAV file with `frames` frames of a constant level (so the result is easy to predict).
static std::vector<uint8_t> makeWav(int format, int channels, int rate, int bits, int frames, double level) {
    std::vector<uint8_t> d;
    const int bytes = bits / 8;
    const uint32_t dataLen = (uint32_t)(frames * channels * bytes);
    d.insert(d.end(), {'R', 'I', 'F', 'F'});
    put32(d, 36 + dataLen);
    d.insert(d.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(d, 16);
    put16(d, (uint16_t)format);
    put16(d, (uint16_t)channels);
    put32(d, (uint32_t)rate);
    put32(d, (uint32_t)(rate * channels * bytes));
    put16(d, (uint16_t)(channels * bytes));
    put16(d, (uint16_t)bits);
    d.insert(d.end(), {'d', 'a', 't', 'a'});
    put32(d, dataLen);
    for (int i = 0; i < frames * channels; i++) {
        if (format == 3) { float f = (float)level; uint32_t u; memcpy(&u, &f, 4); put32(d, u); }
        else if (bits == 8) d.push_back((uint8_t)(128 + level * 127));
        else if (bits == 16) put16(d, (uint16_t)(int16_t)(level * 32767));
        else if (bits == 24) { int32_t v = (int32_t)(level * 8388607); d.push_back(v & 255); d.push_back((v >> 8) & 255); d.push_back((v >> 16) & 255); }
        else put32(d, (uint32_t)(int32_t)(level * 2147483647.0));
    }
    return d;
}

int main() {
    // ---- WAV
    {
        Clip c;
        auto w = makeWav(1, 2, 48000, 16, 4800, 0.5);
        CHECK(decodeWav(w.data(), w.size(), c));
        CHECK_EQ(c.frames(), (size_t)4800);
        CHECK_NEAR(c.pcm[0], 16383, 2);
        CHECK_NEAR(c.pcm[1], 16383, 2);

        w = makeWav(1, 1, 24000, 16, 2400, 0.25);                 // mono, half the rate: doubled in length, copied to both sides
        CHECK(decodeWav(w.data(), w.size(), c));
        CHECK_NEAR((double)c.frames(), 4800.0, 2);
        CHECK_NEAR(c.pcm[100], 8191, 3);
        CHECK_EQ(c.pcm[100 * 2], c.pcm[100 * 2 + 1]);

        w = makeWav(1, 2, 44100, 8, 4410, 0.5);
        CHECK(decodeWav(w.data(), w.size(), c));
        CHECK_NEAR((double)c.frames(), 4800.0, 3);
        CHECK_NEAR(c.pcm[200], 16256, 300);

        w = makeWav(1, 2, 48000, 24, 480, -0.5);
        CHECK(decodeWav(w.data(), w.size(), c));
        CHECK_NEAR(c.pcm[10], -16383, 4);

        w = makeWav(1, 2, 48000, 32, 480, 0.5);
        CHECK(decodeWav(w.data(), w.size(), c));
        CHECK_NEAR(c.pcm[10], 16383, 4);

        w = makeWav(3, 2, 48000, 32, 480, 0.5);                   // 32-bit float
        CHECK(decodeWav(w.data(), w.size(), c));
        CHECK_NEAR(c.pcm[10], 16383, 4);

        w = makeWav(1, 2, 48000, 16, 48000 * 3, 0.1);             // longer than the cap: cut
        CHECK(decodeWav(w.data(), w.size(), c, 1.0));
        CHECK_EQ(c.frames(), (size_t)48000);

        // things that are not a usable WAV
        const uint8_t junk[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45};
        CHECK(!decodeWav(junk, sizeof(junk), c));
        CHECK(!decodeWav(junk, 3, c));
        w = makeWav(1, 2, 48000, 16, 100, 0.5);
        auto chopped = std::vector<uint8_t>(w.begin(), w.begin() + 30);   // header cut in the middle
        CHECK(!decodeWav(chopped.data(), chopped.size(), c));
        w = makeWav(1, 6, 48000, 16, 100, 0.5);                           // 6 channels: not supported
        CHECK(!decodeWav(w.data(), w.size(), c));
        w = makeWav(1, 2, 48000, 16, 100, 0.5);
        w.resize(w.size() - 37);                                          // the data chunk claims more than the file holds: use what is there
        CHECK(decodeWav(w.data(), w.size(), c));
        CHECK(c.frames() > 50 && c.frames() < 100);
    }
    // ---- MP3
    {
        Clip c;
        CHECK(decodeMp3(kMp3, sizeof(kMp3), c));
        CHECK(c.frames() > 4000 * 2);                             // ~0.2 s at 22.05 kHz, now at 48 kHz: ~9600 frames
        CHECK(c.frames() < 48000);
        int peak = 0;
        for (int16_t s : c.pcm) peak = std::max(peak, std::abs((int)s));
        CHECK(peak > 3000);                                       // an actual tone, not silence
        Clip c2;
        CHECK(decodeAny(kMp3, sizeof(kMp3), c2));                 // the first bytes decide, not a file name
        CHECK_EQ(c2.frames(), c.frames());
        const uint8_t noise[200] = {0x12, 0x34, 0x56};
        Clip c3;
        CHECK(!decodeMp3(noise, sizeof(noise), c3));
        CHECK(!decodeAny(noise, 0, c3));
        Clip c4;
        CHECK(!decodeMp3(kMp3, 3, c4));
    }
    // ---- fallbacks
    {
        const Clip r = synthRingtone(), n = synthNotification();
        CHECK(r.ok() && n.ok());
        CHECK(r.frames() > 2 * 48000 && r.frames() < 5 * 48000);   // a loop of a few seconds
        CHECK(n.frames() > 48000 / 4 && n.frames() < 2 * 48000);
        int pr = 0, pn = 0;
        for (int16_t s : r.pcm) pr = std::max(pr, std::abs((int)s));
        for (int16_t s : n.pcm) pn = std::max(pn, std::abs((int)s));
        CHECK(pr > 2000 && pr < 32767);                            // audible but not clipping
        CHECK(pn > 2000 && pn < 32767);
    }
    // ---- mixer
    {
        Mixer m;
        Clip a;
        a.pcm.assign(200, 1000);                                   // 100 frames of 1000
        m.setClip(Mixer::Notification, std::move(a));
        m.setVolume(100);
        std::vector<int16_t> buf(400, 0);
        m.mix(buf.data(), 200);
        CHECK_EQ(buf[0], 0);                                       // not playing: adds nothing
        m.play(Mixer::Notification, false);
        CHECK(m.anyPlaying());
        m.mix(buf.data(), 200);
        CHECK_NEAR(buf[0], 1000, 4);
        CHECK_NEAR(buf[199], 1000, 4);
        CHECK_EQ(buf[200], 0);                                     // the clip ended after 100 frames
        CHECK(!m.playing(Mixer::Notification));                    // and it stops by itself

        // adds to what is there (the call's voices), clipping at the ends
        std::vector<int16_t> loud(200, 32000);
        m.play(Mixer::Notification, false);
        m.mix(loud.data(), 100);
        CHECK_EQ(loud[0], 32767);

        // volume: a squared curve, so 50% is a quarter
        m.setVolume(50);
        std::vector<int16_t> half(200, 0);
        m.play(Mixer::Notification, false);
        m.mix(half.data(), 100);
        CHECK_NEAR(half[0], 250, 6);
        m.setVolume(0);
        std::vector<int16_t> none(200, 0);
        m.play(Mixer::Notification, false);
        m.mix(none.data(), 100);
        CHECK_EQ(none[0], 0);
        m.setVolume(250);                                          // out of range: clamped
        std::vector<int16_t> clamped(200, 0);
        m.play(Mixer::Notification, false);
        m.mix(clamped.data(), 100);
        CHECK_NEAR(clamped[0], 1000, 4);

        // a looping ringtone keeps going until stopped
        Clip r;
        r.pcm.assign(100, 500);                                    // 50 frames
        m.setClip(Mixer::Ringtone, std::move(r));
        m.setVolume(100);
        m.play(Mixer::Ringtone, true);
        std::vector<int16_t> lp(2000, 0);
        m.mix(lp.data(), 1000);                                    // 20 loops
        CHECK_NEAR(lp[1998], 500, 4);
        CHECK(m.playing(Mixer::Ringtone));
        m.stop(Mixer::Ringtone);
        CHECK(!m.anyPlaying());
        m.play(Mixer::Notification, false);
        m.play(Mixer::Ringtone, true);
        m.stopAll();
        CHECK(!m.anyPlaying());
        Mixer empty;
        empty.play(Mixer::Ringtone, true);                         // no clip: nothing to play
        CHECK(!empty.anyPlaying());
    }
    // ---- player: start() takes the speakers at boot and keeps them; a call gets them and they come back afterwards
    {
        struct FakeDev : sfx::Device {
            bool op = false; int opens = 0, closes = 0;
            bool open(Mixer&) override { op = true; opens++; return true; }
            void close() override { if (op) closes++; op = false; }
            bool isOpen() const override { return op; }
        };
        FakeDev* fd = new FakeDev();
        std::unique_ptr<sfx::Device> dev(fd);
        Player p(std::move(dev));
        CHECK(!fd->op);
        p.start();
        CHECK(fd->op && fd->opens == 1);
        for (int i = 0; i < 400; i++) p.tick();                    // quiet for a long time: still held (the menu music stays off)
        CHECK(fd->op && fd->closes == 0);
        p.releaseDevice();                                         // a call is about to start
        CHECK(!fd->op);
        for (int i = 0; i < 300; i++) p.tick();                    // not taken back during the hold
        CHECK(!fd->op);
        for (int i = 0; i < 400; i++) p.tick();                    // the call never came: back after the hold
        CHECK(fd->op);
    }
    // ---- player: files from a folder, the fallback when they are missing or broken
    {
        Player p(nullptr);
        CHECK(p.load("/definitely/not/a/folder") == "ringtone: built-in, notification: built-in");
        CHECK(p.mixer().hasClip(Mixer::Ringtone) && p.mixer().hasClip(Mixer::Notification));
        p.startRingtone();
        CHECK(p.ringing());
        p.stopRingtone();
        CHECK(!p.ringing());
        p.playNotification();
        CHECK(p.mixer().playing(Mixer::Notification));
        p.releaseDevice();
        CHECK(!p.mixer().anyPlaying());

        char tmpl[] = "/tmp/dcu_sfx_XXXXXX";
        const char* dir = mkdtemp(tmpl);
        CHECK(dir != nullptr);
        if (dir) {
            const std::string d = dir;
            auto w = makeWav(1, 2, 48000, 16, 4800, 0.3);
            FILE* f = fopen((d + "/ringtone.wav").c_str(), "wb");
            fwrite(w.data(), 1, w.size(), f);
            fclose(f);
            f = fopen((d + "/notification.mp3").c_str(), "wb");
            fwrite(kMp3, 1, sizeof(kMp3), f);
            fclose(f);
            Player q(nullptr);
            CHECK(q.load(d) == "ringtone: file, notification: file");
            f = fopen((d + "/notification.mp3").c_str(), "wb");    // now a broken file: fall back to the built-in sound
            fputs("this is not an mp3 at all, just text, long enough to be looked at", f);
            fclose(f);
            Player q2(nullptr);
            CHECK(q2.load(d) == "ringtone: file, notification: built-in");
            unlink((d + "/ringtone.wav").c_str());
            unlink((d + "/notification.mp3").c_str());
            rmdir(d.c_str());
        }
    }
    // ---- settings: the new fields survive a save / load
    {
        app::Settings s;
        CHECK(s.notifyMessages && s.soundNotification && s.soundRingtone && s.echoCancel);
        CHECK_EQ(s.soundVolume, 80);
        CHECK_EQ(s.volumeOf("123"), 100);
        s.notifyMessages = false;
        s.soundVolume = 35;
        s.micVolume = 150;
        s.outputVolume = 120;
        s.echoCancel = false;
        s.setVolumeOf("123", 140);
        s.setVolumeOf("456", 60);
        s.setMutedFor("789", true);
        const std::string path = "/tmp/dcu_settings_test.json";
        CHECK(app::saveSettings(path, s));
        app::Settings t;
        CHECK(app::loadSettings(path, t));
        CHECK(!t.notifyMessages);
        CHECK_EQ(t.soundVolume, 35);
        CHECK_EQ(t.micVolume, 150);
        CHECK_EQ(t.outputVolume, 120);
        CHECK(!t.echoCancel);
        CHECK_EQ(t.volumeOf("123"), 140);
        CHECK_EQ(t.volumeOf("456"), 60);
        CHECK(t.mutedFor("789") && !t.mutedFor("123"));
        t.setVolumeOf("123", 100);                                 // back to normal forgets the entry
        CHECK(t.userVolume.count("123") == 0);
        t.setVolumeOf("456", 9999);                                // clamped to 200
        CHECK_EQ(t.volumeOf("456"), 200);
        t.setMutedFor("789", false);
        CHECK(!t.mutedFor("789"));
        unlink(path.c_str());
    }
    return check::finish("test_sfx");
}
