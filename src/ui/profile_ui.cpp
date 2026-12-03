// The profile fly-out: tap your avatar and name at the bottom of the sidebar (or press Y outside a call) and a card opens above it with
// your status and a custom status line. Online, Invisible and Do Not Disturb:
//   Online          the normal green dot.
//   Invisible       you are connected and everything works, but everybody else sees you offline.
//   Do Not Disturb  a red dot for others, and this console plays no notification sound or ringtone.
// The custom line ("Studying", "Back at 8") shows under your name for your friends; it is typed with the software keyboard.
#include <algorithm>

#include "app_ui.h"
#include "dsn.h"
#include "layout.h"
#include "../discord/presence.h"
#include "../platform/input_map.h"

namespace ui {

using namespace layout;
namespace D = dsn;

namespace {
ImDrawList* dl() { return ImGui::GetBackgroundDrawList(); }
float textTop(float size, float cy) { return cy - size * 0.5f - 1.0f; }
const uint32_t kUp = pad::UP | pad::STICK_L_UP, kDown = pad::DOWN | pad::STICK_L_DOWN;
const char* kStatusLabel[3] = {"Online", "Invisible", "Do Not Disturb"};
const char* kStatusHint[3] = {"Everyone sees you are here.", "Connected, but you look offline to others.", "Red dot for others; no sounds on this console."};
} // namespace

const char* AppUi::statusLabel(int status) { return kStatusLabel[status < 0 ? 0 : status > 2 ? 2 : status]; }

void AppUi::openProfile() {
    profileOpen_ = true;
    profileSel_ = std::max(0, std::min(2, host_.myPresence().status));
}

void AppUi::closeProfile() { profileOpen_ = false; }

void AppUi::applyStatus(int status) {
    PresenceInfo p = host_.myPresence();
    p.status = std::max(0, std::min(2, status));
    host_.setMyPresence(p);
}

void AppUi::editStatusText() {
    PresenceInfo p = host_.myPresence();
    std::string text;
    if (!host_.prompt(u"Custom status", p.text, false, text)) return;
    p.text = discord::cleanCustomStatus(text);
    host_.setMyPresence(p);
}

void AppUi::activateProfileRow(int row) {
    if (row >= 0 && row <= 2) { applyStatus(row); profileSel_ = row; }
    else if (row == 3) editStatusText();
    else if (row == 4) { PresenceInfo p = host_.myPresence(); p.text.clear(); host_.setMyPresence(p); }
}

void AppUi::updateProfile(const input::State& in, float /*dt*/) {
    const uint32_t t = in.trigger;
    if (t & (pad::B | pad::Y)) { closeProfile(); return; }
    const bool hasText = !host_.myPresence().text.empty();
    const int last = hasText ? 4 : 3;
    profileSel_ = std::max(0, std::min(last, profileSel_));
    if (t & kUp) profileSel_ = std::max(0, profileSel_ - 1);
    if (t & kDown) profileSel_ = std::min(last, profileSel_ + 1);
    if (t & pad::A) activateProfileRow(profileSel_);
}

void AppUi::drawProfile() {
    ImDrawList* d = dl();
    const PresenceInfo pr = host_.myPresence();
    discord::User me;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        me = host_.state().me();
    }
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), D::alpha(D::c().scrim, 0.45f));
    hit(0, 0, W, H, HitClose, 5);   // a tap outside the card closes it

    const bool hasText = !pr.text.empty();
    const float x0 = SIDE_X0 + 12.0f, x1 = SIDE_X1 + 130.0f;   // wider than the sidebar: the hints need the room
    const float rowH = 62.0f, headH = 158.0f;
    const float h = headH + 3.0f * rowH + 12.0f + rowH + (hasText ? rowH : 0.0f) + 16.0f;
    const float y1 = USER_Y0 - 10.0f, y0 = y1 - h;
    D::roundRect(d, x0, y0, x1, y1, 30.0f, D::c().surfaceContainer);
    hit(x0, y0, x1, y1, HitNone);   // taps on the card itself do not close it

    // banner + avatar + name
    D::roundRect(d, x0, y0, x1, y0 + 64.0f, 30.0f, D::c().primaryContainer);
    d->AddRectFilled(ImVec2(x0, y0 + 36.0f), ImVec2(x1, y0 + 64.0f), D::c().primaryContainer);
    drawUserAvatar(d, x0 + 56.0f, y0 + 70.0f, 36.0f, me);
    d->AddCircle(ImVec2(x0 + 56.0f, y0 + 70.0f), 39.0f, D::c().surfaceContainer, 40, 6.0f);
    const ImU32 dot = pr.status == 0 ? D::c().online : pr.status == 2 ? D::c().error : D::c().outline;
    d->AddCircleFilled(ImVec2(x0 + 82.0f, y0 + 96.0f), 11.0f, D::c().surfaceContainer, 16);
    d->AddCircleFilled(ImVec2(x0 + 82.0f, y0 + 96.0f), 8.0f, dot, 16);
    D::text(d, D::S, x0 + 108.0f, y0 + 76.0f, D::c().onSurface, D::fit(D::S, me.display().empty() ? "You" : me.display(), x1 - x0 - 124.0f), 0.0f, true);
    D::text(d, D::XS, x0 + 108.0f, y0 + 106.0f, D::c().onSurfaceVariant,
            D::fit(D::XS, hasText ? pr.text : std::string(kStatusLabel[std::max(0, std::min(2, pr.status))]), x1 - x0 - 124.0f));

    float y = y0 + headH;
    D::text(d, 16.0f, x0 + 26.0f, y - 26.0f, D::c().onSurfaceVariant, "STATUS", 0.0f, true);
    for (int i = 0; i < 3; i++) {
        const float ry0 = y, ry1 = y + rowH - 6.0f, cy = (ry0 + ry1) * 0.5f;
        const bool sel = pr.status == i, focus = profileSel_ == i;
        D::roundRect(d, x0 + 12.0f, ry0, x1 - 12.0f, ry1, 22.0f, sel ? D::c().secondaryContainer : D::c().surfaceLow);
        if (focus) D::roundRectOutline(d, x0 + 12.0f, ry0, x1 - 12.0f, ry1, 22.0f, D::c().primary, 3.0f);
        const ImU32 c = i == 0 ? D::c().online : i == 2 ? D::c().error : D::c().outline;
        d->AddCircleFilled(ImVec2(x0 + 44.0f, cy), 10.0f, c, 16);
        const ImU32 bg = sel ? D::c().secondaryContainer : D::c().surfaceLow;
        if (i == 1) d->AddCircleFilled(ImVec2(x0 + 44.0f, cy), 5.0f, bg, 16);                                             // hollow: invisible
        if (i == 2) d->AddRectFilled(ImVec2(x0 + 38.0f, cy - 2.0f), ImVec2(x0 + 50.0f, cy + 2.0f), bg, 2.0f);            // the dnd bar
        D::text(d, D::S, x0 + 68.0f, ry0 + 8.0f, sel ? D::c().onSecondaryContainer : D::c().onSurface, kStatusLabel[i], 0.0f, true);
        D::text(d, 16.0f, x0 + 68.0f, ry0 + 34.0f, sel ? D::c().onSecondaryContainer : D::c().onSurfaceVariant, D::fit(16.0f, kStatusHint[i], x1 - x0 - 130.0f));
        if (sel) D::icon(d, D::Icon::Check, x1 - 40.0f, cy, 22.0f, D::c().onSecondaryContainer);
        hit(x0 + 12.0f, ry0, x1 - 12.0f, ry1, HitProfileRow, i);
        y += rowH;
    }
    y += 12.0f;
    {   // the custom line
        const float ry0 = y, ry1 = y + rowH - 6.0f, cy = (ry0 + ry1) * 0.5f;
        D::roundRect(d, x0 + 12.0f, ry0, x1 - 12.0f, ry1, 22.0f, D::c().surfaceLow);
        if (profileSel_ == 3) D::roundRectOutline(d, x0 + 12.0f, ry0, x1 - 12.0f, ry1, 22.0f, D::c().primary, 3.0f);
        D::icon(d, D::Icon::Edit, x0 + 44.0f, cy, 22.0f, D::c().primary);
        D::text(d, D::S, x0 + 68.0f, textTop(D::S, cy), D::c().primary, hasText ? "Change custom status" : "Set a custom status", 0.0f, true);
        hit(x0 + 12.0f, ry0, x1 - 12.0f, ry1, HitProfileRow, 3);
        y += rowH;
    }
    if (hasText) {
        const float ry0 = y, ry1 = y + rowH - 6.0f, cy = (ry0 + ry1) * 0.5f;
        D::roundRect(d, x0 + 12.0f, ry0, x1 - 12.0f, ry1, 22.0f, D::c().surfaceLow);
        if (profileSel_ == 4) D::roundRectOutline(d, x0 + 12.0f, ry0, x1 - 12.0f, ry1, 22.0f, D::c().primary, 3.0f);
        D::icon(d, D::Icon::Close, x0 + 44.0f, cy, 20.0f, D::c().error);
        D::text(d, D::S, x0 + 68.0f, textTop(D::S, cy), D::c().error, "Clear custom status", 0.0f, true);
        hit(x0 + 12.0f, ry0, x1 - 12.0f, ry1, HitProfileRow, 4);
    }
}

} // namespace ui
