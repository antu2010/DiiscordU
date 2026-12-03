// The TV. Three modes, switched from the GamePad (the TV chip in the chat header, or the - button): the open channel's messages as a
// read-only wall of cards, the call (everybody in it as big cards, the speaker lit), and the stream stage. The call and the stream
// follow the call: when one runs the TV starts on the call, and it returns to the messages when the call ends.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app_ui.h"
#include "dsn.h"
#include "layout.h"
#include "../voice/call_info.h"

namespace ui {

using namespace layout;
namespace D = dsn;

namespace {

const ImU32 kLiveRed = IM_COL32(237, 66, 69, 255);   // the stream's red: stays strong whatever the palette's error tone is
const ImU32 kOnLive = IM_COL32(255, 255, 255, 255);

ImDrawList* dl() { return ImGui::GetBackgroundDrawList(); }

std::string clockText(uint32_t s) {
    char b[16];
    if (s >= 3600) snprintf(b, sizeof(b), "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
    else snprintf(b, sizeof(b), "%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
    return b;
}

float textTop(float size, float cy) { return cy - size * 0.5f - 1.0f; }

// A rounded chip with an optional leading dot / icon; returns its width. Drawn right-aligned when `rightAlign` (x is its right edge).
float chip(ImDrawList* d, float x, float cy, const std::string& label, ImU32 bg, ImU32 fg, bool rightAlign, ImU32 border = 0) {
    const float w = D::textSize(D::XS, label).x + 34.0f;
    const float x0 = rightAlign ? x - w : x;
    D::pill(d, x0, cy - 19.0f, x0 + w, cy + 19.0f, bg);
    if (border) D::roundRectOutline(d, x0, cy - 19.0f, x0 + w, cy + 19.0f, 19.0f, border, 1.5f);
    D::text(d, D::XS, x0 + 17.0f, textTop(D::XS, cy), fg, label);
    return w;
}

} // namespace

// ---- header shared by the call and the stream views --------------------------------------------------------------------------

namespace {
// The call's header: just where you are and for how long. (The encryption / codec chip and the console badge were dropped on purpose.)
void callHeader(ImDrawList* d, const voice::CallInfo& ci, const std::string& where) {
    const float cy = 44.0f;
    const bool active = ci.state == voice::CallState::Active;
    const std::string time = active ? clockText(ci.seconds) : "--:--";
    const float nameW = D::textSize(D::S, where).x, timeW = D::textSize(D::S, time).x;
    const float w = 22.0f + 28.0f + nameW + 40.0f + timeW + 24.0f;
    const float x1 = W - 36.0f, x0 = x1 - w;
    D::pill(d, x0, cy - 24.0f, x1, cy + 24.0f, D::c().surfaceLow);
    D::roundRectOutline(d, x0, cy - 24.0f, x1, cy + 24.0f, 24.0f, D::alpha(D::c().outline, 0.5f), 1.5f);
    float x = x0 + 24.0f;
    d->AddCircleFilled(ImVec2(x, cy), 7.0f, ci.state == voice::CallState::Failed ? D::c().error : active ? D::c().online : D::c().tertiary, 16);
    x += 20.0f;
    D::text(d, D::S, x, textTop(D::S, cy), D::c().onSurface, where, 0.0f, true);
    x += nameW + 16.0f;
    D::text(d, D::S, x, textTop(D::S, cy), D::c().outline, "\xE2\x80\xA2");
    x += 26.0f;
    D::text(d, D::S, x, textTop(D::S, cy), active ? D::c().online : D::c().onSurfaceVariant, time);
}
} // namespace

// ---- messages ------------------------------------------------------------------------------------------------------------------

void AppUi::drawTvMessages() {
    ImDrawList* d = dl();
    const voice::CallInfo ci = host_.callInfo();
    const bool inCall = ci.state != voice::CallState::Idle;
    std::string name, topic;
    bool dm = false;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        const discord::State& st = host_.state();
        if (const discord::Channel* ch = openChannelId_.empty() ? nullptr : st.channel(openChannelId_)) {
            dm = ch->isDm();
            name = dm ? ch->displayName() : ch->name;
            topic = dm ? "Direct message" : ch->topic;
            if (!dm) if (const discord::Guild* g = st.guild(ch->guildId)) if (topic.empty()) topic = g->name;
        }
    }
    // header bar
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, HEADER_H - 8.0f), D::panelFill(D::c().surfaceLow));
    D::gradBar(d, 0, HEADER_H - 9.0f, W, HEADER_H - 7.0f, true, 0.85f);
    const float cy = (HEADER_H - 8.0f) * 0.5f;
    float right = W - 40.0f;
    {
        const std::string label = inCall ? "In Voice Call" : "Not in Voice Call";
        const float w = D::textSize(D::S, label).x + 70.0f;
        D::pill(d, right - w, cy - 24.0f, right, cy + 24.0f, inCall ? D::alpha(D::c().online, 0.22f) : D::alpha(D::c().online, 0.12f));
        D::roundRectOutline(d, right - w, cy - 24.0f, right, cy + 24.0f, 24.0f, D::alpha(D::c().online, 0.6f), 1.5f);
        D::icon(d, D::Icon::Phone, right - w + 30.0f, cy + 1.0f, 24.0f, D::c().online);
        D::text(d, D::S, right - w + 50.0f, textTop(D::S, cy), D::c().online, label, 0.0f, true);
        right -= w + 20.0f;
    }
    if (openChannelId_.empty()) {
        D::text(d, D::L, 48.0f, textTop(D::L, cy), D::c().onSurface, "DiiscordU", 0.0f, true);
    } else {
        float x = 48.0f;
        if (dm) D::icon(d, D::Icon::Person, x + 14.0f, cy, 34.0f, D::c().primary);
        else D::text(d, D::XL, x, textTop(D::XL, cy), D::c().primary, "#", 0.0f, true);
        x += dm ? 44.0f : 38.0f;
        const std::string fitted = D::fit(D::L, name, std::max(200.0f, (right - x) * 0.6f));
        D::text(d, D::L, x, textTop(D::L, cy), D::c().onSurface, fitted, 0.0f, true);
        x += D::textSize(D::L, fitted).x + 18.0f;
        if (!topic.empty() && right - x > 160.0f)
            D::text(d, D::S, x, textTop(D::S, cy + 2.0f), D::c().onSurfaceVariant, D::fit(D::S, "\xE2\x80\x94 " + topic, right - x - 20.0f));
    }

    drawMessageList(false);

    // footer
    d->AddRectFilled(ImVec2(0, 664.0f), ImVec2(W, H), D::panelFill(D::c().surfaceLow));
    D::gradBar(d, 0, 663.0f, W, 665.0f, true, 0.5f);
    const float fy = 692.0f;
    float x = 48.0f;
    const std::string a = "Use the Wii U GamePad touchscreen below to switch channels, type via ", b = ", or join voice.";
    D::text(d, D::XS, x, textTop(D::XS, fy), D::c().onSurfaceVariant, a);
    x += D::textSize(D::XS, a).x;
    const float cw = D::textSize(D::XS, "nn::swkbd").x + 20.0f;
    D::roundRect(d, x, fy - 15.0f, x + cw, fy + 15.0f, 8.0f, D::c().surfaceHighest);
    D::textCentered(d, D::XS, x + cw * 0.5f, textTop(D::XS, fy), D::c().primary, "nn::swkbd");
    x += cw;
    D::text(d, D::XS, x, textTop(D::XS, fy), D::c().onSurfaceVariant, b);
    D::textRight(d, D::XS, W - 48.0f, textTop(D::XS, fy), D::c().outline, "TV Couch View");
}

// ---- the call ------------------------------------------------------------------------------------------------------------------

// One person: a card with their picture, name, volume for us, and a green frame while they speak.
void AppUi::drawParticipantCard(float x0, float y0, float x1, float y1, const voice::Participant& p, const voice::CallInfo& ci, bool live, bool compact) {
    ImDrawList* d = dl();
    discord::User u;
    bool remoteMuted = false;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        const discord::State& st = host_.state();
        u = st.userById(p.userId);
        if (u.username.empty() && u.globalName.empty()) u.username = "User";
        for (const discord::VoiceMember& m : st.voiceMembers(ci.channelId)) if (m.user.id == p.userId) remoteMuted = m.muted();
    }
    const bool selfMuted = p.self && (ci.muted || ci.deafened);
    const bool muted = p.self ? selfMuted : remoteMuted;
    const bool silenced = !p.self && host_.userMuted(p.userId);
    const bool talking = p.speaking && !muted && !silenced;
    const float cw = x1 - x0, ch = y1 - y0, cx = (x0 + x1) * 0.5f;
    const float rad = compact ? 26.0f : std::max(32.0f, std::min(72.0f, std::min(cw, ch) * 0.27f));
    const float pulse = 0.5f + 0.5f * std::sin(runTime_ * 8.0f);

    if (talking) {
        D::roundRect(d, x0 - 5.0f - pulse * 2.0f, y0 - 5.0f - pulse * 2.0f, x1 + 5.0f + pulse * 2.0f, y1 + 5.0f + pulse * 2.0f, 34.0f, D::alpha(D::c().online, 0.18f));
    }
    D::roundRect(d, x0, y0, x1, y1, compact ? 22.0f : 30.0f, D::c().surfaceContainer);
    // their camera, when we are watching it and pictures are arriving
    const CameraInfo* cam = cameraOf(p.userId);
    VideoView vv;
    const bool showVideo = p.self ? (host_.cameraOn() && host_.selfCameraView(vv) && vv.ageMs < 5000)   // our own camera: no need to "watch" it
                                  : (cam && cam->watching && host_.cameraView(p.userId, vv) && vv.ageMs < 5000);
    if (showVideo) drawVideoFit(d, vv, x0 + 3.0f, y0 + 3.0f, x1 - 3.0f, y1 - 3.0f, (compact ? 22.0f : 30.0f) - 3.0f);
    if (talking) D::roundRectOutline(d, x0, y0, x1, y1, compact ? 22.0f : 30.0f, D::c().online, 4.0f);
    else D::roundRectOutline(d, x0, y0, x1, y1, compact ? 22.0f : 30.0f, D::alpha(D::c().outline, 0.55f), 2.0f);

    // volume for us (self: the microphone level setting)
    {
        const int pct = p.self ? host_.prefs().micVolume : host_.userVolume(p.userId);
        const std::string t = silenced ? "Muted" : std::to_string(pct) + "%";
        const float w = D::textSize(16.0f, t).x + 22.0f;
        D::roundRect(d, x1 - 12.0f - w, y0 + 12.0f, x1 - 12.0f, y0 + 40.0f, 10.0f, D::alpha(D::c().surface, 0.8f));
        D::textCentered(d, 16.0f, x1 - 12.0f - w * 0.5f, y0 + 14.0f, silenced ? D::c().error : D::c().onSurfaceVariant, t);
    }
    if (live) {   // the one who is sharing
        D::roundRect(d, x0 + 12.0f, y0 + 12.0f, x0 + 70.0f, y0 + 40.0f, 10.0f, kLiveRed);
        D::textCentered(d, 16.0f, x0 + 41.0f, y0 + 14.0f, kOnLive, "LIVE");
    }

    const float acy = compact ? y0 + ch * 0.40f : y0 + ch * 0.42f;
    if (!showVideo) drawUserAvatar(d, cx, acy, rad, u);
    if (cam && !showVideo) {
        if (cam->watching) {   // the camera is being fetched
            D::loader(d, x0 + 30.0f, y0 + 30.0f, 14.0f, D::c().primary);
            if (!cam->status.empty()) D::textCentered(d, D::XS, cx, acy + rad + 10.0f, D::c().error, D::fit(D::XS, cam->status, cw - 24.0f));
        } else {               // a camera that could be watched
            const float bx = x0 + 12.0f;
            D::roundRect(d, bx, y0 + 12.0f, bx + (compact ? 34.0f : 128.0f), y0 + 40.0f, 10.0f, D::alpha(D::c().surface, 0.8f));
            D::icon(d, D::Icon::Video, bx + 17.0f, y0 + 26.0f, 18.0f, D::c().primary);
            if (!compact) D::text(d, 16.0f, bx + 36.0f, y0 + 15.0f, D::c().onSurfaceVariant, "Camera on");
        }
    }
    if (p.self && host_.presenceEnabled()) {   // the console badge on the picture
        const float bx = cx + rad * 0.72f, by = acy + rad * 0.72f, br = compact ? 11.0f : 15.0f;
        d->AddCircleFilled(ImVec2(bx, by), br + 3.0f, D::c().surfaceContainer, 20);
        d->AddCircleFilled(ImVec2(bx, by), br, D::c().surfaceHighest, 20);
        D::icon(d, D::Icon::Gamepad, bx, by, br * 1.25f, D::c().online);
    }
    // the name tag
    const float tagY = y1 - (compact ? 38.0f : 52.0f), tagH = compact ? 28.0f : 36.0f;
    const float nsz = compact ? (float)D::XS : (float)D::S;
    const std::string name = D::fit(nsz, u.display() + (p.self && !compact ? " (you)" : ""), cw - 40.0f - (muted ? 110.0f : 0.0f));
    const float nw = D::textSize(nsz, name).x;
    const float tagW = nw + 28.0f + (muted ? 96.0f : 0.0f);
    const float tx0 = cx - tagW * 0.5f;
    D::pill(d, tx0, tagY, tx0 + tagW, tagY + tagH, D::alpha(D::c().surface, 0.85f));
    D::text(d, nsz, tx0 + 14.0f, textTop(nsz, tagY + tagH * 0.5f), D::c().onSurface, name, 0.0f, true);
    if (muted) {
        const float mx = tx0 + 14.0f + nw + 10.0f;
        D::roundRect(d, mx, tagY + 5.0f, mx + 78.0f, tagY + tagH - 5.0f, 8.0f, D::c().errorContainer);
        D::textCentered(d, 14.0f, mx + 39.0f, tagY + tagH * 0.5f - 8.0f, D::c().onErrorContainer, "MUTED");
    }
}

void AppUi::drawTvCall() {
    ImDrawList* d = dl();
    const voice::CallInfo ci = host_.callInfo();
    std::string where = "Voice call";
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        if (const discord::Channel* c = host_.state().channel(ci.channelId)) where = c->isDm() ? c->displayName() : c->name;
    }
    callHeader(d, ci, where);
    if (ci.state == voice::CallState::Failed) D::textCentered(d, D::M, W * 0.5f, 360.0f, D::c().error, D::fit(D::M, ci.error, 1100.0f));

    const int n = (int)ci.participants.size();
    if (n > 0 && ci.state != voice::CallState::Failed) {
        const int cols = n <= 1 ? 1 : n <= 4 ? 2 : n <= 6 ? 3 : 4;
        const int rows = (n + cols - 1) / cols;
        const float gx0 = 36.0f, gx1 = W - 36.0f, gy0 = 100.0f, gy1 = H - 44.0f, gap = 18.0f;
        const float cw = (gx1 - gx0 - gap * (float)(cols - 1)) / (float)cols;
        const float chh = std::min(300.0f, (gy1 - gy0 - gap * (float)(rows - 1)) / (float)rows);
        const float totalH = chh * (float)rows + gap * (float)(rows - 1);
        const float top = gy0 + (gy1 - gy0 - totalH) * 0.5f;
        for (int i = 0; i < n; i++) {
            const int r = i / cols, c = i % cols;
            const int inRow = std::min(cols, n - r * cols);
            const float rowW = cw * (float)inRow + gap * (float)(inRow - 1);
            const float x0 = gx0 + (gx1 - gx0 - rowW) * 0.5f + (float)c * (cw + gap), y0 = top + (float)r * (chh + gap);
            drawParticipantCard(x0, y0, x0 + cw, y0 + chh, ci.participants[(size_t)i], ci, isStreamer(ci.participants[(size_t)i].userId), false);
        }
    }
    // the microphone level and a hint, at the bottom
    const float by = H - 30.0f;
    D::textCentered(d, D::XS, W * 0.5f, by - 12.0f, D::c().outline,
                    !ci.micWorking ? "No microphone: you can listen but not talk" : !ci.speakerWorking ? "The speakers could not be opened" : "Use the GamePad to mute, deafen, adjust volumes or leave");
}

// ---- the stream stage ----------------------------------------------------------------------------------------------------------

void AppUi::drawTvStream() {
    ImDrawList* d = dl();
    const voice::CallInfo ci = host_.callInfo();
    std::string where = "Voice call";
    discord::User streamer;
    const std::string watchedId = streamNow_.streamerId;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        if (const discord::Channel* c = host_.state().channel(ci.channelId)) where = c->isDm() ? c->displayName() : c->name;
        if (!watchedId.empty()) streamer = host_.state().userById(watchedId);
        else if (!streamers_.empty()) streamer = host_.state().userById(streamers_[0]);
    }
    const std::string streamerName = streamer.display().empty() ? std::string("Someone") : streamer.display();
    callHeader(d, ci, where);

    const bool watching = streamNow_.state == StreamInfo::Watching, starting = streamNow_.state == StreamInfo::Starting,
               failed = streamNow_.state == StreamInfo::Failed;
    const bool someoneLive = !streamers_.empty() || watching || starting;
    VideoView sv;
    const bool haveVideo = watching && host_.streamView(sv) && sv.ageMs < 8000;

    // the stage
    const float sx0 = 36.0f, sy0 = 96.0f, sx1 = W - 36.0f, sy1 = (haveVideo || watching) ? 574.0f : 484.0f;   // a picture gets all the room it can
    D::roundRect(d, sx0, sy0, sx1, sy1, 30.0f, D::c().surfaceLow);
    if (haveVideo) drawVideoFit(d, sv, sx0 + 3.0f, sy0 + 3.0f, sx1 - 3.0f, sy1 - 3.0f, 27.0f);
    D::roundRectOutline(d, sx0, sy0, sx1, sy1, 30.0f, someoneLive ? kLiveRed : D::alpha(D::c().outline, 0.5f), 3.0f);
    const float chipY = sy0 + 38.0f;
    if (someoneLive) {
        D::roundRect(d, sx0 + 20.0f, chipY - 19.0f, sx0 + 118.0f, chipY + 19.0f, 12.0f, kLiveRed);
        d->AddCircleFilled(ImVec2(sx0 + 44.0f, chipY), 7.0f, kOnLive, 14);
        D::text(d, D::XS, sx0 + 60.0f, textTop(D::XS, chipY), kOnLive, "LIVE", 0.0f, true);
        if (haveVideo) chip(d, sx0 + 132.0f, chipY, std::to_string(sv.w) + " x " + std::to_string(sv.h), D::alpha(D::c().surface, 0.8f), D::c().onSurface, false);
        chip(d, sx1 - 20.0f, chipY, streamerName, D::alpha(D::c().surface, 0.8f), D::c().primary, true);
    }
    const float mx = (sx0 + sx1) * 0.5f, my = (sy0 + sy1) * 0.5f;
    if (!haveVideo) {
        D::cookie(d, mx, my - 30.0f, 62.0f, 9, 0.06f, 0.0f, D::c().secondaryContainer);
        D::icon(d, D::Icon::Monitor, mx, my - 30.0f, 56.0f, D::c().onSecondaryContainer);
        std::string line1, line2;
        if (starting) { line1 = "Connecting to " + streamerName + "'s stream..."; line2 = "This can take a few seconds"; }
        else if (watching) { line1 = "Waiting for " + streamerName + "'s picture..."; line2 = streamNow_.error.empty() ? "The first picture arrives with the next keyframe" : streamNow_.error; }
        else if (failed) { line1 = streamNow_.error.empty() ? "The stream could not be watched" : streamNow_.error; line2 = "Choose a stream on the GamePad to try again"; }
        else if (!streamers_.empty()) { line1 = streamerName + " is sharing their screen"; line2 = "Open Watch on the GamePad and choose the stream"; }
        else { line1 = "Nobody is sharing their screen"; line2 = "Streams show up here when somebody goes live"; }
        D::textCentered(d, D::M, mx, my + 56.0f, failed ? D::c().error : D::c().onSurface, D::fit(D::M, line1, sx1 - sx0 - 120.0f));
        D::textCentered(d, D::XS, mx, my + 92.0f, D::c().onSurfaceVariant, D::fit(D::XS, line2, sx1 - sx0 - 120.0f));
        if (starting) D::loader(d, mx, my - 120.0f, 22.0f, D::c().primary);
    }
    if (watching) D::text(d, D::S, sx0 + 28.0f, sy1 - 46.0f, D::c().onSurface, "Watching " + streamerName + "'s screen", 0.0f, true);

    // the people, in a row under the stage
    const int n = (int)ci.participants.size();
    if (n > 0) {
        const float gap = 14.0f, y0 = sy1 + 16.0f, y1 = H - 24.0f;
        const float cw = std::min(380.0f, (W - 72.0f - gap * (float)(n - 1)) / (float)n);
        const float rowW = cw * (float)n + gap * (float)(n - 1);
        float x = (W - rowW) * 0.5f;
        for (int i = 0; i < n; i++) {
            drawParticipantCard(x, y0, x + cw, y1, ci.participants[(size_t)i], ci, isStreamer(ci.participants[(size_t)i].userId), true);
            x += cw + gap;
        }
    }
}

} // namespace ui
