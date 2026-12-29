// Settings, laid out like Discord's settings page (a column of pages on the left, the open page on the right), and the call's volume
// mixer. Both open over the GamePad's main screen and take over input while open (see AppUi::updateSettings / updateMixer).
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app_ui.h"
#include "dsn.h"
#include "layout.h"
#include "settings_model.h"
#include "../voice/call_info.h"

namespace ui {

using namespace layout;
namespace D = dsn;

namespace {

ImDrawList* dl() { return ImGui::GetBackgroundDrawList(); }
float textTop(float size, float cy) { return cy - size * 0.5f - 1.0f; }

// A Material switch: a pill track with a round thumb.
void drawSwitch(ImDrawList* d, float xRight, float cy, bool on) {
    const float w = 68.0f, h = 38.0f, x0 = xRight - w;
    if (on) D::gradPill(d, x0, cy - h * 0.5f, xRight, cy + h * 0.5f, true);
    else D::pill(d, x0, cy - h * 0.5f, xRight, cy + h * 0.5f, D::c().surfaceHighest);
    if (!on) D::roundRectOutline(d, x0, cy - h * 0.5f, xRight, cy + h * 0.5f, h * 0.5f, D::c().outline, 2.0f);
    const float tx = on ? xRight - h * 0.5f : x0 + h * 0.5f;
    d->AddCircleFilled(ImVec2(tx, cy), on ? 14.0f : 10.0f, on ? D::c().onGrad : D::c().outline, 20);
    if (on) D::icon(d, D::Icon::Check, tx, cy, 16.0f, D::c().gradB);
}

// A slider: track, filled part, knob. Returns nothing; the caller records the touch target.
void drawSliderBar(ImDrawList* d, float x0, float x1, float cy, float fraction, bool focus) {
    fraction = std::max(0.0f, std::min(1.0f, fraction));
    D::pill(d, x0, cy - 6.0f, x1, cy + 6.0f, D::c().surfaceHighest);
    if (fraction > 0.01f) D::gradPill(d, x0, cy - 6.0f, x0 + (x1 - x0) * fraction, cy + 6.0f, true);
    const float kx = x0 + (x1 - x0) * fraction;
    d->AddCircleFilled(ImVec2(kx, cy), focus ? 17.0f : 14.0f, D::gradAt(fraction), 24);
    if (focus) d->AddCircle(ImVec2(kx, cy), 22.0f, D::alpha(D::c().primary, 0.45f), 24, 3.0f);
}

} // namespace

// ---- settings --------------------------------------------------------------------------------------------------------------------

void AppUi::drawSettings() {
    ImDrawList* d = dl();
    const float sideW = 330.0f;
    D::background(d);
    D::panel(d, 0, 0, W, H, D::c().chat, 0.0f);
    D::panel(d, 0, 0, sideW, H, D::c().sidebar, 0.0f);
    hit(0, 0, W, H, HitNone);   // nothing underneath is touchable

    // left: the pages
    D::text(d, D::XS, 36.0f, 34.0f, D::c().onSurfaceVariant, "USER SETTINGS", 0.0f, true);
    static const D::Icon icons[kSettingsPageCount] = {D::Icon::Person, D::Icon::Palette, D::Icon::Mic, D::Icon::Alert, D::Icon::Grid, D::Icon::Spotlight, D::Icon::Gear, D::Icon::Headset};
    for (int i = 0; i < kSettingsPageCount; i++) {
        const float y0 = 72.0f + (float)i * 58.0f, y1 = y0 + 52.0f;
        const bool sel = i == settingsPage_;
        if (sel) D::roundRect(d, 18.0f, y0, sideW - 18.0f, y1, 20.0f, D::c().secondaryContainer);
        const ImU32 ink = sel ? D::c().onSecondaryContainer : D::c().onSurfaceVariant;
        D::icon(d, icons[i], 52.0f, (y0 + y1) * 0.5f, 26.0f, ink);
        D::text(d, D::S, 82.0f, textTop(D::S, (y0 + y1) * 0.5f), ink, settingsPageLabel(i), 0.0f, sel);
        hit(18.0f, y0, sideW - 18.0f, y1, HitSettingsPage, i);
    }
    d->AddLine(ImVec2(36.0f, 72.0f + kSettingsPageCount * 58.0f + 6.0f), ImVec2(sideW - 36.0f, 72.0f + kSettingsPageCount * 58.0f + 6.0f), D::c().surfaceHighest, 2.0f);
    {   // Log Out, red, at the bottom of the column like the desktop client
        const float y0 = H - 150.0f, y1 = y0 + 56.0f;
        const bool armed = logoutArm_ > 0.0f;
        if (armed) D::roundRect(d, 18.0f, y0, sideW - 18.0f, y1, 20.0f, D::c().errorContainer);
        D::icon(d, D::Icon::Logout, 52.0f, (y0 + y1) * 0.5f, 26.0f, armed ? D::c().onErrorContainer : D::c().error);
        D::text(d, D::S, 82.0f, textTop(D::S, (y0 + y1) * 0.5f), armed ? D::c().onErrorContainer : D::c().error, armed ? "Press again to log out" : "Log Out", 0.0f, true);
        hit(18.0f, y0, sideW - 18.0f, y1, HitButton, SID_LogOut);
    }
    D::text(d, D::XS, 36.0f, H - 70.0f, D::c().outline, "DiiscordU for Wii U", 0.0f);

    // right: the open page
    const float cx0 = sideW + 44.0f, cx1 = W - 56.0f;
    D::text(d, D::XL, cx0, 26.0f, D::c().onSurface, settingsPageLabel(settingsPage_), 0.0f, true);
    const float closeX = W - 36.0f;
    D::roundRectOutline(d, closeX - 24.0f, 30.0f, closeX + 24.0f, 78.0f, 24.0f, D::c().outline, 2.5f);
    D::icon(d, D::Icon::Close, closeX, 54.0f, 24.0f, D::c().onSurfaceVariant);
    D::textCentered(d, 14.0f, closeX, 82.0f, D::c().outline, "B");
    hit(closeX - 34.0f, 20.0f, W, 100.0f, HitClose, 2);

    if (settingsPage_ == kAppearancePage) {
        drawAppearance(cx0, cx1, 104.0f, H - 74.0f);
        float hx = cx0;
        hx += D::hintChip(d, hx, H - 56.0f, "L R", "Page");
        hx += D::hintChip(d, hx, H - 56.0f, "\xE2\x86\x95", "Select");
        hx += D::hintChip(d, hx, H - 56.0f, "\xE2\x86\x94", "Change");
        hx += D::hintChip(d, hx, H - 56.0f, "A", "Edit");
        D::hintChip(d, hx, H - 56.0f, "B", "Close");
        if (colorOpen_) drawColorPicker();
        return;
    }
    float y = 112.0f;
    const auto items = settingsItemsNow();
    // Long pages (many saved accounts) scroll so that the selected row is always on screen.
    const float viewTop = 104.0f, viewBot = H - 76.0f;
    {
        float yy = settingsPage_ == 0 ? 112.0f + 190.0f : 112.0f;
        if (settingsSel_ <= 0) settingsScroll_ = 0.0f;
        for (size_t i = 0; i < items.size(); i++) {
            const float h = items[i].kind == SI_Slider ? 104.0f : items[i].kind == SI_Button && settingsPage_ != kVoicePluginPage ? 62.0f : 80.0f;
            if ((int)i == settingsSel_) {
                if (yy + h - settingsScroll_ > viewBot) settingsScroll_ = yy + h - viewBot;
                if (yy - settingsScroll_ < viewTop) settingsScroll_ = std::max(0.0f, yy - viewTop);
            }
            yy += h + 14.0f;
        }
    }
    y -= settingsScroll_;
    if (settingsPage_ == 0 && settingsScroll_ < 1.0f) {   // the profile card
        discord::User me;
        {
            std::lock_guard<std::mutex> l(host_.state().mutex());
            me = host_.state().me();
        }
        D::roundRect(d, cx0, y, cx1, y + 168.0f, 28.0f, D::c().surfaceLow);
        D::roundRect(d, cx0, y, cx1, y + 64.0f, 28.0f, D::c().primaryContainer);
        d->AddRectFilled(ImVec2(cx0, y + 36.0f), ImVec2(cx1, y + 64.0f), D::c().primaryContainer);
        drawUserAvatar(d, cx0 + 68.0f, y + 66.0f, 44.0f, me);
        d->AddCircle(ImVec2(cx0 + 68.0f, y + 66.0f), 47.0f, D::c().surfaceLow, 40, 6.0f);
        D::text(d, D::M, cx0 + 138.0f, y + 78.0f, D::c().onSurface, D::fit(D::M, me.display().empty() ? "You" : me.display(), cx1 - cx0 - 330.0f), 0.0f, true);
        if (!me.username.empty()) D::text(d, D::XS, cx0 + 138.0f, y + 112.0f, D::c().onSurfaceVariant, "@" + me.username);
        if (host_.presenceEnabled()) {
            const float bx1 = cx1 - 22.0f, bx0 = bx1 - 170.0f;
            D::roundRect(d, bx0, y + 96.0f, bx1, y + 130.0f, 12.0f, D::alpha(D::c().online, 0.2f));
            D::icon(d, D::Icon::Gamepad, bx0 + 26.0f, y + 113.0f, 22.0f, D::c().online);
            D::text(d, 16.0f, bx0 + 46.0f, y + 103.0f, D::c().online, "CONSOLE", 0.0f, true);
        }
    }
    if (settingsPage_ == 0) y += 190.0f;

    for (size_t i = 0; i < items.size(); i++) {
        const SettingsItem& it = items[i];
        const bool focus = (int)i == settingsSel_;
        const bool hinted = it.kind == SI_Button && settingsPage_ == kVoicePluginPage;
        const float h = it.kind == SI_Slider ? 104.0f : it.kind == SI_Button && !hinted ? 62.0f : 80.0f;
        const float y0 = y, y1 = y + h;
        if (y0 < viewTop - 1.0f || y1 > viewBot + 1.0f) { y = y1 + 14.0f; continue; }   // scrolled out
        D::roundRect(d, cx0, y0, cx1, y1, 24.0f, D::c().surfaceLow);
        if (focus) D::roundRectOutline(d, cx0 - 2.0f, y0 - 2.0f, cx1 + 2.0f, y1 + 2.0f, 26.0f, D::c().primary, 3.0f);
        const bool danger = it.id == SID_LogOut;
        if (it.kind == SI_Button) {
            const bool armed = it.id == SID_LogOut && logoutArm_ > 0.0f;
            const std::string label = armed ? "Press again to log out" : it.label;
            D::text(d, D::S, cx0 + 28.0f, hinted ? y0 + 14.0f : textTop(D::S, (y0 + y1) * 0.5f), danger ? D::c().error : D::c().primary, D::fit(D::S, label, cx1 - cx0 - 60.0f), 0.0f, true);
            if (hinted) D::text(d, D::XS, cx0 + 28.0f, y0 + 44.0f, D::c().onSurfaceVariant, D::fit(D::XS, it.hint, cx1 - cx0 - 60.0f));
            if (isAccountButton(it.id)) {
                const size_t ai = (size_t)(it.id - SID_AccountBase);
                const bool cur = ai < acct_.size() && acct_[ai].current;
                if (cur) {
                    D::roundRect(d, cx1 - 150.0f, y0 + 16.0f, cx1 - 24.0f, y1 - 16.0f, 15.0f, D::alpha(D::c().online, 0.2f));
                    D::textCentered(d, 16.0f, cx1 - 87.0f, textTop(16.0f, (y0 + y1) * 0.5f), D::c().online, "ACTIVE");
                } else {
                    D::text(d, D::XS, cx1 - 170.0f, textTop(D::XS, (y0 + y1) * 0.5f), D::c().onSurfaceVariant, "Switch");
                }
            }
            hit(cx0, y0, cx1, y1, HitButton, it.id);
        } else {
            const bool warned = it.kind == SI_Toggle && it.id == warnArmId_ && warnArm_ > 0.0f;
            if (warned) {   // a plugin (or the console identity) with a warning: say what is wrong, and ask again
                const plugins::Registry& reg = host_.pluginRegistry();
                const size_t pi = (size_t)(it.id - SID_PluginBase);
                const char* w = it.id == SID_ConsoleIcon ? "This tells Discord you are on a console you are not using"
                                : pi < reg.count() && reg.at(pi).warning() ? reg.at(pi).warning() : "Warning";
                D::roundRect(d, cx0, y0, cx1, y1, 24.0f, D::c().errorContainer);
                D::icon(d, D::Icon::Alert, cx0 + 38.0f, (y0 + y1) * 0.5f, 30.0f, D::c().onErrorContainer);
                D::text(d, D::S, cx0 + 76.0f, y0 + 12.0f, D::c().onErrorContainer, D::fit(D::S, w, cx1 - cx0 - 200.0f), 0.0f, true);
                D::text(d, D::XS, cx0 + 76.0f, y0 + 12.0f + 30.0f, D::c().onErrorContainer, D::fit(D::XS, "Your account could get banned. Press again to turn it on.", cx1 - cx0 - 200.0f));
                if (focus) D::roundRectOutline(d, cx0 - 2.0f, y0 - 2.0f, cx1 + 2.0f, y1 + 2.0f, 26.0f, D::c().error, 3.0f);
            } else {
            D::text(d, D::S, cx0 + 28.0f, y0 + 14.0f, D::c().onSurface, it.label, 0.0f, true);
            if (it.hint[0]) D::text(d, D::XS, cx0 + 28.0f, y0 + 14.0f + 30.0f, D::c().onSurfaceVariant, D::fit(D::XS, it.hint, cx1 - cx0 - (it.kind == SI_Toggle ? 160.0f : 60.0f)));
            }
            if (it.kind == SI_Toggle) {
                drawSwitch(d, cx1 - 28.0f, (y0 + y1) * 0.5f, toggleValue(it.id));
                hit(cx0, y0, cx1, y1, HitToggle, it.id);
            } else {
                const int v = sliderValue(it.id), mx = sliderMax(it.id);
                const float sx0 = cx0 + 28.0f, sx1 = cx1 - 120.0f, sy = y1 - 26.0f;
                drawSliderBar(d, sx0, sx1, sy, (float)v / (float)mx, focus);
                D::text(d, D::S, sx1 + 28.0f, textTop(D::S, sy), D::c().onSurface, std::to_string(v) + "%", 0.0f, true);
                hit(sx0 - 20.0f, sy - 28.0f, sx1 + 20.0f, sy + 28.0f, HitSlider, it.id, "", sx0, sx1);
            }
        }
        y = y1 + 14.0f;
    }

    // hints
    float hx = cx0;
    hx += D::hintChip(d, hx, H - 56.0f, "L R", "Page");
    hx += D::hintChip(d, hx, H - 56.0f, "\xE2\x86\x95", "Select");
    hx += D::hintChip(d, hx, H - 56.0f, "\xE2\x86\x94", "Adjust");
    hx += D::hintChip(d, hx, H - 56.0f, "A", "Toggle / press");
    D::hintChip(d, hx, H - 56.0f, "B", "Close");
    if (ledEditOpen_) drawLedEditor();
}

// ---- the popup of Voice in Games ---------------------------------------------------------------------------------------------------

void AppUi::drawVoiceCard() {
    static const char* const kWarning =
        "AudioBridge is still EXPERIMENTAL and might cause problems with other homebrew apps.";
    std::string title, body;
    const char* yes = "OK";
    const char* no = nullptr;
    switch (voiceCard_) {
    case VoiceCard::ConfirmEnable:
    case VoiceCard::Help:
        title = voiceCard_ == VoiceCard::Help ? "Voice in games" : "Turn on voice in games?";
        body = std::string("Turning it on switches OFF every other plugin that uses AudioBridge (Ufin Background Music, SD Background Music, "
               "the AudioBridge tests): there is not enough plugin memory for both. They stay off if you turn this off again.\n\n"
               "If the AudioBridge module is not on your SD card, DiiscordU downloads the latest one from GitHub.\n\n") + kWarning +
               "\n\nChanges apply after you turn the console off and on.";
        if (voiceCard_ == VoiceCard::ConfirmEnable) { yes = "Turn on"; no = "Cancel"; }
        break;
    case VoiceCard::ConfirmUpdate:
        title = "Download AudioBridge?";
        body = std::string("DiiscordU will download the latest AudioBridge module from GitHub and replace the one on your SD card.\n\n") + kWarning;
        yes = "Download"; no = "Cancel";
        break;
    case VoiceCard::Busy:
        title = "Working...";
        body = "If AudioBridge is needed, it is being downloaded from GitHub.";
        yes = nullptr; no = "Cancel";
        break;
    default:
        title = voiceMessage_.title;
        body = voiceMessage_.text;
        break;
    }
    ImDrawList* d = dl();
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), D::c().scrim);
    hit(0, 0, W, H, HitNone);
    const float px0 = 240.0f, px1 = W - 240.0f, textW = px1 - px0 - 80.0f;
    const float h = D::wrappedHeight(D::S, body, textW) + 200.0f;
    const float py0 = std::max(20.0f, (H - h) * 0.5f), py1 = py0 + h;
    D::roundRect(d, px0, py0, px1, py1, 38.0f, D::c().surfaceContainer);
    D::text(d, D::L, px0 + 40.0f, py0 + 30.0f, voiceCard_ == VoiceCard::Result && voiceMessage_.error ? D::c().error : D::c().onSurface, title, 0.0f, true);
    D::wrapped(d, D::S, px0 + 40.0f, py0 + 90.0f, textW, D::c().onSurfaceVariant, body);
    float x1 = px1 - 36.0f;
    const float by0 = py1 - 82.0f, by1 = py1 - 28.0f;
    auto button = [&](const char* glyph, const char* label, int kind, bool filled) {
        const std::string t = std::string(glyph) + "  " + label;
        const float bw = D::textSize(D::S, t).x + 64.0f;
        D::roundRect(d, x1 - bw, by0, x1, by1, 27.0f, filled ? D::c().primary : D::c().surfaceHighest);
        D::textCentered(d, D::S, x1 - bw * 0.5f, textTop(D::S, (by0 + by1) * 0.5f), filled ? D::c().onPrimary : D::c().onSurface, t);
        hit(x1 - bw, by0, x1, by1, kind);
        x1 -= bw + 16.0f;
    };
    if (yes) button("A", yes, HitVoiceYes, true);
    if (no) button("B", no, HitVoiceNo, false);
}

// ---- volume mixer --------------------------------------------------------------------------------------------------------------

void AppUi::drawMixer() {
    ImDrawList* d = dl();
    const voice::CallInfo ci = host_.callInfo();
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), D::c().scrim);
    hit(0, 0, W, H, HitNone);   // swallow touches outside the panel
    const float px0 = 230.0f, px1 = W - 230.0f, py0 = 70.0f, py1 = H - 70.0f;
    D::roundRect(d, px0, py0, px1, py1, 38.0f, D::c().surfaceContainer);
    D::icon(d, D::Icon::Sliders, px0 + 48.0f, py0 + 52.0f, 30.0f, D::c().primary);
    D::text(d, D::L, px0 + 80.0f, py0 + 26.0f, D::c().onSurface, "Volume mixer", 0.0f, true);
    D::text(d, D::XS, px0 + 80.0f, py0 + 66.0f, D::c().onSurfaceVariant, "Only you hear these changes. They are remembered for next time.");
    const float cx = px1 - 44.0f, cy = py0 + 50.0f;
    D::roundRect(d, cx - 24.0f, cy - 24.0f, cx + 24.0f, cy + 24.0f, 24.0f, D::c().surfaceHigh);
    D::icon(d, D::Icon::Close, cx, cy, 22.0f, D::c().onSurfaceVariant);
    hit(cx - 34.0f, cy - 34.0f, cx + 34.0f, cy + 34.0f, HitClose, 3);

    struct Entry { std::string id; discord::User user; };
    std::vector<Entry> others;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        for (const voice::Participant& p : ci.participants) {
            if (p.self) continue;
            Entry e{p.userId, host_.state().userById(p.userId)};
            if (e.user.username.empty() && e.user.globalName.empty()) e.user.username = "User";
            others.push_back(e);
        }
    }
    if (others.empty()) {
        D::textCentered(d, D::M, (px0 + px1) * 0.5f, (py0 + py1) * 0.5f - 10.0f, D::c().onSurfaceVariant, "Nobody else is in the call yet");
    }
    const float rowH = 84.0f, listTop = py0 + 110.0f, listBottom = py1 - 64.0f;
    const int visible = std::max(1, (int)((listBottom - listTop) / rowH));
    const int n = (int)others.size();
    const int sel = std::max(0, std::min(std::max(0, n - 1), mixerSel_));
    const int first = std::max(0, std::min(std::max(0, n - visible), sel - visible / 2));
    for (int i = first; i < n && i < first + visible; i++) {
        const Entry& e = others[(size_t)i];
        const float y0 = listTop + (float)(i - first) * rowH, y1 = y0 + rowH - 8.0f, cy2 = (y0 + y1) * 0.5f;
        const bool focus = i == sel;
        const bool silenced = host_.userMuted(e.id);
        const int vol = host_.userVolume(e.id);
        D::roundRect(d, px0 + 24.0f, y0, px1 - 24.0f, y1, 26.0f, focus ? D::c().surfaceHighest : D::c().surfaceLow);
        if (focus) D::roundRectOutline(d, px0 + 24.0f, y0, px1 - 24.0f, y1, 26.0f, D::c().primary, 3.0f);
        drawUserAvatar(d, px0 + 74.0f, cy2, 27.0f, e.user);
        D::text(d, D::S, px0 + 120.0f, textTop(D::S, cy2), D::c().onSurface, D::fit(D::S, e.user.display(), 250.0f), 0.0f, true);
        const float sx0 = px0 + 400.0f, sx1 = px1 - 220.0f;
        drawSliderBar(d, sx0, sx1, cy2, silenced ? 0.0f : (float)vol / 200.0f, focus);
        hit(sx0 - 20.0f, cy2 - 30.0f, sx1 + 20.0f, cy2 + 30.0f, HitSlider, SID_MixerUser, e.id, sx0, sx1);
        D::text(d, D::S, sx1 + 30.0f, textTop(D::S, cy2), silenced ? D::c().error : D::c().onSurface, silenced ? "Muted" : std::to_string(vol) + "%", 0.0f, true);
        const float mx = px1 - 74.0f;
        D::roundRect(d, mx - 26.0f, cy2 - 26.0f, mx + 26.0f, cy2 + 26.0f, 18.0f, silenced ? D::c().errorContainer : D::c().surfaceHigh);
        D::icon(d, D::Icon::Headset, mx, cy2, 26.0f, silenced ? D::c().onErrorContainer : D::c().onSurfaceVariant);
        if (silenced) d->AddLine(ImVec2(mx - 14.0f, cy2 - 14.0f), ImVec2(mx + 14.0f, cy2 + 14.0f), D::c().onErrorContainer, 3.0f);
        hit(mx - 32.0f, y0, mx + 32.0f, y1, HitMuteUser, 0, e.id);
    }
    float hx = px0 + 40.0f;
    hx += D::hintChip(d, hx, py1 - 54.0f, "\xE2\x86\x95", "Person");
    hx += D::hintChip(d, hx, py1 - 54.0f, "\xE2\x86\x94", "Volume");
    hx += D::hintChip(d, hx, py1 - 54.0f, "A", "Mute for me");
    D::hintChip(d, hx, py1 - 54.0f, "B", "Close");
}

// ---- watch: the call, copied to the GamePad, to choose what the TV shows --------------------------------------------------------

void AppUi::drawWatch() {
    ImDrawList* d = dl();
    const voice::CallInfo ci = host_.callInfo();
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), D::c().scrim);
    hit(0, 0, W, H, HitNone);
    const float px0 = 44.0f, px1 = W - 44.0f, py0 = 40.0f, py1 = H - 40.0f;
    D::roundRect(d, px0, py0, px1, py1, 38.0f, D::c().surfaceContainer);
    D::icon(d, D::Icon::Tv, px0 + 48.0f, py0 + 52.0f, 30.0f, D::c().primary);
    D::text(d, D::L, px0 + 82.0f, py0 + 24.0f, D::c().onSurface, "Watch", 0.0f, true);
    int camsOn = 0;
    for (const std::string& u : wantCams_) if (cameraOf(u)) camsOn++;
    D::text(d, D::XS, px0 + 82.0f, py0 + 64.0f, D::c().onSurfaceVariant,
            "Tap a person to show their camera on the TV, or a stream to watch it. Cameras: " + std::to_string(camsOn) + " of " + std::to_string(host_.maxCameras()) +
            ".  Streams: one at a time.");
    const float cx = px1 - 44.0f, cy = py0 + 50.0f;
    D::roundRect(d, cx - 24.0f, cy - 24.0f, cx + 24.0f, cy + 24.0f, 24.0f, D::c().surfaceHigh);
    D::icon(d, D::Icon::Close, cx, cy, 22.0f, D::c().onSurfaceVariant);
    hit(cx - 34.0f, cy - 34.0f, cx + 34.0f, cy + 34.0f, HitClose, 4);

    std::vector<const voice::Participant*> people;
    for (const voice::Participant& p : ci.participants) if (!p.self) people.push_back(&p);
    const int S = (int)streamers_.size(), P = (int)people.size();
    watchSel_ = std::max(0, std::min(std::max(0, S + P - 1), watchSel_));
    float y = py0 + 104.0f;
    const float left = px0 + 36.0f, right = px1 - 36.0f;

    if (S > 0) {   // streams: each is a card with the streamer's picture, a LIVE tag and what it is doing
        D::text(d, D::XS, left, y, D::c().onSurfaceVariant, "STREAMS", 0.0f, true);
        y += 30.0f;
        const float cw = 330.0f, chh = 104.0f;
        for (int i = 0; i < S; i++) {
            const float x0 = left + (float)i * (cw + 14.0f), y0 = y;
            if (x0 + cw > right) break;
            discord::User u;
            {
                std::lock_guard<std::mutex> l(host_.state().mutex());
                u = host_.state().userById(streamers_[(size_t)i]);
            }
            const bool mine = (streamNow_.state == StreamInfo::Starting || streamNow_.state == StreamInfo::Watching) && streamNow_.streamerId == streamers_[(size_t)i];
            D::roundRect(d, x0, y0, x0 + cw, y0 + chh, 26.0f, mine ? D::c().primaryContainer : D::c().surfaceHigh);
            if (watchSel_ == i) D::roundRectOutline(d, x0 - 3.0f, y0 - 3.0f, x0 + cw + 3.0f, y0 + chh + 3.0f, 29.0f, D::c().primary, 3.5f);
            drawUserAvatar(d, x0 + 54.0f, y0 + chh * 0.5f, 30.0f, u);
            D::text(d, D::S, x0 + 100.0f, y0 + 20.0f, mine ? D::c().onPrimaryContainer : D::c().onSurface, D::fit(D::S, u.display().empty() ? "User" : u.display(), cw - 120.0f), 0.0f, true);
            D::roundRect(d, x0 + 100.0f, y0 + 56.0f, x0 + 160.0f, y0 + 82.0f, 9.0f, IM_COL32(237, 66, 69, 255));
            D::textCentered(d, 14.0f, x0 + 130.0f, y0 + 58.0f, IM_COL32(255, 255, 255, 255), "LIVE");
            const char* st = !mine ? "Tap to watch" : streamNow_.state == StreamInfo::Starting ? "Connecting..." : "Watching (tap to stop)";
            D::text(d, D::XS, x0 + 172.0f, y0 + 58.0f, mine ? D::c().onPrimaryContainer : D::c().onSurfaceVariant, st);
            hit(x0, y0, x0 + cw, y0 + chh, HitWatchStream, i, streamers_[(size_t)i]);
        }
        y += chh + 26.0f;
    }

    D::text(d, D::XS, left, y, D::c().onSurfaceVariant, "PEOPLE (" + std::to_string(P) + ")", 0.0f, true);
    y += 30.0f;
    if (P == 0) {
        D::textCentered(d, D::M, (px0 + px1) * 0.5f, y + 70.0f, D::c().onSurfaceVariant, "Nobody else is in the call yet");
    }
    const int cols = 4;
    const float gap = 14.0f, cw = (right - left - gap * (float)(cols - 1)) / (float)cols;
    const float chh = S > 0 ? 156.0f : 190.0f;
    const float areaBottom = py1 - 70.0f;
    const int rowsVisible = std::max(1, (int)((areaBottom - y + gap) / (chh + gap)));
    const int selRow = watchSel_ >= S ? (watchSel_ - S) / cols : 0;
    const int firstRow = std::max(0, selRow - rowsVisible + 1);
    for (int i = 0; i < P; i++) {
        const int r = i / cols, c = i % cols;
        if (r < firstRow || r >= firstRow + rowsVisible) continue;
        const float x0 = left + (float)c * (cw + gap), y0 = y + (float)(r - firstRow) * (chh + gap);
        const voice::Participant& p = *people[(size_t)i];
        const float cardBottom = y0 + chh - 44.0f;   // the card, and a button row under it
        drawParticipantCard(x0, y0, x0 + cw, cardBottom, p, ci, isStreamer(p.userId), true);
        const CameraInfo* cam = cameraOf(p.userId);
        const bool on = cam && wantCams_.count(p.userId) > 0;
        const float by0 = cardBottom + 8.0f, by1 = y0 + chh;
        D::roundRect(d, x0, by0, x0 + cw, by1, 18.0f, on ? D::c().primary : cam ? D::c().surfaceHigh : D::alpha(D::c().surfaceHigh, 0.5f));
        if (cam) {
            D::icon(d, D::Icon::Video, x0 + cw * 0.5f - 62.0f, (by0 + by1) * 0.5f, 20.0f, on ? D::c().onPrimary : D::c().primary);
            D::text(d, D::XS, x0 + cw * 0.5f - 40.0f, textTop(D::XS, (by0 + by1) * 0.5f), on ? D::c().onPrimary : D::c().onSurface, on ? "Watching" : "Watch camera", 0.0f, true);
        } else {
            D::textCentered(d, D::XS, x0 + cw * 0.5f, textTop(D::XS, (by0 + by1) * 0.5f), D::c().outline, "No camera");
        }
        if (watchSel_ == S + i) D::roundRectOutline(d, x0 - 3.0f, y0 - 3.0f, x0 + cw + 3.0f, y0 + chh + 3.0f, 25.0f, D::c().primary, 3.5f);
        hit(x0, y0, x0 + cw, y0 + chh, HitWatchCard, i, p.userId);
    }
    float hx = px0 + 40.0f;
    hx += D::hintChip(d, hx, py1 - 54.0f, "\xE2\x86\x95\xE2\x86\x94", "Choose");
    hx += D::hintChip(d, hx, py1 - 54.0f, "A", "Watch / stop");
    D::hintChip(d, hx, py1 - 54.0f, "B", "Close");
}

} // namespace ui
