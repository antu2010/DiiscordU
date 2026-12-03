// Attaching a picture to a message: the "+" button next to the message box opens a small menu with two sources.
//   Screenshot    the pictures the Aroma screenshot plugin saved in sd:/wiiu/screenshots, newest first, as a grid of thumbnails
//   Camera photo  one picture from the GamePad's camera (taken in the background, shown for a look before it is sent)
// Both end in a preview: A sends it (with the caption, X to type one, and the reply that was open), B goes back.
#include <algorithm>

#include "app_ui.h"
#include "dsn.h"
#include "layout.h"
#include "../platform/input_map.h"

namespace ui {

using namespace layout;
namespace D = dsn;

namespace {
ImDrawList* dl() { return ImGui::GetBackgroundDrawList(); }
const uint32_t kUp = pad::UP | pad::STICK_L_UP, kDown = pad::DOWN | pad::STICK_L_DOWN;
const uint32_t kLeft = pad::LEFT | pad::STICK_L_LEFT, kRight = pad::RIGHT | pad::STICK_L_RIGHT;
constexpr int kCols = 4, kRows = 3;
} // namespace

std::string AppUi::pictureUrl(const std::string& path) { return "file:" + path; }

void AppUi::openAttach() {
    if (openChannelId_.empty()) { toast_ = "Open a channel first"; toastLeft_ = 3.0f; return; }
    attachShots_ = host_.screenshots();
    attachMode_ = AttachMode::Menu;
    attachSel_ = 0;
    attachScroll_ = 0;
    attachCaption_.clear();
    attachPath_.clear();
}

void AppUi::closeAttach() {
    if (attachMode_ == AttachMode::Camera || attachIsPhoto_) host_.discardPhoto();
    attachMode_ = AttachMode::None;
    attachIsPhoto_ = false;
    attachPath_.clear();
    attachCaption_.clear();
}

void AppUi::attachPick(int index) {
    if (index < 0 || index >= (int)attachShots_.size()) return;
    attachSel_ = index;
    attachPath_ = attachShots_[(size_t)index].path;
    attachIsPhoto_ = false;
    attachMode_ = AttachMode::Preview;
}

void AppUi::attachStartCamera() {
    attachMode_ = AttachMode::Camera;
    host_.takePhoto();
}

void AppUi::attachActivateMenu(int row) {
    if (row == 0) {
        if (attachShots_.empty()) { toast_ = "No screenshots in sd:/wiiu/screenshots yet (JPEG or PNG)"; toastLeft_ = 4.0f; return; }
        attachMode_ = AttachMode::Shots;
        attachSel_ = 0;
        attachScroll_ = 0;
    } else if (row == 1) {
        if (!host_.photoAvailable()) { toast_ = "The camera is not available"; toastLeft_ = 3.0f; return; }
        attachStartCamera();
    }
}

void AppUi::attachSend() {
    if (attachPath_.empty()) return;
    host_.sendPicture(openChannelId_, attachPath_, attachCaption_, replyToId_);
    replyToId_.clear();
    scroll_ = 0.0f;
    selectedMsgId_.clear();
    toast_ = "Sending the picture...";
    toastLeft_ = 3.0f;
    attachIsPhoto_ = false;     // the app deletes the photo file once it is sent; do not discard it from here
    attachMode_ = AttachMode::None;
    attachPath_.clear();
    attachCaption_.clear();
}

void AppUi::attachCaptionEdit() {
    std::string text;
    if (host_.prompt(u"Caption (optional)", attachCaption_, false, text)) attachCaption_ = text.substr(0, 1500);
}

void AppUi::updateAttach(const input::State& in, float /*dt*/) {
    const uint32_t t = in.trigger;
    switch (attachMode_) {
    case AttachMode::Menu:
        if (t & pad::B) { closeAttach(); return; }
        if (t & kUp) attachSel_ = std::max(0, attachSel_ - 1);
        if (t & kDown) attachSel_ = std::min(1, attachSel_ + 1);
        if (t & pad::A) attachActivateMenu(attachSel_);
        break;
    case AttachMode::Shots: {
        const int n = (int)attachShots_.size();
        if (t & pad::B) { attachMode_ = AttachMode::Menu; attachSel_ = 0; return; }
        if (n == 0) return;
        if (t & kLeft) attachSel_ = std::max(0, attachSel_ - 1);
        if (t & kRight) attachSel_ = std::min(n - 1, attachSel_ + 1);
        if (t & kUp) attachSel_ = std::max(0, attachSel_ - kCols);
        if (t & kDown) attachSel_ = std::min(n - 1, attachSel_ + kCols);
        const int row = attachSel_ / kCols;
        if (row < attachScroll_) attachScroll_ = row;
        if (row >= attachScroll_ + kRows) attachScroll_ = row - kRows + 1;
        if (t & pad::A) attachPick(attachSel_);
        break;
    }
    case AttachMode::Camera: {
        const PhotoInfo p = host_.photo();
        if (t & pad::B) { closeAttach(); return; }
        if (p.state == PhotoState::Ready) { attachPath_ = p.path; attachIsPhoto_ = true; attachMode_ = AttachMode::Preview; }
        else if (p.state == PhotoState::Failed && (t & pad::A)) attachStartCamera();   // try again
        break;
    }
    case AttachMode::Preview:
        if (t & pad::B) {
            if (attachIsPhoto_) { host_.discardPhoto(); attachIsPhoto_ = false; attachMode_ = AttachMode::Menu; attachSel_ = 1; }
            else attachMode_ = AttachMode::Shots;
            return;
        }
        if (t & pad::A) { attachSend(); return; }
        if (t & pad::X) attachCaptionEdit();
        if ((t & pad::Y) && attachIsPhoto_) { attachStartCamera(); attachIsPhoto_ = false; attachPath_.clear(); }   // retake
        break;
    case AttachMode::None: break;
    }
}

void AppUi::drawAttach() {
    ImDrawList* d = dl();
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), IM_COL32(0, 0, 0, 242));
    hit(0, 0, W, H, HitNone);   // swallow taps behind the sheet

    auto title = [&](const char* s) { D::text(d, D::M, 48.0f, 34.0f, D::c().onSurface, s, 0.0f, true); };
    auto closeBtn = [&]() {
        D::icon(d, D::Icon::Close, W - 52.0f, 46.0f, 26.0f, D::c().onSurfaceVariant);
        hit(W - 90.0f, 8.0f, W - 8.0f, 84.0f, HitAttachBack);
    };

    switch (attachMode_) {
    case AttachMode::Menu: {
        title("Add a picture");
        closeBtn();
        const float x0 = W * 0.5f - 300.0f, x1 = W * 0.5f + 300.0f;
        const bool canShots = !attachShots_.empty(), canCam = host_.photoAvailable();
        const char* names[2] = {"Screenshot", "Camera photo"};
        std::string subs[2] = {canShots ? std::to_string(attachShots_.size()) + (attachShots_.size() >= 60 ? "+" : "") + " in sd:/wiiu/screenshots (newest first)" : "Nothing in sd:/wiiu/screenshots yet",
                               canCam ? "Take a picture with the GamePad camera" : "The camera is not available"};
        for (int i = 0; i < 2; i++) {
            const float y0 = 200.0f + (float)i * 130.0f, y1 = y0 + 108.0f, cy = (y0 + y1) * 0.5f;
            const bool ok = i == 0 ? canShots : canCam, focus = attachSel_ == i;
            D::roundRect(d, x0, y0, x1, y1, 28.0f, D::c().surfaceContainer);
            if (focus) D::roundRectOutline(d, x0, y0, x1, y1, 28.0f, D::c().primary, 3.0f);
            D::icon(d, i == 0 ? D::Icon::Image : D::Icon::Video, x0 + 60.0f, cy, 34.0f, ok ? D::c().primary : D::c().outline);
            D::text(d, D::M, x0 + 112.0f, y0 + 22.0f, ok ? D::c().onSurface : D::c().onSurfaceVariant, names[i], 0.0f, true);
            D::text(d, D::XS, x0 + 112.0f, y0 + 62.0f, D::c().onSurfaceVariant, D::fit(D::XS, subs[i], x1 - x0 - 140.0f));
            hit(x0, y0, x1, y1, HitAttachRow, i);
        }
        float hx = 40.0f;
        hx += D::hintChip(d, hx, H - 56.0f, "A", "Choose");
        D::hintChip(d, hx, H - 56.0f, "B", "Cancel");
        break;
    }
    case AttachMode::Shots: {
        title("Pick a screenshot");
        closeBtn();
        const float gx = 48.0f, gy = 110.0f, gap = 16.0f;
        const float cw = (W - 2.0f * gx - (kCols - 1) * gap) / kCols, ch = cw * 9.0f / 16.0f;
        for (int r = 0; r < kRows; r++) {
            for (int c = 0; c < kCols; c++) {
                const int idx = (attachScroll_ + r) * kCols + c;
                if (idx >= (int)attachShots_.size()) break;
                const float x = gx + (float)c * (cw + gap), y = gy + (float)r * (ch + gap);
                const std::string url = pictureUrl(attachShots_[(size_t)idx].path);
                D::roundRect(d, x, y, x + cw, y + ch, 14.0f, D::c().surfaceContainer);
                drawPicture(d, x, y, cw, ch, url, 14.0f, "");
                if (idx == attachSel_) D::roundRectOutline(d, x - 3.0f, y - 3.0f, x + cw + 3.0f, y + ch + 3.0f, 16.0f, D::c().primary, 4.0f);
                hit(x, y, x + cw, y + ch, HitAttachShot, idx);
            }
        }
        if (!attachShots_.empty() && attachSel_ < (int)attachShots_.size()) {
            const util::ShotInfo& s = attachShots_[(size_t)attachSel_];
            D::text(d, D::XS, 48.0f, H - 96.0f, D::c().onSurfaceVariant,
                    D::fit(D::XS, s.name + "   " + std::to_string(s.size / 1024) + " KB   (" + std::to_string(attachSel_ + 1) + " / " + std::to_string(attachShots_.size()) + ")", W - 96.0f));
        }
        float hx = 40.0f;
        hx += D::hintChip(d, hx, H - 56.0f, "D-pad", "Select");
        hx += D::hintChip(d, hx, H - 56.0f, "A", "Preview");
        D::hintChip(d, hx, H - 56.0f, "B", "Back");
        break;
    }
    case AttachMode::Camera: {
        title("Camera photo");
        closeBtn();
        const PhotoInfo p = host_.photo();
        if (p.state == PhotoState::Failed) {
            D::icon(d, D::Icon::Alert, W * 0.5f, H * 0.5f - 30.0f, 72.0f, D::c().error);
            D::textCentered(d, D::M, W * 0.5f, H * 0.5f + 40.0f, D::c().onSurface, p.error.empty() ? "The camera did not work" : p.error);
            float hx = 40.0f;
            hx += D::hintChip(d, hx, H - 56.0f, "A", "Try again");
            D::hintChip(d, hx, H - 56.0f, "B", "Back");
        } else {
            D::loader(d, W * 0.5f, H * 0.5f - 20.0f, 44.0f, D::c().primary);
            D::textCentered(d, D::M, W * 0.5f, H * 0.5f + 50.0f, D::c().onSurfaceVariant, "Hold still...");
            D::hintChip(d, 40.0f, H - 56.0f, "B", "Cancel");
        }
        break;
    }
    case AttachMode::Preview: {
        title(attachIsPhoto_ ? "Send this photo?" : "Send this screenshot?");
        closeBtn();
        const float bh = H - 250.0f, bw = attachIsPhoto_ ? bh * 4.0f / 3.0f : std::min(W - 120.0f, bh * 16.0f / 9.0f);
        const float x0 = W * 0.5f - bw * 0.5f, y0 = 100.0f;
        D::roundRect(d, x0, y0, x0 + bw, y0 + bh, 18.0f, D::c().surfaceContainer);
        const std::string url = pictureUrl(attachPath_);
        drawPicture(d, x0, y0, bw, bh, url, 18.0f, "");
        if (!attachCaption_.empty()) D::textCentered(d, D::S, W * 0.5f, y0 + bh + 34.0f, D::c().onSurface, D::fit(D::S, attachCaption_, W - 140.0f));
        float hx = 40.0f;
        hx += D::hintChip(d, hx, H - 56.0f, "A", "Send");
        hx += D::hintChip(d, hx, H - 56.0f, "X", attachCaption_.empty() ? "Add a caption" : "Change caption");
        if (attachIsPhoto_) hx += D::hintChip(d, hx, H - 56.0f, "Y", "Retake");
        D::hintChip(d, hx, H - 56.0f, "B", "Back");
        hit(W - 260.0f, H - 84.0f, W - 40.0f, H - 28.0f, HitAttachSend);
        D::roundRect(d, W - 260.0f, H - 84.0f, W - 40.0f, H - 28.0f, 28.0f, D::c().primary);
        D::textCentered(d, D::S, W - 150.0f, H - 56.0f, D::c().onPrimary, "Send");
        break;
    }
    case AttachMode::None: break;
    }
}

} // namespace ui
