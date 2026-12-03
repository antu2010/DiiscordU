// H.264 in software with x264, built for the console (Maschell's wiiu.sh port: https://github.com/Maschell/x264, installed under
// $DEVKITPRO/portlibs/ppc). The console's hardware only DEcodes. A small low-delay picture is within what the three Espresso cores can do
// in C (they have no AltiVec/NEON for x264 to use): the defaults below are the cheapest x264 has (ultrafast, no B-frames, CAVLC,
// Constrained Baseline) at 320x240, 24 fps.
//
// Only compiled in when CMake found libx264 (DCU_HAVE_X264); without it makePlatformEncoder() is nullptr and the camera button stays hidden.
//
// NOTE ON THE LICENCE: x264 is GPL-2.0-or-later. DiiscordU already carries GPL-3.0 code (dave_session, see docs/THIRD_PARTY.md), so a binary
// with x264 in it is distributable under the same GPL-3.0 terms, but it does mean the whole app has to be.
#include "../voice/video_send.h"

#if defined(DCU_HAVE_X264)

extern "C" {
#include <x264.h>
}

#include <string.h>

namespace video {
namespace {

class X264Encoder : public IEncoder {
public:
    ~X264Encoder() override { if (h_) x264_encoder_close(h_); }

    bool open(int width, int height, int fps, int bitrateKbps, std::string* error) override {
        x264_param_t p;
        if (x264_param_default_preset(&p, "ultrafast", "zerolatency") != 0) { if (error) *error = "x264 has no ultrafast/zerolatency preset"; return false; }
        p.i_width = width;
        p.i_height = height;
        p.i_csp = X264_CSP_NV12;
        p.i_fps_num = (uint32_t)fps;
        p.i_fps_den = 1;
        p.i_timebase_num = 1;
        p.i_timebase_den = (uint32_t)fps;
        p.i_threads = 2;                      // the other core is the app's (UI, TLS, audio, the video decoder)
        p.b_sliced_threads = 0;
        p.i_bframe = 0;
        p.b_cabac = 0;
        p.i_keyint_max = fps * 10;            // keyframes come from VideoSender (on request, and every few seconds)
        p.i_scenecut_threshold = 0;
        p.b_repeat_headers = 1;               // SPS + PPS in front of every keyframe
        p.b_annexb = 1;
        p.b_aud = 0;
        p.i_level_idc = 31;
        p.rc.i_rc_method = X264_RC_ABR;
        p.rc.i_bitrate = bitrateKbps;
        p.rc.i_vbv_max_bitrate = bitrateKbps * 3 / 2;
        p.rc.i_vbv_buffer_size = bitrateKbps * 3 / 2 / 2;   // about half a second of the peak rate: bounds a keyframe's burst
        p.i_log_level = X264_LOG_NONE;
        if (x264_param_apply_profile(&p, "baseline") != 0) { if (error) *error = "x264 would not apply the baseline profile"; return false; }
        h_ = x264_encoder_open(&p);
        if (!h_) { if (error) *error = "x264_encoder_open failed"; return false; }
        pts_ = 0;
        return true;
    }

    bool encode(const Nv12& in, bool forceKey, std::vector<uint8_t>& out, bool& isKey) override {
        out.clear();
        isKey = false;
        if (!h_) return false;
        x264_picture_t pic, outPic;
        x264_picture_init(&pic);
        pic.img.i_csp = X264_CSP_NV12;
        pic.img.i_plane = 2;
        pic.img.plane[0] = const_cast<uint8_t*>(in.y);
        pic.img.i_stride[0] = in.yPitch;
        pic.img.plane[1] = const_cast<uint8_t*>(in.uv);
        pic.img.i_stride[1] = in.uvPitch;
        pic.i_pts = pts_++;
        pic.i_type = forceKey ? X264_TYPE_IDR : X264_TYPE_AUTO;
        x264_nal_t* nals = nullptr;
        int n = 0;
        const int size = x264_encoder_encode(h_, &nals, &n, &pic, &outPic);
        if (size < 0) return false;
        if (size == 0) return true;           // nothing out yet
        out.assign(nals[0].p_payload, nals[0].p_payload + size);   // the NALs of one frame are contiguous
        isKey = outPic.b_keyframe != 0;
        return true;
    }

    void setBitrate(int kbps) override {
        if (!h_) return;
        x264_param_t p;
        x264_encoder_parameters(h_, &p);
        p.rc.i_bitrate = kbps;
        p.rc.i_vbv_max_bitrate = kbps * 3 / 2;
        p.rc.i_vbv_buffer_size = kbps * 3 / 2 / 2;
        x264_encoder_reconfig(h_, &p);
    }

private:
    x264_t* h_ = nullptr;
    int64_t pts_ = 0;
};

} // namespace

std::unique_ptr<IEncoder> makePlatformEncoder() { return std::unique_ptr<IEncoder>(new X264Encoder()); }

} // namespace video

#else

namespace video {
std::unique_ptr<IEncoder> makePlatformEncoder() { return nullptr; }
}

#endif
