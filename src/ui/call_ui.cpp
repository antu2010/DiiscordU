// The call on the GamePad: the same people-as-cards view the TV shows, full screen on the touch screen, with the controls under it.
// Tap a person (or a stream) to focus on them, like Discord's spotlight: they fill the screen, everybody else becomes a strip you can
// tap to switch. Tap the big tile (or press B) to go back to the grid. Focusing a camera starts watching it (up to the console's three),
// focusing a stream connects to it (one at a time); both stop again when you leave them, unless you had chosen them in Watch already.
//
// Opened with the expand button in the voice panel, or R in the channel lists during a call. B closes it; the call goes on.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app_ui.h"
#include "dsn.h"
#include "layout.h"
#include "../platform/input_map.h"
#include "../voice/call_info.h"

namespace ui {

using namespace layout;
namespace D = dsn;

namespace {
ImDrawList* dl() { return ImGui::GetBackgroundDrawList(); }
float textTop(float size, float cy) { return cy - size * 0.5f - 1.0f; }
const ImU32 kLiveRed = IM_COL32(237, 66, 69, 255);

std::string clockText(uint32_t s) {
    char b[16];
    if (s >= 3600) snprintf(b, sizeof(b), "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
    else snprintf(b, sizeof(b), "%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
    return b;
}

const float kTopH = 68.0f, kBarY0 = H - 92.0f, kAreaY0 = 76.0f, kAreaY1 = H - 100.0f, kSideW = 268.0f;
} // namespace

// Streams first (they are what people usually want to look at), then everybody in the call.
std::vector<AppUi::CallTile> AppUi::callTiles() const {
    std::vector<CallTile> out;
    const voice::CallInfo ci = host_.callInfo();
    for (const std::string& s : streamers_) out.push_back({"s:" + s, s, true});
    for (const voice::Participant& p : ci.participants) out.push_back({"u:" + p.userId, p.userId, false});
    return out;
}

void AppUi::openCallView() {
    if (host_.callInfo().state == voice::CallState::Idle) { toast_ = "Join a voice channel first"; toastLeft_ = 2.5f; return; }
    callViewOpen_ = true;
    callFocus_.clear();
    callSel_ = 0;
}

void AppUi::closeCallView() {
    focusTile("");
    callViewOpen_ = false;
}

void AppUi::focusTile(const std::string& key) {
    // let go of what the old focus started
    if (!callFocus_.empty() && autoCams_.count(callFocus_)) {
        autoCams_.erase(callFocus_);
        if (callFocus_[0] == 'u') {
            const std::string uid = callFocus_.substr(2);
            if (wantCams_.erase(uid)) host_.watchCameras(std::vector<std::string>(wantCams_.begin(), wantCams_.end()));
        } else {
            const StreamInfo si = host_.streamInfo();
            if (si.streamerId == callFocus_.substr(2)) host_.watchStream("");
        }
    }
    callFocus_ = key;
    if (key.size() < 3) return;
    const std::string id = key.substr(2);
    if (key[0] == 'u') {
        if (cameraOf(id) && !wantCams_.count(id)) {   // their camera is on and we are not watching it yet
            toggleCamera(id);                          // (says so itself when the console has no room for another)
            if (wantCams_.count(id)) autoCams_.insert(key);
        }
    } else {
        const StreamInfo si = host_.streamInfo();
        const bool on = (si.state == StreamInfo::Starting || si.state == StreamInfo::Watching) && si.streamerId == id;
        if (!on) { host_.watchStream(id); autoCams_.insert(key); }
    }
}

void AppUi::drawCallTile(float x0, float y0, float x1, float y1, const CallTile& t, bool big, bool selected) {
    ImDrawList* d = dl();
    const voice::CallInfo ci = host_.callInfo();
    if (!t.stream) {
        for (const voice::Participant& p : ci.participants)
            if (p.userId == t.userId) { drawParticipantCard(x0, y0, x1, y1, p, ci, isStreamer(p.userId), !big); break; }
    } else {
        discord::User u;
        {
            std::lock_guard<std::mutex> l(host_.state().mutex());
            u = host_.state().userById(t.userId);
        }
        const std::string name = u.display().empty() ? std::string("Someone") : u.display();
        const float r = big ? 30.0f : 22.0f;
        D::roundRect(d, x0, y0, x1, y1, r, D::c().surfaceLow);
        const StreamInfo si = streamNow_;
        const bool mine = si.streamerId == t.userId;
        VideoView sv;
        const bool haveVideo = mine && si.state == StreamInfo::Watching && host_.streamView(sv) && sv.ageMs < 8000;
        if (haveVideo) drawVideoFit(d, sv, x0 + 3.0f, y0 + 3.0f, x1 - 3.0f, y1 - 3.0f, r - 3.0f);
        D::roundRectOutline(d, x0, y0, x1, y1, r, kLiveRed, 3.0f);
        D::roundRect(d, x0 + 12.0f, y0 + 12.0f, x0 + 70.0f, y0 + 40.0f, 10.0f, kLiveRed);
        D::textCentered(d, 16.0f, x0 + 41.0f, y0 + 14.0f, IM_COL32(255, 255, 255, 255), "LIVE");
        const float mx = (x0 + x1) * 0.5f, my = (y0 + y1) * 0.5f;
        if (!haveVideo) {
            const float cr = big ? 54.0f : 28.0f;
            D::cookie(d, mx, my - (big ? 20.0f : 8.0f), cr, 9, 0.06f, 0.0f, D::c().secondaryContainer);
            D::icon(d, D::Icon::Monitor, mx, my - (big ? 20.0f : 8.0f), cr * 0.9f, D::c().onSecondaryContainer);
            std::string line = "Tap to watch";
            if (mine && si.state == StreamInfo::Starting) line = "Connecting...";
            else if (mine && si.state == StreamInfo::Watching) line = "Waiting for the picture...";
            else if (mine && si.state == StreamInfo::Failed) line = si.error.empty() ? "Could not watch the stream" : si.error;
            if (big) D::textCentered(d, D::XS, mx, my + 54.0f, mine && si.state == StreamInfo::Failed ? D::c().error : D::c().onSurfaceVariant, D::fit(D::XS, line, x1 - x0 - 40.0f));
            if (mine && si.state == StreamInfo::Starting) D::loader(d, x0 + 30.0f, y0 + 68.0f, 14.0f, D::c().primary);
        }
        const float nsz = big ? (float)D::S : (float)D::XS;
        const std::string label = D::fit(nsz, name + "'s screen", x1 - x0 - 36.0f);
        const float nw = D::textSize(nsz, label).x + 28.0f, tagH = big ? 36.0f : 28.0f, ty = y1 - tagH - 12.0f;
        D::pill(d, mx - nw * 0.5f, ty, mx + nw * 0.5f, ty + tagH, D::alpha(D::c().surface, 0.85f));
        D::text(d, nsz, mx - nw * 0.5f + 14.0f, textTop(nsz, ty + tagH * 0.5f), D::c().onSurface, label, 0.0f, true);
    }
    if (selected) D::roundRectOutline(d, x0 - 4.0f, y0 - 4.0f, x1 + 4.0f, y1 + 4.0f, big ? 32.0f : 26.0f, D::c().primary, 3.5f);
}

void AppUi::drawCallView() {
    ImDrawList* d = dl();
    const voice::CallInfo ci = host_.callInfo();
    const std::vector<CallTile> tiles = callTiles();
    if (!callFocus_.empty()) {   // the focused person left, or the stream ended
        bool there = false;
        for (const CallTile& t : tiles) there = there || t.key == callFocus_;
        if (!there) { autoCams_.erase(callFocus_); callFocus_.clear(); }
    }
    callSel_ = std::max(0, std::min(std::max(0, (int)tiles.size() - 1), callSel_));

    D::panel(d, 0, 0, W, H, D::c().surface, 0.0f);
    hit(0, 0, W, H, HitNone);   // nothing underneath is touchable

    // top bar: back, where, how long
    std::string where = "Voice call";
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        const discord::State& st = host_.state();
        if (const discord::Channel* c = st.channel(ci.channelId)) {
            where = c->isDm() ? c->displayName() : c->name;
            if (!c->isDm()) if (const discord::Guild* g = st.guild(c->guildId)) where += "  /  " + g->name;
        }
    }
    {
        const float bx = 40.0f, by = kTopH * 0.5f;
        D::roundRect(d, bx - 24.0f, by - 24.0f, bx + 24.0f, by + 24.0f, 20.0f, D::c().surfaceHigh);
        D::icon(d, callFocus_.empty() ? D::Icon::Close : D::Icon::Grid, bx, by, 22.0f, D::c().onSurface);
        hit(bx - 30.0f, by - 30.0f, bx + 30.0f, by + 30.0f, HitCallBack);
    }
    const bool active = ci.state == voice::CallState::Active;
    D::icon(d, D::Icon::Signal, 100.0f, kTopH * 0.5f, 22.0f, ci.state == voice::CallState::Failed ? D::c().error : active ? D::c().online : D::c().tertiary);
    D::text(d, D::M, 124.0f, textTop(D::M, kTopH * 0.5f), D::c().onSurface, D::fit(D::M, where, 640.0f), 0.0f, true);
    D::text(d, D::S, 124.0f + std::min(640.0f, D::textSize(D::M, where).x) + 20.0f, textTop(D::S, kTopH * 0.5f), active ? D::c().online : D::c().onSurfaceVariant, active ? clockText(ci.seconds) : "--:--");
    D::gradBar(d, 0, kTopH, W, kTopH + 2.0f, true, 0.85f);
    {   // the TV: what it shows now (tap: switch), and the Watch panel
        const TvMode mode = tvMode_;
        const char* label = mode == TvMode::Call ? "TV: Call" : mode == TvMode::Stream ? "TV: Stream" : "TV: Chat";
        const float w = D::textSize(D::XS, label).x + 62.0f, x1 = W - 24.0f - 64.0f, cy = kTopH * 0.5f;
        D::roundRect(d, x1 - w, cy - 19.0f, x1, cy + 19.0f, 19.0f, D::c().surfaceHigh);
        D::icon(d, D::Icon::Tv, x1 - w + 26.0f, cy, 22.0f, D::c().onSurfaceVariant);
        D::text(d, D::XS, x1 - w + 46.0f, textTop(D::XS, cy), D::c().onSurface, label);
        hit(x1 - w, cy - 24.0f, x1, cy + 24.0f, HitCallMode);
        const bool anyVideo = !cams_.empty() || !streamers_.empty();
        const float wx = W - 24.0f - 24.0f;
        D::roundRect(d, wx - 24.0f, cy - 24.0f, wx + 24.0f, cy + 24.0f, 20.0f, anyVideo ? D::c().primaryContainer : D::c().surfaceHigh);
        D::icon(d, D::Icon::Video, wx, cy, 22.0f, anyVideo ? D::c().onPrimaryContainer : D::c().onSurfaceVariant);   // "Watch": choose what the TV plays
        hit(wx - 30.0f, cy - 30.0f, wx + 30.0f, cy + 30.0f, HitWatch);
    }

    // the people
    const int n = (int)tiles.size();
    if (n == 0) {
        D::textCentered(d, D::M, W * 0.5f, 330.0f, D::c().onSurfaceVariant, ci.state == voice::CallState::Failed ? D::fit(D::M, ci.error, 1000.0f) : "Connecting to the call...");
    } else if (callFocus_.empty()) {
        const int cols = n <= 1 ? 1 : n <= 4 ? 2 : n <= 9 ? 3 : 4;
        const int rows = (n + cols - 1) / cols;
        const float gx0 = 28.0f, gx1 = W - 28.0f, gap = 16.0f;
        const float cw = (gx1 - gx0 - gap * (float)(cols - 1)) / (float)cols;
        const float chh = std::min(300.0f, (kAreaY1 - kAreaY0 - gap * (float)(rows - 1)) / (float)rows);
        const float top = kAreaY0 + (kAreaY1 - kAreaY0 - (chh * (float)rows + gap * (float)(rows - 1))) * 0.5f;
        for (int i = 0; i < n; i++) {
            const int r = i / cols, c = i % cols, inRow = std::min(cols, n - r * cols);
            const float rowW = cw * (float)inRow + gap * (float)(inRow - 1);
            const float x0 = gx0 + (gx1 - gx0 - rowW) * 0.5f + (float)c * (cw + gap), y0 = top + (float)r * (chh + gap);
            drawCallTile(x0, y0, x0 + cw, y0 + chh, tiles[(size_t)i], n <= 4, i == callSel_);
            hit(x0, y0, x0 + cw, y0 + chh, HitCallTile, i, tiles[(size_t)i].key);
        }
    } else {
        // focus: one big tile, the rest as a strip on the right
        int focusIdx = 0;
        for (int i = 0; i < n; i++) if (tiles[(size_t)i].key == callFocus_) focusIdx = i;
        const bool strip = n > 1;
        const float bx1 = strip ? W - 28.0f - kSideW - 16.0f : W - 28.0f;
        drawCallTile(28.0f, kAreaY0, bx1, kAreaY1, tiles[(size_t)focusIdx], true, callSel_ == focusIdx);
        hit(28.0f, kAreaY0, bx1, kAreaY1, HitCallTile, focusIdx, callFocus_);   // tapping the big one goes back to the grid
        if (strip) {
            const float sx0 = W - 28.0f - kSideW, sx1 = W - 28.0f, gap = 12.0f;
            const int shown = std::min(n - 1, 4);
            const float th = (kAreaY1 - kAreaY0 - gap * (float)(shown - 1)) / (float)shown;
            int k = 0, first = 0;
            // keep the selected tile of the strip on screen when there are more than four
            std::vector<int> order;
            for (int i = 0; i < n; i++) if (i != focusIdx) order.push_back(i);
            int selPos = 0;
            for (size_t i = 0; i < order.size(); i++) if (order[i] == callSel_) selPos = (int)i;
            first = std::max(0, std::min((int)order.size() - shown, selPos - shown + 1));
            for (int p = first; p < (int)order.size() && k < shown; p++, k++) {
                const float y0 = kAreaY0 + (float)k * (th + gap);
                drawCallTile(sx0, y0, sx1, y0 + th, tiles[(size_t)order[(size_t)p]], false, order[(size_t)p] == callSel_);
                hit(sx0, y0, sx1, y0 + th, HitCallTile, order[(size_t)p], tiles[(size_t)order[(size_t)p]].key);
            }
        }
    }

    // the controls
    D::gradBar(d, 0, kBarY0 - 2.0f, W, kBarY0, true, 0.5f);
    const float cy = (kBarY0 + H) * 0.5f;
    const bool muted = ci.muted || ci.deafened;
    struct Btn { D::Icon icon; bool on, bad; int kind; const char* hint; };
    std::vector<Btn> btns = {{D::Icon::Mic, !muted, muted, HitMic, "X"}, {D::Icon::Headset, !ci.deafened, ci.deafened, HitDeaf, "L"}};
    if (host_.cameraAvailable()) btns.push_back({D::Icon::Video, host_.cameraOn(), false, HitCamera, ""});
    btns.push_back({D::Icon::Sliders, false, false, HitMixer, "Y"});
    btns.push_back({D::Icon::Phone, false, true, HitLeave, ""});
    const float bw = 92.0f, bgap = 22.0f, total = bw * (float)btns.size() + bgap * (float)(btns.size() - 1);
    float x = (W - total) * 0.5f;
    for (const Btn& b : btns) {
        const bool leave = b.kind == HitLeave;
        const ImU32 bg = leave ? D::c().error : b.bad ? D::c().errorContainer : b.on ? D::c().secondaryContainer : D::c().surfaceHigh;
        const ImU32 fg = leave ? (D::c().light ? IM_COL32(255, 255, 255, 255) : D::c().surface) : b.bad ? D::c().onErrorContainer : b.on ? D::c().onSecondaryContainer : D::c().onSurface;
        D::roundRect(d, x, cy - 30.0f, x + bw, cy + 30.0f, 30.0f, bg);
        D::icon(d, b.icon, x + bw * 0.5f, cy, 28.0f, fg);
        if ((b.kind == HitMic && muted) || (b.kind == HitDeaf && ci.deafened)) d->AddLine(ImVec2(x + bw * 0.5f - 14.0f, cy - 14.0f), ImVec2(x + bw * 0.5f + 14.0f, cy + 14.0f), fg, 3.0f);
        if (b.hint[0]) D::textCentered(d, 14.0f, x + bw * 0.5f, cy + 31.0f, D::c().outline, b.hint);
        hit(x, cy - 34.0f, x + bw, cy + 34.0f, b.kind);
        x += bw + bgap;
    }
    // button hints on the left
    float hx = 28.0f;
    hx += D::hintChip(d, hx, cy - 4.0f, "A", callFocus_.empty() ? "Focus" : "Switch");
    hx += D::hintChip(d, hx, cy - 4.0f, "B", callFocus_.empty() ? "Back" : "Everybody");
    D::hintChip(d, W - 190.0f, cy - 4.0f, "R", "Watch");
}

void AppUi::updateCallView(const input::State& in, float dt) {
    (void)dt;
    const uint32_t t = in.trigger;
    const uint32_t kUp = pad::UP | pad::STICK_L_UP, kDown = pad::DOWN | pad::STICK_L_DOWN, kLeft = pad::LEFT | pad::STICK_L_LEFT, kRight = pad::RIGHT | pad::STICK_L_RIGHT;
    const voice::CallInfo ci = host_.callInfo();
    const std::vector<CallTile> tiles = callTiles();
    const int n = (int)tiles.size();
    callSel_ = std::max(0, std::min(std::max(0, n - 1), callSel_));

    if (t & pad::B) { if (callFocus_.empty()) closeCallView(); else focusTile(""); return; }
    if (t & pad::X) host_.setCallMuted(!ci.muted);
    if (t & pad::L) host_.setCallDeafened(!ci.deafened);
    if (t & pad::Y) { mixerOpen_ = true; mixerSel_ = 0; return; }
    if (t & (pad::R | pad::MINUS)) { if (t & pad::R) { watchOpen_ = true; watchSel_ = 0; } else cycleTvMode(); return; }
    if (n == 0) return;

    if (callFocus_.empty()) {
        const int cols = n <= 1 ? 1 : n <= 4 ? 2 : n <= 9 ? 3 : 4;
        if (t & kLeft) callSel_ = std::max(0, callSel_ - 1);
        if (t & kRight) callSel_ = std::min(n - 1, callSel_ + 1);
        if (t & kUp) callSel_ = std::max(0, callSel_ - cols);
        if (t & kDown) callSel_ = std::min(n - 1, callSel_ + cols);
        if (t & pad::A) focusTile(tiles[(size_t)callSel_].key);
    } else {
        int focusIdx = 0;
        for (int i = 0; i < n; i++) if (tiles[(size_t)i].key == callFocus_) focusIdx = i;
        auto step = [&](int dir) {   // the strip: everybody but the focused tile
            int i = callSel_;
            for (;;) {
                i += dir;
                if (i < 0 || i >= n) return;
                if (i != focusIdx) { callSel_ = i; return; }
            }
        };
        if (t & (kUp | kLeft)) step(-1);
        if (t & (kDown | kRight)) step(+1);
        if (callSel_ == focusIdx && n > 1) step(+1);
        if (t & pad::A) { if (callSel_ == focusIdx || n == 1) focusTile(""); else focusTile(tiles[(size_t)callSel_].key); }
    }
}

} // namespace ui
