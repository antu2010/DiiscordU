// Settings > Home LED: the page itself (a switch and an animation per kind of event) and the editor for the "Custom" animation: a
// list of on / off steps with a length each, played live on the real Home button LED while it is edited.
//
// Controls: up / down choose a step, left / right change its length (ZL / ZR: bigger jumps), A flips it on / off, X adds a step after it,
// Y deletes it, B or + is done. Touch: tap a step, its on/off pill, the - and + buttons, or the buttons at the bottom.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app_ui.h"
#include "dsn.h"
#include "layout.h"
#include "settings_model.h"
#include "../platform/input_map.h"

namespace ui {

using namespace layout;
namespace D = dsn;

namespace {
ImDrawList* dl() { return ImGui::GetBackgroundDrawList(); }
float textTop(float size, float cy) { return cy - size * 0.5f - 1.0f; }
const int kVisibleRows = 7;
} // namespace

std::vector<SettingsItem> AppUi::ledPageItems() {
    const Prefs p = host_.prefs();
    ledLabels_.assign({"Light it for messages", std::string("Message animation: ") + led::presetName(p.ledMessagePreset),
                       "Animate it when a call rings", std::string("Call animation: ") + led::presetName(p.ledCallPreset),
                       "Make a custom animation...", "Try the message animation", "Try the call animation"});
    ledHints_.assign({"The GamePad's Home button glows until you press something (or a minute passes)", "Press A to change it",
                      "Plays while a call rings and you have not answered", "Press A to change it",
                      "Draw your own on / off pattern: the \"Custom\" animation", "Plays it on the Home button now", "Plays it on the Home button now"});
    std::vector<SettingsItem> v;
    auto add = [&](int idx, int id, SettingsItemKind kind) {
        SettingsItem it{kind, id, ledLabels_[(size_t)idx].c_str(), ledHints_[(size_t)idx].c_str()};
        v.push_back(it);
    };
    add(0, SID_LedMessage, SI_Toggle);
    add(1, SID_LedMessagePreset, SI_Button);
    add(2, SID_LedCall, SI_Toggle);
    add(3, SID_LedCallPreset, SI_Button);
    add(4, SID_LedEdit, SI_Button);
    add(5, SID_LedTestMessage, SI_Button);
    add(6, SID_LedTestCall, SI_Button);
    return v;
}

void AppUi::openLedEditor() {
    ledDraft_ = host_.prefs().ledCustom;
    if (ledDraft_.steps.empty()) ledDraft_.steps = {{true, 500}, {false, 500}};
    ledDraft_ = led::clamped(ledDraft_);
    ledSel_ = 0;
    ledEditOpen_ = true;
    host_.ledPreview(ledDraft_);
}

void AppUi::ledCommit() {
    ledDraft_ = led::clamped(ledDraft_);
    Prefs p = host_.prefs();
    p.ledCustom = ledDraft_;
    host_.setPrefs(p);
    host_.ledPreview(ledDraft_);
}

void AppUi::ledEdit(int op, int row, int arg) {
    const int n = (int)ledDraft_.steps.size();
    if (op == 5) { ledEditOpen_ = false; return; }
    if (n == 0) return;
    row = std::max(0, std::min(n - 1, row));
    switch (op) {
    case 0: ledSel_ = row; return;
    case 1: ledSel_ = row; ledDraft_.steps[(size_t)row].on = !ledDraft_.steps[(size_t)row].on; break;
    case 2: {
        ledSel_ = row;
        int& ms = ledDraft_.steps[(size_t)row].ms;
        ms = std::max(led::kMinMs, std::min(led::kMaxMs, ms + arg * led::kStepMs));
        break;
    }
    case 3:
        if (n >= led::kMaxSteps) { toast_ = "That is the most steps an animation can have"; toastLeft_ = 2.5f; return; }
        ledDraft_.steps.insert(ledDraft_.steps.begin() + row + 1, led::Step{!ledDraft_.steps[(size_t)row].on, 300});
        ledSel_ = row + 1;
        break;
    case 4:
        if (n <= 1) { toast_ = "An animation needs at least one step"; toastLeft_ = 2.5f; return; }
        ledDraft_.steps.erase(ledDraft_.steps.begin() + row);
        ledSel_ = std::min(row, n - 2);
        break;
    default: return;
    }
    ledCommit();
}

void AppUi::updateLedEditor(const input::State& in, float dt) {
    (void)dt;
    const uint32_t t = in.trigger;
    const uint32_t kUp = pad::UP | pad::STICK_L_UP, kDown = pad::DOWN | pad::STICK_L_DOWN, kLeft = pad::LEFT | pad::STICK_L_LEFT, kRight = pad::RIGHT | pad::STICK_L_RIGHT;
    if (t & (pad::B | pad::PLUS)) { ledEdit(5, 0, 0); return; }
    const int n = (int)ledDraft_.steps.size();
    if (t & kUp) ledSel_ = std::max(0, ledSel_ - 1);
    if (t & kDown) ledSel_ = std::min(n - 1, ledSel_ + 1);
    if (t & kLeft) ledEdit(2, ledSel_, -1);
    if (t & kRight) ledEdit(2, ledSel_, +1);
    if (t & pad::ZL) ledEdit(2, ledSel_, -5);
    if (t & pad::ZR) ledEdit(2, ledSel_, +5);
    if (t & pad::A) ledEdit(1, ledSel_, 0);
    if (t & pad::X) ledEdit(3, ledSel_, 0);
    if (t & pad::Y) ledEdit(4, ledSel_, 0);
}

void AppUi::drawLedEditor() {
    ImDrawList* d = dl();
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), D::c().scrim);
    hit(0, 0, W, H, HitNone);
    const float px0 = 200.0f, px1 = W - 200.0f, py0 = 50.0f, py1 = H - 50.0f;
    D::roundRect(d, px0, py0, px1, py1, 34.0f, D::c().surfaceContainer);
    D::text(d, D::L, px0 + 36.0f, py0 + 26.0f, D::c().onSurface, "Custom animation", 0.0f, true);

    // the live dot: what the LED is doing right now
    const long long tMs = (long long)(runTime_ * 1000.0f);
    const bool lit = led::stateAt(ledDraft_, tMs);
    d->AddCircleFilled(ImVec2(px1 - 60.0f, py0 + 46.0f), 18.0f, lit ? D::c().primary : D::c().surfaceHighest, 24);

    // the timeline: every step as a block as wide as it is long
    const float bx0 = px0 + 36.0f, bx1 = px1 - 36.0f, by0 = py0 + 92.0f, by1 = by0 + 36.0f;
    D::roundRect(d, bx0, by0, bx1, by1, 12.0f, D::c().surfaceHighest);
    const int total = std::max(1, led::totalMs(ledDraft_));
    float x = bx0;
    for (size_t i = 0; i < ledDraft_.steps.size(); i++) {
        const led::Step& s = ledDraft_.steps[i];
        const float w = (bx1 - bx0) * (float)s.ms / (float)total;
        if (s.on) d->AddRectFilled(ImVec2(x + 1.0f, by0 + 3.0f), ImVec2(x + w - 1.0f, by1 - 3.0f), D::c().primary, 6.0f);
        if ((int)i == ledSel_) d->AddRect(ImVec2(x, by0), ImVec2(x + w, by1), D::c().onSurface, 8.0f, 0, 3.0f);
        x += w;
    }
    char tot[48];
    snprintf(tot, sizeof tot, "%d steps, %.2f s, repeats", (int)ledDraft_.steps.size(), (double)total / 1000.0);
    D::text(d, D::XS, bx0, by1 + 8.0f, D::c().onSurfaceVariant, tot);

    // the steps (a window of them around the selected one)
    const int n = (int)ledDraft_.steps.size();
    const int first = std::max(0, std::min(n - kVisibleRows, ledSel_ - kVisibleRows / 2));
    const float ry0 = by1 + 44.0f, rh = 54.0f;
    for (int k = 0; k < kVisibleRows && first + k < n; k++) {
        const int i = first + k;
        const led::Step& s = ledDraft_.steps[(size_t)i];
        const float y0 = ry0 + (float)k * (rh + 6.0f), y1 = y0 + rh;
        const bool sel = i == ledSel_;
        D::roundRect(d, bx0, y0, bx1, y1, 18.0f, sel ? D::c().secondaryContainer : D::c().surface);
        hit(bx0, y0, bx1, y1, HitLedRow, i);
        const float cy = (y0 + y1) * 0.5f;
        D::text(d, D::S, bx0 + 24.0f, textTop(D::S, cy), D::c().onSurface, "Step " + std::to_string(i + 1), 0.0f, true);
        // on / off pill
        const float qx0 = bx0 + 190.0f, qx1 = qx0 + 110.0f;
        D::roundRect(d, qx0, y0 + 8.0f, qx1, y1 - 8.0f, 18.0f, s.on ? D::c().primary : D::c().surfaceHighest);
        D::textCentered(d, D::S, (qx0 + qx1) * 0.5f, textTop(D::S, cy), s.on ? D::c().onPrimary : D::c().onSurfaceVariant, s.on ? "ON" : "OFF");
        hit(qx0, y0, qx1, y1, HitLedToggle, i);
        // - length +
        const float mx0 = bx1 - 380.0f;
        D::roundRect(d, mx0, y0 + 8.0f, mx0 + 64.0f, y1 - 8.0f, 18.0f, D::c().surfaceHighest);
        D::textCentered(d, D::M, mx0 + 32.0f, textTop(D::M, cy), D::c().onSurface, "-");
        hit(mx0, y0, mx0 + 64.0f, y1, HitLedAdj, i, "-");
        char ms[24];
        snprintf(ms, sizeof ms, "%d ms", s.ms);
        D::textCentered(d, D::S, mx0 + 64.0f + 96.0f, textTop(D::S, cy), D::c().onSurface, ms);
        const float nx0 = mx0 + 64.0f + 192.0f;
        D::roundRect(d, nx0, y0 + 8.0f, nx0 + 64.0f, y1 - 8.0f, 18.0f, D::c().surfaceHighest);
        D::textCentered(d, D::M, nx0 + 32.0f, textTop(D::M, cy), D::c().onSurface, "+");
        hit(nx0, y0, nx0 + 64.0f, y1, HitLedAdj, i, "+");
    }

    // buttons
    const float yb0 = py1 - 142.0f, yb1 = yb0 + 52.0f;
    auto button = [&](float x0, float x1, const char* label, int kind, ImU32 bg, ImU32 ink) {
        D::roundRect(d, x0, yb0, x1, yb1, 20.0f, bg);
        D::textCentered(d, D::S, (x0 + x1) * 0.5f, textTop(D::S, (yb0 + yb1) * 0.5f), ink, label);
        hit(x0, yb0, x1, yb1, kind);
    };
    button(bx0, bx0 + 200.0f, "Add step", HitLedAdd, D::c().secondaryContainer, D::c().onSecondaryContainer);
    button(bx0 + 220.0f, bx0 + 440.0f, "Delete step", HitLedDel, D::c().secondaryContainer, D::c().onSecondaryContainer);
    button(bx1 - 200.0f, bx1, "Done", HitLedDone, D::c().primary, D::c().onPrimary);

    float hx = bx0;
    const float hy = py1 - 66.0f;
    hx += D::hintChip(d, hx, hy, "\xE2\x86\x95", "Step");
    hx += D::hintChip(d, hx, hy, "\xE2\x86\x94", "Length");
    hx += D::hintChip(d, hx, hy, "A", "On / off");
    hx += D::hintChip(d, hx, hy, "X", "Add");
    hx += D::hintChip(d, hx, hy, "Y", "Delete");
    D::hintChip(d, hx, hy, "B", "Done");
}

} // namespace ui
