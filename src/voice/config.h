// Sizes and rates of the voice engine. EVERYTHING the audio path needs is sized here and allocated once (static storage inside
// the Engine object): no malloc/new/free on the audio path while a call runs, so a long call cannot fragment or leak memory.
// (The DAVE/MLS key exchange does allocate, but only on the control path when someone joins/leaves, and frees it again.)
#pragma once
#include <cstddef>
#include <cstdint>

namespace voice {

constexpr int kEncodeRate = 16000;                       // what the mic is brought to and what Opus encodes at (wideband voice)
constexpr int kFrameMs = 20;                             // Opus frame length; Discord's RTP clock runs at 48 kHz regardless
constexpr int kEncodeFrame = kEncodeRate * kFrameMs / 1000;   // 320 samples
constexpr int kPlayRate = 48000;                         // what the speakers get
constexpr int kPlayFrame = kPlayRate * kFrameMs / 1000;       // 960 samples per channel
constexpr uint32_t kRtpTicksPerFrame = 48000 * kFrameMs / 1000;   // 960: the RTP timestamp step

constexpr int kMaxSpeakers = 8;                          // people mixed at once (more talk -> the quietest are dropped)
constexpr int kJitterSlots = 16;                         // packets held per speaker, power of two
constexpr int kJitterPrefill = 2;                        // the shallowest a speaker's buffer gets (40 ms); it deepens by itself when frames arrive late
constexpr int kJitterAdaptMax = 6;                       // ... up to 120 ms on a normal connection (bad connection mode: see Engine::setBadNetwork)
constexpr int kJitterBadMin = 6, kJitterBadMax = 13;     // bad connection mode: 120 ms at least, up to 260 ms
constexpr size_t kSlotBytes = 512;                       // one received Opus frame (voice frames are 20-200 bytes)
constexpr size_t kPacketMax = 1500;                      // a UDP datagram
constexpr int kOpusPayloadType = 120;

constexpr size_t kMicRingSamples = 16384;                // at the mic's own rate (about half a second)
constexpr size_t kSpeakerRingFrames = 8192;              // stereo frames at 48 kHz (about 170 ms): what the speaker callback drains

} // namespace voice
