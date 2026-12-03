// The Wii U's hardware H.264 decoder (h264.rpl through wut's <h264/decode.h>), driven the way Ufin's patched FFmpeg-wiiu
// `h264_wiiu` driver does it (see its docs/h264_wiiu(patched).c), which is known to work on a console:
//
//   * one malloc'd decoder context of 0x2200000 + 0x3ff + 0x480000 bytes, initialised with H264DECInitParam,
//     the output callback set (it does nothing: the picture lands in the buffer given to Execute), OUTPUT_PER_FRAME on,
//     then H264DECOpen + H264DECBegin;
//   * a picture buffer from memalign(1024): rows at a 256-byte pitch, a 16-row aligned height, NV12, plus 64 KiB of slack
//     (sizing it from the raw width * height overflows the heap for sizes other than 1280x720);
//   * per access unit (Annex B, SPS + PPS in front of a keyframe): H264DECSetBitstream, H264DECExecute, 0xE4 = a picture;
//   * the hardware writes the picture straight to memory, so the CPU cache over it is dropped before it is read.
//
// Baseline streams (no B-frames) come out one picture per Execute in display order, which is what the video call senders use
// (low latency); a stream with reordering would need Ufin's frame_reorder.
//
// NOT VERIFIED ON HARDWARE by me: this file is Ufin's working sequence moved here, but I could not run it on a console.
#include "../voice/video.h"

#ifdef __WIIU__

#include <coreinit/cache.h>
#include <string.h>
#include <h264/decode.h>
#include <malloc.h>
#include <stdlib.h>

#include "../util/log.h"

namespace video {
namespace {

void frameCallback(H264DecodeOutput*) {}   // the picture is read from the buffer given to H264DECExecute

constexpr uint32_t kDecoderMemory = 0x2200000 + 0x3ff + 0x480000;
constexpr int kPitchAlign = 256, kHeightAlign = 16;
constexpr size_t kSlack = 0x10000;
constexpr int kPictureDecoded = 0xE4;

class WiiUDecoder : public IDecoder {
public:
    ~WiiUDecoder() override { close(); }

    bool open(int width, int height, std::string* error) override {
        close();
        if (width < 16 || height < 16 || width > 1920 || height > 1088) {
            if (error) *error = "video size " + std::to_string(width) + "x" + std::to_string(height) + " is outside what the decoder takes";
            return false;
        }
        decoder_ = malloc(kDecoderMemory);
        if (!decoder_) { if (error) *error = "not enough memory for a video decoder"; return false; }
        int res = H264DECInitParam(kDecoderMemory, decoder_);
        if (res != 0) return fail(error, "H264DECInitParam", res);
        res = H264DECSetParam_FPTR_OUTPUT(decoder_, frameCallback);
        if (res != 0) return fail(error, "H264DECSetParam_FPTR_OUTPUT", res);
        res = H264DECSetParam_OUTPUT_PER_FRAME(decoder_, 1);
        if (res != 0) return fail(error, "H264DECSetParam_OUTPUT_PER_FRAME", res);
        res = H264DECOpen(decoder_);
        if (res != 0) return fail(error, "H264DECOpen", res);
        opened_ = true;
        res = H264DECBegin(decoder_);
        if (res != 0) return fail(error, "H264DECBegin", res);
        begun_ = true;

        width_ = width;
        height_ = height;
        pitch_ = (width + kPitchAlign - 1) & ~(kPitchAlign - 1);
        alignedHeight_ = (height + kHeightAlign - 1) & ~(kHeightAlign - 1);
        fbSize_ = (size_t)pitch_ * (size_t)alignedHeight_ * 3 / 2 + kSlack;
        fb_ = static_cast<uint8_t*>(memalign(1024, fbSize_));
        if (!fb_) { if (error) *error = "not enough memory for the video picture"; close(); return false; }
        dcu::logf("[Video] decoder open: %dx%d, pitch %d, %u + %u bytes", width, height, pitch_, (unsigned)kDecoderMemory, (unsigned)fbSize_);
        return true;
    }

    bool decode(const uint8_t* annexb, size_t n, Nv12& out) override {
        if (!decoder_ || !fb_ || n == 0) return false;
        // Where the first slice starts: what comes before it is the parameter sets (and SEI).
        size_t sliceAt = 0;
        bool found = false;
        forEachNal(annexb, n, [&](const uint8_t* nal, size_t) {
            const int t = nal[0] & 0x1F;
            if (!found && (t == kNalSlice || t == kNalIdr)) {
                size_t off = (size_t)(nal - annexb);
                off -= (off >= 4 && annexb[off - 4] == 0 && annexb[off - 3] == 0 && annexb[off - 2] == 0 && annexb[off - 1] == 1) ? 4 : 3;
                sliceAt = off;
                found = true;
            }
        });
        const bool hasParams = found && sliceAt > 0;

        if (!hasParams) return execute(annexb, n, out);           // a delta frame: nothing to separate
        if (!splitParams_ && execute(annexb, n, out)) return true;
        // A way some decoders insist on: the parameter sets in a call of their own, then the slices. Once that works it is kept.
        execute(annexb, sliceAt, out);                            // no picture comes of the parameter sets alone
        if (execute(annexb + sliceAt, n - sliceAt, out)) {
            if (!splitParams_) dcu::logf("[Video] the decoder takes the parameter sets only as a call of their own: doing that from now on");
            splitParams_ = true;
            return true;
        }
        return false;
    }

private:
    // One H264DECSetBitstream + H264DECExecute with the bytes copied into the aligned, padded, flushed buffer.
    bool execute(const uint8_t* data, size_t n, Nv12& out) {
        if (n == 0) return false;
        calls_++;
        // The hardware reads the bitstream by DMA, so it is given what an FFmpeg packet is: an aligned buffer with 64 zero bytes of
        // padding after the data, written back from the CPU cache (Ufin's decoder always got its packets that way; ours come out of a
        // std::vector, which is none of those).
        const size_t padded = (n + 64 + 63) & ~(size_t)63;
        if (padded > inCap_) {
            free(in_);
            in_ = static_cast<uint8_t*>(memalign(64, padded + 4096));
            inCap_ = in_ ? padded + 4096 : 0;
            if (!in_) return false;
        }
        memcpy(in_, data, n);
        memset(in_ + n, 0, padded - n);
        DCFlushRange(in_, padded);
        int res = H264DECSetBitstream(decoder_, in_, (uint32_t)n, 0);
        if (res != 0) { logOnce("H264DECSetBitstream", res); return false; }
        res = H264DECExecute(decoder_, fb_);
        if (res != kPictureDecoded) { if (res != 0) logOnce("H264DECExecute", res); return false; }
        DCInvalidateRange(fb_, fbSize_);   // the hardware wrote it behind the CPU's back
        out.y = fb_;
        out.uv = fb_ + (size_t)alignedHeight_ * (size_t)pitch_;
        out.yPitch = out.uvPitch = pitch_;
        out.width = width_;
        out.height = height_;
        return true;
    }
    bool fail(std::string* error, const char* what, int res) {
        if (error) *error = std::string("the video decoder failed at ") + what + " (" + std::to_string(res) + ")";
        close();
        return false;
    }
    // Every distinct return code is logged the first time it is seen (a plain "first five" log showed only 0x1020000 / 0x1100000 and
    // hid whatever came after them), with the frame it came on.
    void logOnce(const char* what, int res) {
        for (int i = 0; i < nSeen_; i++) if (seen_[i] == res && strcmp(seenWhat_[i], what) == 0) return;
        if (nSeen_ < 16) { seen_[nSeen_] = res; seenWhat_[nSeen_] = what; nSeen_++; }
        dcu::logf("[Video] %s returned %d (0x%X) on call %u", what, res, (unsigned)res, (unsigned)calls_);
    }
    void close() {
        if (decoder_) {
            if (begun_) { H264DECFlush(decoder_); H264DECEnd(decoder_); }
            if (opened_) H264DECClose(decoder_);
            free(decoder_);
        }
        if (fb_) free(fb_);
        if (in_) free(in_);
        in_ = nullptr;
        inCap_ = 0;
        decoder_ = nullptr;
        fb_ = nullptr;
        opened_ = begun_ = false;
    }

    void* decoder_ = nullptr;
    uint8_t* fb_ = nullptr;
    uint8_t* in_ = nullptr;      // the bitstream, aligned and padded
    size_t inCap_ = 0;
    bool opened_ = false, begun_ = false;
    int width_ = 0, height_ = 0, pitch_ = 0, alignedHeight_ = 0;
    size_t fbSize_ = 0;
    int nSeen_ = 0, seen_[16] = {};
    const char* seenWhat_[16] = {};
    unsigned calls_ = 0;
    bool splitParams_ = false;   // parameter sets and slices go in separate calls
};

} // namespace

std::unique_ptr<IDecoder> makePlatformDecoder() { return std::unique_ptr<IDecoder>(new WiiUDecoder()); }

} // namespace video

#else

namespace video {
std::unique_ptr<IDecoder> makePlatformDecoder() { return nullptr; }
}

#endif
