#include "../util/version.h"
#include "app_ui.h"
#include "settings_model.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "../platform/input_map.h"
#include "dsn.h"
#include "markdown.h"
#include "layout.h"
#include "../auth/qr_code.h"
#include "../discord/cdn.h"
#include "../discord/emoji_data.h"
#include "../util/log.h"

namespace ui {

using namespace layout;
namespace D = dsn;

namespace {

ImDrawList* dl() { return ImGui::GetBackgroundDrawList(); }

const uint32_t kUp = pad::UP | pad::STICK_L_UP, kDown = pad::DOWN | pad::STICK_L_DOWN;
const uint32_t kLeft = pad::LEFT | pad::STICK_L_LEFT, kRight = pad::RIGHT | pad::STICK_L_RIGHT;

std::string statusText(const ConnInfo& c) {
    switch (c.kind) {
    case ConnInfo::Online: return "Online";
    case ConnInfo::Connecting: return "Connecting";
    case ConnInfo::Reconnecting: return "Reconnecting";
    case ConnInfo::Failed: return "Offline";
    default: return "Signed out";
    }
}

} // namespace

// ====================================================================================================================
// picture / embed metrics: used by BOTH the layout pass and the drawing pass, so they cannot disagree
// ====================================================================================================================

namespace {

struct Fit { float w, h; };
// Scales (w, h) down to fit the box (never up). A picture of unknown size gets a 16:9 placeholder.
Fit fitInto(float w, float h, float maxW, float maxH) {
    if (w <= 0 || h <= 0) { w = 320; h = 180; }
    const float s = std::min(1.0f, std::min(maxW / w, maxH / h));
    return {std::max(24.0f, w * s), std::max(24.0f, h * s)};
}

const float kImgMaxW = 520.0f, kImgMaxH = 300.0f;    // attachment pictures
const int kViewerMaxPx = 1024;                       // what the viewer asks for: the picture cache keeps 1024 px as it is, anything bigger is halved
const float kViewerZoomTap = 2.5f;
const float kEmbedMaxW = 560.0f, kEmbedPad = 16.0f, kThumb = 84.0f;

struct EmbedBox {
    bool bare = false;                 // just the picture (a GIF or an image link), no card
    float w = 0, h = 0;                // the whole thing
    float textW = 0;
    float providerH = 0, authorH = 0, titleH = 0, descH = 0, fieldsH = 0, footerH = 0;
    bool hasImage = false, hasThumb = false;
    Fit image{0, 0}, thumb{0, 0};
    std::string pictureUrl;            // already resized for the media proxy
};

float lineHeight(float size) { return D::textSize(size, "Ag").y; }

EmbedBox measureEmbed(const discord::Embed& e, float maxWidth) {
    EmbedBox b;
    const discord::EmbedMedia& pic = e.picture();
    if (e.isBareMedia() && pic.valid()) {
        b.bare = true;
        const Fit f = fitInto((float)pic.width, (float)pic.height, std::min(maxWidth, 480.0f), 280.0f);
        b.w = f.w;
        b.h = f.h;
        b.image = f;
        b.hasImage = true;
        b.pictureUrl = discord::cdn::resized(pic.source(), (int)f.w, (int)f.h);
        return b;
    }
    b.w = std::min(maxWidth, kEmbedMaxW);
    const float inner = b.w - kEmbedPad * 2 - 6.0f;
    b.hasImage = e.image.valid();
    b.hasThumb = !b.hasImage && e.thumbnail.valid();
    if (b.hasThumb) b.thumb = fitInto((float)e.thumbnail.width, (float)e.thumbnail.height, kThumb, kThumb);
    b.textW = inner - (b.hasThumb ? kThumb + 14.0f : 0.0f);
    float h = 14.0f;
    if (!e.providerName.empty()) { b.providerH = lineHeight(D::XS) + 4.0f; h += b.providerH; }
    if (!e.authorName.empty()) { b.authorH = lineHeight(D::S) + 6.0f; h += b.authorH; }
    if (!e.title.empty()) { b.titleH = D::wrappedHeight(D::M, e.title, b.textW) + 6.0f; h += b.titleH; }
    if (!e.description.empty()) {
        b.descH = std::min(D::richHeight(D::S, e.description, b.textW), lineHeight(D::S) * 8.0f) + 8.0f;
        h += b.descH;
    }
    for (size_t i = 0; i < e.fields.size() && i < 6; i++)
        b.fieldsH += lineHeight(D::XS) + 2.0f + std::min(D::wrappedHeight(D::S, e.fields[i].value, inner), lineHeight(D::S) * 4.0f) + 8.0f;
    h += b.fieldsH;
    if (b.hasImage) {
        b.image = fitInto((float)e.image.width, (float)e.image.height, inner, 280.0f);
        h += b.image.h + 10.0f;
    }
    if (!e.footerText.empty()) { b.footerH = lineHeight(D::XS) + 8.0f; h += b.footerH; }
    h += 8.0f;
    if (b.hasThumb) h = std::max(h, 14.0f + b.thumb.h + 14.0f);
    b.h = h;
    const discord::EmbedMedia& src = b.hasImage ? e.image : e.thumbnail;
    if (src.valid()) {
        const Fit f = b.hasImage ? b.image : b.thumb;
        b.pictureUrl = discord::cdn::resized(src.source(), (int)f.w, (int)f.h);
    }
    return b;
}

// A message that is nothing but the link of a GIF / image embed: Discord hides the link and shows the picture alone.
bool onlyTheEmbedLink(const discord::Message& m) {
    if (m.embeds.empty() || !m.embeds[0].isBareMedia() || m.embeds[0].url.empty()) return false;
    size_t a = 0, b = m.content.size();
    while (a < b && isspace((unsigned char)m.content[a])) a++;
    while (b > a && isspace((unsigned char)m.content[b - 1])) b--;
    return m.content.compare(a, b - a, m.embeds[0].url) == 0 && b - a == m.embeds[0].url.size();
}

} // namespace

AppUi::AppUi(Host& host) : host_(host) {
    // Where the message list sits on each display. The GamePad's is the chat area of the desktop layout; the TV's has room for cards.
    viewDrc_.x0 = D_MSG_X0; viewDrc_.x1 = D_MSG_X1; viewDrc_.y0 = D_MSG_Y0; viewDrc_.y1 = D_MSG_Y1;
    viewDrc_.avX = D_MSG_X0 + 28.0f; viewDrc_.textX = D_MSG_X0 + 64.0f; viewDrc_.textW = D_MSG_X1 - 26.0f - viewDrc_.textX;
    viewDrc_.cy0 = D_COMP_Y0; viewDrc_.cy1 = D_COMP_Y1;
    viewTv_.cards = true;
    viewTv_.x0 = T_MSG_X0; viewTv_.x1 = T_MSG_X1; viewTv_.y0 = T_MSG_Y0; viewTv_.y1 = T_MSG_Y1;
    viewTv_.avX = T_MSG_X0 + 50.0f; viewTv_.textX = T_MSG_X0 + 96.0f; viewTv_.textW = T_MSG_X1 - 40.0f - viewTv_.textX;
    // Emoji in any text (messages, names, reactions, the picker) are pictures: the font has no colour emoji, so a glyph would be
    // the replacement mark. The picture goes through the same image cache as avatars; 0 until it has arrived.
    D::setEmojiProvider([this](const std::string& emoji) -> uint64_t {
        auto it = emojiUrls_.find(emoji);
        if (it == emojiUrls_.end()) {
            discord::Emoji e;
            e.name = emoji;
            it = emojiUrls_.emplace(emoji, discord::cdn::emojiUrl(e, 72)).first;
        }
        return it->second.empty() ? 0 : host_.image(it->second);
    });
}

AppUi::~AppUi() { D::setEmojiProvider(nullptr); }

// ====================================================================================================================
// input
// ====================================================================================================================

int AppUi::nav(const input::State& in, uint32_t bit, float dt, int slot) {
    if (in.trigger & bit) { holdTime_[slot] = 0.0f; return 1; }
    if (!(in.hold & bit)) { holdTime_[slot] = 0.0f; return 0; }
    const float prev = holdTime_[slot];
    holdTime_[slot] += dt;
    const float delay = 0.35f, step = 0.09f;
    if (holdTime_[slot] < delay) return 0;
    if (prev < delay) return 1;
    return (int)((holdTime_[slot] - delay) / step) > (int)((prev - delay) / step) ? 1 : 0;
}


void AppUi::updateLogin(const input::State& in) {
    const bool busy = host_.loginBusy();
    const bool mfa = host_.loginNeedsMfa();
    if (busy) {
        if (in.trigger & pad::B) host_.cancelLogin();
        return;
    }
    if (!riskAccepted_) {   // nothing but X gets past the warning (so mashing A cannot), B still goes back to a saved account
        if (in.trigger & pad::X) riskAccepted_ = true;
        else if ((in.trigger & pad::B) && !host_.accounts().empty()) host_.switchAccount(-1);
        return;
    }
    if (in.trigger & kUp) loginSel_ = std::max(0, loginSel_ - 1);
    if (in.trigger & kDown) loginSel_ = std::min(mfa ? 1 : 2, loginSel_ + 1);
    if (!(in.trigger & pad::A)) {
        if ((in.trigger & pad::B) && mfa) host_.cancelLogin();
        else if ((in.trigger & pad::B) && !host_.accounts().empty()) host_.switchAccount(-1);   // after "Add account": back to a saved one
        return;
    }
    std::string a, b;
    if (mfa) {
        if (loginSel_ == 0) {
            if (host_.prompt(u"6-digit code", "", false, a)) host_.submitMfa(a);
        } else {
            host_.cancelLogin();
        }
    } else if (loginSel_ == 0) {
        host_.startQr();
    } else if (loginSel_ == 1) {
        if (host_.prompt(u"Discord token", "", true, a)) host_.loginWithToken(a);
    } else {
        if (host_.prompt(u"Email or phone number", "", false, a) && host_.prompt(u"Password", "", true, b)) host_.loginWithPassword(a, b);
    }
}


void AppUi::selectRail(int index) {
    rail_ = index;
    chan_ = 0;
    sideScroll_ = 0.0f;
    sideEnsure_ = true;
}

std::vector<discord::ChannelRow> AppUi::currentRows() const {
    std::vector<discord::ChannelRow> rows;
    const discord::State& st = host_.state();
    if (rail_ == 0) {
        for (const discord::Channel& c : st.dms()) rows.push_back({false, &c});
    } else if (rail_ - 1 < (int)st.guilds().size()) {
        rows = discord::State::channelRows(st.guilds()[(size_t)rail_ - 1], true);
    }
    return rows;
}

void AppUi::moveChannelSelection(int dir) {
    std::lock_guard<std::mutex> l(host_.state().mutex());
    int selectable = 0;
    for (const auto& r : currentRows()) if (!r.isCategory) selectable++;
    if (selectable == 0) { chan_ = 0; return; }
    chan_ = std::max(0, std::min(selectable - 1, chan_ + dir));
    sideEnsure_ = true;
}


void AppUi::compose() {
    if (openChannelId_.empty()) { toast_ = "Open a channel first"; toastLeft_ = 3.0f; return; }
    if (!editingMsgId_.empty()) { startEdit(editingMsgId_); editingMsgId_.clear(); return; }
    host_.sendTyping(openChannelId_); // the best "is typing" signal a blocking keyboard allows: fired when it opens
    std::string text;
    const std::u16string hint = replyToId_.empty() ? u"Message" : std::u16string(u"Reply to ") + std::u16string(replyAuthor_.begin(), replyAuthor_.end());
    if (!host_.prompt(hint.c_str(), "", false, text) || text.empty()) return;
    finishCompose(text);
}

void AppUi::finishCompose(const std::string& text) {
    if (plugins::Registry::isOn(host_.prefs().plugins, "markdown_preview") && md::hasMarkdown(text)) {
        previewText_ = text;
        overlay_ = Overlay::SendPreview;
        return;
    }
    host_.sendMessage(openChannelId_, text, replyToId_);
    replyToId_.clear();
    scroll_ = 0.0f;
    selectedMsgId_.clear();
}


void AppUi::updateMessagesTouch(const input::State& in, float dt) {
    if (!in.touched) {
        if (wasTouched_) {
            // release
            if (!touchLongPressed_) {
                const float dx = touchDragDx_;
                if (touchSwipeArmed_ && dx > 60.0f && !touchTargetId_.empty()) {
                    startReply(touchTargetId_);
                } else if (!touchDragging_) {
                    handleMessagesTap(touchStartX_, touchStartY_);
                }
            }
        }
        touchDragging_ = false;
        touchSwipeArmed_ = false;
        touchLongPressed_ = false;
        touchHoldTime_ = 0.0f;
        touchDragDx_ = 0.0f;
        return;
    }
    if (!wasTouched_) {
        touchStartX_ = in.touchX;
        touchStartY_ = in.touchY;
        touchLastY_ = in.touchY;
        touchDragging_ = false;
        touchSwipeArmed_ = false;
        touchLongPressed_ = false;
        touchHoldTime_ = 0.0f;
        touchDragDx_ = 0.0f;
        bool onPic = false;
        int picIdx = 0;
        touchTargetId_ = (in.touchY > mv_->y0 && in.touchY < messagesBottom()) ? messageAt(in.touchX, in.touchY, &onPic, &picIdx) : std::string();
        return;
    }

    const float dx = in.touchX - touchStartX_, dy = in.touchY - touchStartY_;
    if (!touchDragging_ && !touchSwipeArmed_) {
        if (std::fabs(dx) > 12.0f && std::fabs(dx) > std::fabs(dy)) touchSwipeArmed_ = true;
        else if (std::fabs(dy) > 12.0f) { touchDragging_ = true; selectedMsgId_.clear(); }
    }
    if (touchSwipeArmed_) {
        touchDragDx_ = std::max(0.0f, std::min(90.0f, dx)); // right only; the visual nudge drawMessageView reads
    } else if (touchDragging_) {
        const float step = in.touchY - touchLastY_;
        if (in.touchY > mv_->y0 && in.touchY < messagesBottom()) scroll_ += step;
    } else if (!touchTargetId_.empty()) {
        touchHoldTime_ += dt;
        if (touchHoldTime_ >= 0.45f && !touchLongPressed_) {
            touchLongPressed_ = true;
            // The finger that triggered this long press is still down, resting on the MESSAGE, not on any row of the
            // sheet that is about to appear. Without this, the very next frame (that same finger lifting) looks to
            // updateOverlay like a tap outside the sheet, and closes it before it was ever seen.
            suppressNextOverlayRelease_ = true;
            openActionSheet(touchTargetId_);
        }
    }
    touchLastY_ = in.touchY;
}


void AppUi::handleMessagesTap(float x, float y) {
    if (y <= mv_->y0 || y >= messagesBottom()) return;

    bool onPic = false, onReact = false;
    int picIdx = 0, reactIdx = 0;
    const std::string id = messageAt(x, y, &onPic, &picIdx, &onReact, &reactIdx);
    if (id.empty()) { selectedMsgId_.clear(); return; }
    if (onPic) { openViewerFor(id, picIdx); return; }
    if (onReact) {
        if (reactIdx < 0) { openEmojiPicker(id); return; }
        discord::Reaction hitReaction;
        bool found = false;
        {
            std::lock_guard<std::mutex> l(host_.state().mutex());
            if (const auto* msgs = host_.state().messages(openChannelId_))
                for (const discord::Message& m : *msgs)
                    if (m.id == id && reactIdx < (int)m.reactions.size()) { hitReaction = m.reactions[(size_t)reactIdx]; found = true; }
        }
        if (found) host_.react(openChannelId_, id, hitReaction.emoji, !hitReaction.me);
        return;
    }
    if (!lastTapMsgId_.empty() && lastTapMsgId_ == id && runTime_ - lastTapTime_ < 0.35f) {
        quickReact(id);
        lastTapMsgId_.clear();
    } else {
        selectedMsgId_ = id;
        lastTapMsgId_ = id;
        lastTapTime_ = runTime_;
    }
}

void AppUi::updateOverlay(const input::State& in, float dt) {
    const uint32_t t = in.trigger;
    bool tapped = false;
    float tapX = 0, tapY = 0;
    if (!in.touched && wasTouched_ && !touchDragging_) {
        if (suppressNextOverlayRelease_) suppressNextOverlayRelease_ = false;
        else { tapped = true; tapX = touchStartX_; tapY = touchStartY_; }
    }
    if (in.touched && !wasTouched_) { touchStartX_ = in.touchX; touchStartY_ = in.touchY; touchDragging_ = false; }
    else if (in.touched && (std::fabs(in.touchY - touchStartY_) > 14.0f || (overlay_ == Overlay::ImageViewer && std::fabs(in.touchX - touchStartX_) > 14.0f))) touchDragging_ = true;

    if (overlay_ == Overlay::SendPreview) {
        if (t & pad::B) { overlay_ = Overlay::None; previewText_.clear(); }
        else if (t & pad::A) { std::string txt; txt.swap(previewText_); overlay_ = Overlay::None; host_.sendMessage(openChannelId_, txt, replyToId_); replyToId_.clear(); scroll_ = 0.0f; selectedMsgId_.clear(); }
        else if (t & pad::X) {
            std::string txt;
            overlay_ = Overlay::None;
            if (host_.prompt(u"Message", previewText_, false, txt) && !txt.empty()) finishCompose(txt);
            else previewText_.clear();
        }
        return;
    }
    if (overlay_ == Overlay::ActionSheet) {
        const int rows = actionConfirmDelete_ ? 2 : actionSheetRowCount();
        if (t & kUp) actionSel_ = std::max(0, actionSel_ - 1);
        if (t & kDown) actionSel_ = std::min(rows - 1, actionSel_ + 1);
        if (t & pad::B) { overlay_ = Overlay::None; actionConfirmDelete_ = false; }
        if (t & pad::A) activateActionRow(actionSel_);
        if (tapped) {
            const int row = actionSheetRowAt(tapY);
            if (row < 0) overlay_ = Overlay::None;
            else { actionSel_ = row; activateActionRow(row); }
        }
    } else if (overlay_ == Overlay::EmojiPicker) {
        const auto emoji = pickerTab(pickerCat_, nullptr);
        const int cols = 8;
        const int rowsN = emoji.empty() ? 1 : (int)((emoji.size() + (size_t)cols - 1) / (size_t)cols);
        if (t & pad::L) { pickerCat_ = std::max(0, pickerCat_ - 1); pickerSel_ = 0; }
        if (t & pad::R) { pickerCat_ = std::min(pickerTabCount() - 1, pickerCat_ + 1); pickerSel_ = 0; }
        if (t & kLeft) pickerSel_ = std::max(0, pickerSel_ - 1);
        if (t & kRight) pickerSel_ = std::min((int)emoji.size() - 1, pickerSel_ + 1);
        if (t & kUp) pickerSel_ = std::max(0, pickerSel_ - cols);
        if (t & kDown) pickerSel_ = std::min((int)emoji.size() - 1, pickerSel_ + cols);
        (void)rowsN;
        if ((t & pad::A) && pickerSel_ >= 0 && pickerSel_ < (int)emoji.size()) pickEmoji(emoji[(size_t)pickerSel_]);
        if (t & pad::B) overlay_ = Overlay::None;
        if (tapped) {
            int tab = -1, cell = -1;
            emojiPickerHitTest(tapX, tapY, tab, cell);
            if (tab >= 0) { pickerCat_ = tab; pickerSel_ = 0; }
            else if (cell >= 0) {
                const auto e2 = pickerTab(pickerCat_, nullptr);
                if (cell < (int)e2.size()) pickEmoji(e2[(size_t)cell]);
            } else {
                overlay_ = Overlay::None;
            }
        }
    } else if (overlay_ == Overlay::ImageViewer) {
        const int n = (int)viewerUrls_.size();
        auto go = [&](int dir) {
            if (n == 0) return;
            viewerIndex_ = (viewerIndex_ + dir + n) % n;
            viewerZoom_ = 1.0f;
            viewerPanX_ = viewerPanY_ = 0.0f;
        };
        if (t & (pad::L | kLeft)) go(-1);
        if (t & (pad::R | kRight)) go(1);
        if (in.hold & pad::ZR) viewerZoom_ = std::min(4.0f, viewerZoom_ * (1.0f + dt * 1.6f));
        if (in.hold & pad::ZL) viewerZoom_ = std::max(1.0f, viewerZoom_ / (1.0f + dt * 1.6f));
        const bool zoomed = viewerZoom_ > 1.01f;
        if (zoomed) {
            const float v = 600.0f * dt;
            if (in.hold & pad::STICK_R_LEFT) viewerPanX_ += v;      // the picture follows the stick, like dragging it
            if (in.hold & pad::STICK_R_RIGHT) viewerPanX_ -= v;
            if (in.hold & pad::STICK_R_UP) viewerPanY_ += v;
            if (in.hold & pad::STICK_R_DOWN) viewerPanY_ -= v;
            if (in.touched && wasTouched_ && touchDragging_) {     // drag with a finger
                viewerPanX_ += in.touchX - viewerTouchX_;
                viewerPanY_ += in.touchY - viewerTouchY_;
            }
        } else {
            viewerPanX_ = viewerPanY_ = 0.0f;
            if (!in.touched && wasTouched_ && touchDragging_) {    // swipe to the next / previous picture
                const float dx = viewerTouchX_ - touchStartX_;
                if (dx < -70.0f) go(1);
                else if (dx > 70.0f) go(-1);
            }
        }
        if (in.touched) { viewerTouchX_ = in.touchX; viewerTouchY_ = in.touchY; }
        viewerClampPan();
        if (t & (pad::B | pad::A)) overlay_ = Overlay::None;
        if (tapped) {
            const float dx = tapX - (W - 56.0f), dy = tapY - 46.0f;
            float w = 0, h = 0;
            const bool onPicture = viewerFitSize(w, h) && std::fabs(tapX - (W * 0.5f + viewerPanX_)) <= w * 0.5f && std::fabs(tapY - (H * 0.5f + 20.0f + viewerPanY_)) <= h * 0.5f;
            if (dx * dx + dy * dy <= 40.0f * 40.0f) overlay_ = Overlay::None;       // the close button
            else if (onPicture) {                                                    // tap the picture: zoom in / back out
                viewerZoom_ = viewerZoom_ > 1.01f ? 1.0f : kViewerZoomTap;
                viewerPanX_ = viewerPanY_ = 0.0f;
            } else overlay_ = Overlay::None;                                         // tap beside it: close
        }
    }
}

// The picture's size on screen: fitted into the box with its own shape, times the zoom.
bool AppUi::viewerFitSize(float& w, float& h) const {
    if (viewerUrls_.empty() || viewerIndex_ < 0 || viewerIndex_ >= (int)viewerUrls_.size()) return false;
    int iw = 0, ih = 0;
    if (!const_cast<Host&>(host_).imageSize(viewerUrls_[(size_t)viewerIndex_], iw, ih) || iw <= 0 || ih <= 0) {
        w = viewerBoxW() * viewerZoom_;
        h = viewerBoxH() * viewerZoom_;
        return true;
    }
    const float s = std::min(viewerBoxW() / (float)iw, viewerBoxH() / (float)ih) * viewerZoom_;
    w = (float)iw * s;
    h = (float)ih * s;
    return true;
}

// The picture cannot be dragged off the screen: when it is larger than the box its edge stops at the box's edge.
void AppUi::viewerClampPan() {
    float w = 0, h = 0;
    if (!viewerFitSize(w, h)) { viewerPanX_ = viewerPanY_ = 0.0f; return; }
    const float mx = std::max(0.0f, (w - viewerBoxW()) * 0.5f), my = std::max(0.0f, (h - viewerBoxH()) * 0.5f);
    viewerPanX_ = std::max(-mx, std::min(mx, viewerPanX_));
    viewerPanY_ = std::max(-my, std::min(my, viewerPanY_));
}

// ---- action sheet: rows depend on the message, so input (which row is N) and drawing (what row N shows) share this ----

namespace { const float kActionRowH = 64.0f, kActionTop = 160.0f; }

int AppUi::actionSheetRowCount() const {
    std::lock_guard<std::mutex> l(host_.state().mutex());
    const auto* msgs = openChannelId_.empty() ? nullptr : host_.state().messages(openChannelId_);
    if (!msgs) return 0;
    for (const discord::Message& m : *msgs)
        if (m.id == actionMsgId_) {
            int n = 2; // Reply, React
            if (m.author.id == host_.state().me().id) n += 2; // Edit, Delete
            bool hasPic = false;
            for (const discord::Attachment& a : m.attachments) if (a.isImage()) hasPic = true;
            for (const discord::Embed& e : m.embeds) if (e.picture().valid()) hasPic = true;
            if (hasPic) n += 1;
            return n;
        }
    return 0;
}

AppUi::ActionRow AppUi::actionSheetRow(int index) const {
    std::lock_guard<std::mutex> l(host_.state().mutex());
    const auto* msgs = openChannelId_.empty() ? nullptr : host_.state().messages(openChannelId_);
    bool mine = false, hasPic = false;
    if (msgs)
        for (const discord::Message& m : *msgs)
            if (m.id == actionMsgId_) {
                mine = m.author.id == host_.state().me().id;
                for (const discord::Attachment& a : m.attachments) if (a.isImage()) hasPic = true;
                for (const discord::Embed& e : m.embeds) if (e.picture().valid()) hasPic = true;
            }
    std::vector<ActionRow> rows = {{ActionRow::Reply, "Reply"}, {ActionRow::React, "Add a reaction"}};
    if (hasPic) rows.push_back({ActionRow::ViewPicture, "View picture"});
    if (mine) { rows.push_back({ActionRow::Edit, "Edit"}); rows.push_back({ActionRow::Delete, "Delete"}); }
    if (index < 0 || index >= (int)rows.size()) return {ActionRow::Reply, ""};
    return rows[(size_t)index];
}

int AppUi::actionSheetRowAt(float y) const {
    const int n = actionConfirmDelete_ ? 2 : actionSheetRowCount();
    for (int i = 0; i < n; i++) {
        const float y0 = kActionTop + (float)i * kActionRowH, y1 = y0 + kActionRowH - 10.0f;
        if (y >= y0 && y < y1) return i;
    }
    return -1;
}

void AppUi::activateActionRow(int index) {
    if (actionConfirmDelete_) {
        overlay_ = Overlay::None;
        actionConfirmDelete_ = false;
        if (index == 0) host_.deleteMessage(openChannelId_, actionMsgId_);
        return;
    }
    const ActionRow row = actionSheetRow(index);
    switch (row.kind) {
    case ActionRow::Reply: startReply(actionMsgId_); overlay_ = Overlay::None; break;
    case ActionRow::React: openEmojiPicker(actionMsgId_); break;
    case ActionRow::Edit: overlay_ = Overlay::None; startEdit(actionMsgId_); break;
    case ActionRow::Delete: confirmDeleteOrAsk(actionMsgId_); actionSel_ = 0; break;
    case ActionRow::ViewPicture: {
        overlay_ = Overlay::None;
        collectViewerImages(openChannelId_);
        for (size_t i = 0; i < viewerSource_.size(); i++)
            if (viewerSource_[i].first == actionMsgId_) { viewerIndex_ = (int)i; viewerZoom_ = 1.0f; viewerPanX_ = viewerPanY_ = 0.0f; overlay_ = Overlay::ImageViewer; break; }
        break;
    }
    }
}

// ---- emoji picker hit testing: tabs along the top, an 8-column grid below; mirrors drawEmojiPicker's own layout ----

namespace { const float kPickerX0 = 240.0f, kPickerX1 = 1040.0f, kPickerTabY0 = 150.0f, kPickerTabY1 = 196.0f, kPickerGridY0 = 212.0f, kCellSize = 88.0f; const int kPickerCols = 8; }

void AppUi::emojiPickerHitTest(float x, float y, int& tab, int& cell) const {
    tab = -1;
    cell = -1;
    if (y >= kPickerTabY0 && y < kPickerTabY1) {
        const int n = pickerTabCount();
        const float tabW = (kPickerX1 - kPickerX0) / (float)std::max(1, n);
        const int idx = (int)((x - kPickerX0) / std::max(1.0f, tabW));
        if (idx >= 0 && idx < n) tab = idx;
        return;
    }
    if (y >= kPickerGridY0 && x >= kPickerX0 && x < kPickerX1) {
        const int col = (int)((x - kPickerX0) / kCellSize);
        const int row = (int)((y - kPickerGridY0) / kCellSize);
        if (col >= 0 && col < kPickerCols && row >= 0) {
            const int idx = row * kPickerCols + col;
            const auto emoji = pickerTab(pickerCat_, nullptr);
            if (idx >= 0 && idx < (int)emoji.size()) cell = idx;
        }
    }
}

// ====================================================================================================================
// message layout
// ====================================================================================================================

namespace {
std::string systemLabel(const discord::Message& m) {
    switch (m.type) {
    case 1: return "added someone to the group";
    case 2: return "removed someone from the group";
    case 6: return "pinned a message";
    case 7: return "joined the server";
    case 8: case 9: case 10: case 11: return "boosted the server";
    default: return "(system message)";
    }
}
const float kDateH = 46.0f, kAttachH = 42.0f, kChipH = 38.0f;
const float kReactChipH = 34.0f, kReactChipGap = 8.0f, kReactChipRowGap = 8.0f;

struct ChipLayout { float x, y, w; int reactionIdx; }; // x,y relative to the reactions block's own top-left; reactionIdx -1 = "add"

// Lays reaction chips left to right, wrapping at `width`; the trailing entry (reactionIdx -1) is the "add a reaction" chip.
// Pure and small, so both measuring (the height it will take) and drawing/hit-testing use the exact same numbers.
std::vector<ChipLayout> layoutReactions(const std::vector<discord::Reaction>& reactions, float width, float& outHeight) {
    std::vector<ChipLayout> out;
    float x = 0, y = 0;
    auto place = [&](float w, int idx) {
        if (x > 0 && x + w > width) { x = 0; y += kReactChipH + kReactChipRowGap; }
        out.push_back({x, y, w, idx});
        x += w + kReactChipGap;
    };
    for (size_t i = 0; i < reactions.size(); i++) {
        const std::string label = reactions[i].emoji.isCustom() ? std::to_string(reactions[i].count) : reactions[i].emoji.name + " " + std::to_string(reactions[i].count);
        place(D::textSize(D::XS, label).x + (reactions[i].emoji.isCustom() ? 44.0f : 28.0f), (int)i);
    }
    place(kReactChipH, -1); // a square "+" chip
    outHeight = y + kReactChipH;
    return out;
}
} // namespace

void AppUi::layoutMessages(float width) {
    const discord::State& st = host_.state();
    const std::vector<discord::Message>* msgs = st.messages(openChannelId_);
    const size_t count = msgs ? msgs->size() : 0;
    const std::string lastId = count ? msgs->back().id : "";
    unsigned hash = 17;
    if (msgs)
        for (const discord::Message& m : *msgs)
        {
            hash = hash * 31u + (unsigned)m.text.size() + 7u * (unsigned)m.attachments.size() + 13u * (unsigned)m.embeds.size() +
                   (m.edited ? 5u : 0u) + (m.deleted ? 11u : 0u) + (unsigned)m.editedFrom.size() * 3u + (m.id.empty() ? 0u : (unsigned)(unsigned char)m.id.back());
            for (const discord::Embed& e : m.embeds) hash = hash * 31u + (unsigned)e.title.size() + (unsigned)e.description.size() * 3u + (unsigned)e.fields.size() * 17u + (e.image.valid() ? 5u : 0u);
        }
    const auto anchorIt = unreadAnchor_.find(openChannelId_);
    const bool haveAnchor = anchorIt != unreadAnchor_.end();
    const std::string anchor = haveAnchor ? anchorIt->second : std::string();
    std::string firstUnreadId;
    if (haveAnchor && msgs)
        for (const discord::Message& m : *msgs)
            if (discord::snowflakeLess(anchor, m.id) && m.author.id != st.me().id) { firstUnreadId = m.id; break; }
    hash = hash * 31u + (firstUnreadId.empty() ? 0u : 1u + (unsigned)(unsigned char)firstUnreadId.back() + (unsigned)firstUnreadId.size());
    if (mv_->channel == openChannelId_ && mv_->width == width && mv_->count == count && mv_->lastId == lastId && mv_->hash == hash) return;

    const bool sameChannel = mv_->channel == openChannelId_;
    const float oldTotal = mv_->total;
    const size_t oldCount = mv_->count;
    mv_->rows.clear();
    float y = 0.0f;
    for (size_t i = 0; msgs && i < msgs->size(); i++) {
        const discord::Message& m = (*msgs)[i];
        const discord::Message* prev = i ? &(*msgs)[i - 1] : nullptr;
        if (!firstUnreadId.empty() && m.id == firstUnreadId) {   // "NEW": reading stopped just above this message
            Row r;
            r.kind = 2;
            r.y = y;
            r.h = 38.0f;
            mv_->rows.push_back(r);
            y += r.h;
        }
        if (!prev || discord::dateOf(prev->timestamp) != discord::dateOf(m.timestamp)) {
            Row r;
            r.kind = 1;
            r.y = y;
            r.h = kDateH;
            r.label = discord::dateOf(m.timestamp);
            if (!r.label.empty()) { mv_->rows.push_back(r); y += r.h; }
        }
        Row r;
        r.idx = i;
        r.grouped = prev && !prev->isSystem() && !m.isSystem() && prev->author.id == m.author.id && m.replyToId.empty() &&
                    discord::dateOf(prev->timestamp) == discord::dateOf(m.timestamp) &&
                    discord::minutesOf(m.timestamp) - discord::minutesOf(prev->timestamp) < 7;
        if (mv_->cards) r.grouped = false;   // the TV shows each message as its own card
        float h = r.grouped ? 3.0f : (mv_->cards ? 26.0f : 12.0f) + 30.0f + (m.replyToId.empty() || (m.replySnippet.empty() && m.replyAuthor.empty()) ? 0.0f : 28.0f);
        const std::string body = m.isSystem() ? m.author.display() + " " + systemLabel(m) : onlyTheEmbedLink(m) ? std::string() : m.text;
        h += D::richHeight(D::M, body, mv_->textW);
        for (const discord::Attachment& a : m.attachments) {
            if (a.isImage() && a.width > 0 && a.height > 0) h += fitInto((float)a.width, (float)a.height, std::min(kImgMaxW, mv_->textW), kImgMaxH).h + 8.0f;
            else h += kAttachH;
        }
        for (const discord::Embed& e : m.embeds) h += measureEmbed(e, mv_->textW).h + 8.0f;
        if (m.stickerCount > 0) h += kChipH;
        if (!m.reactions.empty()) h += reactionsHeight(m) + 8.0f;
        h += mv_->cards ? 22.0f : 8.0f;
        if (!r.grouped) h = std::max(h, mv_->cards ? 96.0f : 72.0f); // room for the avatar
        r.y = y;
        r.h = h;
        mv_->rows.push_back(r);
        y += h;
    }
    mv_->total = y;
    mv_->channel = openChannelId_;
    mv_->width = width;
    mv_->count = count;
    mv_->lastId = lastId;
    mv_->hash = hash;
    // New messages arriving while the reader is looking at older ones must not push the page away.
    if (mv_ == &viewDrc_ && sameChannel && scroll_ > 0.5f && count > oldCount && mv_->total > oldTotal) scroll_ += mv_->total - oldTotal;   // only the GamePad's list owns the scroll position
    olderRequested_ = olderRequested_ && sameChannel && count == oldCount;
}

float AppUi::reactionsHeight(const discord::Message& m) const {
    float h = 0;
    layoutReactions(m.reactions, mv_->textW, h);
    return h;
}

float AppUi::messagesBottom() const {
    return mv_->y1 - (replyToId_.empty() && editingMsgId_.empty() ? 0.0f : 52.0f);
}

void AppUi::replyBarRect(float& y0, float& y1) const {
    y1 = mv_->y1 - 4.0f;
    y0 = messagesBottom() + 4.0f;
}

void AppUi::clampScroll() {
    const float maxScroll = std::max(0.0f, mv_->total - mv_->viewH);
    scroll_ = std::max(0.0f, std::min(maxScroll, scroll_));
}

// ====================================================================================================================
// message cursor, hit-testing, reply / edit / delete / react, emoji picker data, image viewer
// ====================================================================================================================

std::string AppUi::messageAt(float x, float y, bool* onPicture, int* pictureIndex, bool* onReaction, int* reactionIndex) const {
    if (onPicture) *onPicture = false;
    if (onReaction) *onReaction = false;
    for (const Row& r : mv_->rows) {
        if (r.kind != 0) continue;
        const float top = messagesBottom() - (mv_->total - r.y) + scroll_;
        if (y < top || y >= top + r.h) continue;
        const discord::State& st = host_.state();
        const auto* msgs = openChannelId_.empty() ? nullptr : st.messages(openChannelId_);
        if (!msgs || r.idx >= msgs->size()) return "";
        const std::string id = (*msgs)[r.idx].id;
        if (onPicture && pictureIndex)
            for (const PicHit& ph : picHits_)
                if (ph.messageId == id && x >= ph.x0 && x < ph.x1 && y >= ph.y0 && y < ph.y1) { *onPicture = true; *pictureIndex = ph.pictureIndex; break; }
        if (onReaction && reactionIndex)
            for (const ReactHit& rh : reactHits_)
                if (rh.messageId == id && x >= rh.x0 && x < rh.x1 && y >= rh.y0 && y < rh.y1) { *onReaction = true; *reactionIndex = rh.reactionIndex; break; }
        return id;
    }
    return "";
}

// A second, simpler overload the .cpp uses internally for reactions (the header's single declaration covers both via
// the picture out-params; reactions are looked up directly against reactHits_ where needed instead of threading more
// out-parameters through messageAt).
static const ReactHit* findReactionHit(const std::vector<ReactHit>& hits, float x, float y) {
    for (const ReactHit& h : hits)
        if (x >= h.x0 && x < h.x1 && y >= h.y0 && y < h.y1) return &h;
    return nullptr;
}

void AppUi::moveMessageCursor(int dir) {
    std::lock_guard<std::mutex> l(host_.state().mutex());
    const auto* msgs = openChannelId_.empty() ? nullptr : host_.state().messages(openChannelId_);
    if (!msgs || msgs->empty()) return;
    long idx = -1;
    for (size_t i = 0; i < msgs->size(); i++)
        if ((*msgs)[i].id == selectedMsgId_) { idx = (long)i; break; }
    if (idx < 0) idx = dir > 0 ? -1 : (long)msgs->size(); // nothing selected: Down starts at the oldest loaded, Up at the newest
    idx += dir;
    if (idx < 0) idx = 0;
    if (idx >= (long)msgs->size()) idx = (long)msgs->size() - 1;
    selectedMsgId_ = (*msgs)[(size_t)idx].id;
}

void AppUi::scrollToMessage(const std::string& messageId) {
    for (const Row& r : mv_->rows) {
        if (r.kind != 0) continue;
        const auto* msgs = host_.state().messages(openChannelId_);
        if (!msgs || r.idx >= msgs->size() || (*msgs)[r.idx].id != messageId) continue;
        const float top = mv_->total - r.y, bottom = mv_->total - (r.y + r.h); // distance from the newest message, top and bottom of this row
        if (scroll_ > top) scroll_ = top;
        else if (scroll_ < bottom + mv_->viewH - r.h) scroll_ = std::min(top, bottom + mv_->viewH - r.h);
        clampScroll();
        return;
    }
}

void AppUi::startReply(const std::string& messageId) {
    std::lock_guard<std::mutex> l(host_.state().mutex());
    const auto* msgs = host_.state().messages(openChannelId_);
    if (!msgs) return;
    for (const discord::Message& m : *msgs)
        if (m.id == messageId && !m.isSystem()) {
            replyToId_ = messageId;
            replyAuthor_ = m.author.display();
            replySnippet_ = D::fit(D::XS, m.text, 700.0f);
            editingMsgId_.clear();
            overlay_ = Overlay::None;
            return;
        }
}

void AppUi::startEdit(const std::string& messageId) {
    std::string content;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        const auto* msgs = host_.state().messages(openChannelId_);
        if (!msgs) return;
        for (const discord::Message& m : *msgs)
            if (m.id == messageId && m.author.id == host_.state().me().id) content = m.content;
    }
    if (content.empty() && selectedMsgId_ != messageId) return; // not ours, or not found: silently do nothing
    overlay_ = Overlay::None;
    std::string text;
    if (host_.prompt(u"Edit message", content, false, text) && !text.empty()) host_.editMessage(openChannelId_, messageId, text);
}

void AppUi::confirmDeleteOrAsk(const std::string& messageId) {
    actionMsgId_ = messageId;
    actionConfirmDelete_ = true; // the action sheet, already open, switches to its confirm state
}

void AppUi::quickReact(const std::string& messageId) {
    if (messageId.empty()) return;
    discord::Emoji heart;
    heart.name = u8"❤️";
    bool mine = false;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        const auto* msgs = host_.state().messages(openChannelId_);
        if (msgs)
            for (const discord::Message& m : *msgs)
                if (m.id == messageId)
                    for (const discord::Reaction& r : m.reactions)
                        if (r.emoji.sameAs(heart) && r.me) mine = true;
    }
    host_.react(openChannelId_, messageId, heart, !mine);
}

void AppUi::openActionSheet(const std::string& messageId) {
    if (messageId.empty()) return;
    selectedMsgId_ = messageId;
    actionMsgId_ = messageId;
    actionSel_ = 0;
    actionConfirmDelete_ = false;
    overlay_ = Overlay::ActionSheet;
}

// The tabs after the built-in categories: "This server" (when the open channel is in a server with emoji of its own), then, for the
// optional plugins, "All servers" (fake emoji) and "Stickers" (fake stickers). Neither extra tab is offered when picking a reaction.
std::vector<int> AppUi::pickerExtraTabs() const {
    std::vector<int> out;
    const plugins::Registry& reg = host_.pluginRegistry();
    const std::map<std::string, bool> on = host_.prefs().plugins;
    const bool allEmoji = reg.allServersEmojiTab(on), stickers = reg.stickerTab(on);
    std::lock_guard<std::mutex> l(host_.state().mutex());
    const discord::Channel* c = openChannelId_.empty() ? nullptr : host_.state().channel(openChannelId_);
    if (c && !c->isDm())
        if (const discord::Guild* g = host_.state().guild(c->guildId))
            if (!g->emojis.empty()) out.push_back(0);
    if (pickerTargetMsgId_.empty()) {
        if (allEmoji) out.push_back(1);
        if (stickers) out.push_back(2);
    }
    return out;
}

int AppUi::pickerTabCount() const {
    return 1 + (int)discord::emojiCategories().size() + (int)pickerExtraTabs().size();   // Recent + each built-in category + the extras
}

std::vector<discord::Emoji> AppUi::pickerTab(int index, const char** label) const {
    std::vector<discord::Emoji> out;
    if (index == 0) {
        if (label) *label = "Recent";
        for (const std::string& s : host_.recentEmoji()) {
            discord::Emoji e;
            e.name = s;
            out.push_back(e);
        }
        return out;
    }
    const auto& cats = discord::emojiCategories();
    if (index - 1 < (int)cats.size()) {
        if (label) *label = cats[(size_t)index - 1].name;
        for (const std::string& s : cats[(size_t)index - 1].emoji) {
            discord::Emoji e;
            e.name = s;
            out.push_back(e);
        }
        return out;
    }
    const std::vector<int> extra = pickerExtraTabs();
    const size_t k = (size_t)index - 1 - cats.size();
    const int kind = k < extra.size() ? extra[k] : 0;
    if (label) *label = kind == 1 ? "All servers" : kind == 2 ? "Stickers" : "This server";
    if (label) return out;   // the tab strip only wants the name
    std::lock_guard<std::mutex> l(host_.state().mutex());
    if (kind == 0) {
        const discord::Channel* c = openChannelId_.empty() ? nullptr : host_.state().channel(openChannelId_);
        if (c && !c->isDm())
            if (const discord::Guild* g = host_.state().guild(c->guildId)) out = g->emojis;
    } else {
        for (const discord::Guild& g : host_.state().guilds()) {
            const std::vector<discord::Emoji>& src = kind == 1 ? g.emojis : g.stickers;
            for (const discord::Emoji& e : src) {
                if (out.size() >= 600) return out;
                out.push_back(e);
            }
        }
    }
    return out;
}

void AppUi::openEmojiPicker(const std::string& reactToMessageId) {
    pickerTargetMsgId_ = reactToMessageId;
    pickerCat_ = 0;
    pickerSel_ = 0;
    overlay_ = Overlay::EmojiPicker;
}

void AppUi::pickEmoji(const discord::Emoji& e) {
    if (!pickerTargetMsgId_.empty()) {
        host_.react(openChannelId_, pickerTargetMsgId_, e, true);
    } else if (e.isSticker()) {   // a sticker goes out as a picture (a link), at once
        host_.sendMessage(openChannelId_, plugins::stickerLink(e.id, e.name, e.stickerFormat), replyToId_);
        replyToId_.clear();
    } else if (e.isCustom()) {
        std::string text;
        if (host_.prompt(u"Message", std::string(e.animated ? "<a:" : "<:") + e.name + ":" + e.id + ">", false, text) && !text.empty()) host_.sendMessage(openChannelId_, text, replyToId_);
        replyToId_.clear();
    } else {
        std::string text;
        if (host_.prompt(u"Message", e.name, false, text) && !text.empty()) host_.sendMessage(openChannelId_, text, replyToId_);
        replyToId_.clear();
    }
    if (!e.isCustom()) host_.useEmoji(e.name);
    overlay_ = Overlay::None;
}

void AppUi::collectViewerImages(const std::string& channelId) {
    viewerUrls_.clear();
    viewerSource_.clear();
    std::lock_guard<std::mutex> l(host_.state().mutex());
    const auto* msgs = host_.state().messages(channelId);
    if (!msgs) return;
    for (const discord::Message& m : *msgs) {
        int idx = 0;
        for (const discord::Attachment& a : m.attachments) {
            if (!a.isImage()) continue;
            viewerUrls_.push_back(discord::cdn::resizedToFit(a.source(), a.width, a.height, kViewerMaxPx));
            viewerSource_.emplace_back(m.id, idx++);
        }
        for (const discord::Embed& e : m.embeds) {
            const discord::EmbedMedia& pic = e.picture();
            if (!pic.valid()) continue;
            viewerUrls_.push_back(discord::cdn::resizedToFit(pic.source(), pic.width, pic.height, kViewerMaxPx));
            viewerSource_.emplace_back(m.id, idx++);
        }
    }
}

void AppUi::openViewerFor(const std::string& messageId, int which) {
    collectViewerImages(openChannelId_);
    for (size_t i = 0; i < viewerSource_.size(); i++)
        if (viewerSource_[i].first == messageId && viewerSource_[i].second == which) {
            viewerIndex_ = (int)i;
            viewerZoom_ = 1.0f;
            viewerPanX_ = viewerPanY_ = 0.0f;
            viewerThumb_.clear();
            viewerThumbIndex_ = -1;
            for (const PicHit& ph : picHits_)
                if (ph.messageId == messageId && ph.pictureIndex == which && !ph.thumb.empty()) { viewerThumb_ = ph.thumb; viewerThumbIndex_ = (int)i; }
            overlay_ = Overlay::ImageViewer;
            return;
        }
}

// ====================================================================================================================
// drawing
// ====================================================================================================================



// ---- pictures -------------------------------------------------------------------------------------------------------

void AppUi::drawPicture(ImDrawList* d, float x, float y, float w, float h, const std::string& url, float rounding, const std::string& label) {
    const uint64_t tex = url.empty() ? 0 : host_.image(url);
    if (tex) {
        d->AddImageRounded((ImTextureID)tex, ImVec2(x, y), ImVec2(x + w, y + h), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rounding);
        return;
    }
    D::roundRect(d, x, y, x + w, y + h, rounding, D::c().surfaceHigh);
    const float cx = x + w * 0.5f, cy = y + h * 0.5f;
    if (url.empty() || host_.imageFailed(url)) {
        D::icon(d, D::Icon::Image, cx, cy - 8.0f, std::min(44.0f, h * 0.5f), D::c().outline);
        if (h >= 90.0f) D::textCentered(d, D::XS, cx, cy + 22.0f, D::c().onSurfaceVariant, D::fit(D::XS, label.empty() ? "Picture unavailable" : label, w - 24.0f));
    } else {
        D::loader(d, cx, cy, std::min(26.0f, h * 0.3f), D::c().primary);
    }
}

void AppUi::drawUserAvatar(ImDrawList* d, float cx, float cy, float r, const discord::User& u) {
    const uint64_t tex = host_.image(discord::cdn::avatarUrl(u, 64));
    if (tex) {
        d->AddImageRounded((ImTextureID)tex, ImVec2(cx - r, cy - r), ImVec2(cx + r, cy + r), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, r);
        return;
    }
    D::avatar(d, cx, cy, r, u.id, u.display(), false); // until it arrives (or if it never does): the coloured initial
}

void AppUi::drawGuildIcon(ImDrawList* d, float cx, float cy, float r, const discord::Guild& g, bool selected) {
    const std::string url = discord::cdn::guildIconUrl(g, 128);
    const uint64_t tex = url.empty() ? 0 : host_.image(url);
    if (tex) {
        // The selected server turns from a circle into a rounded square, the way the profile picker does in Ufin.
        const float rounding = selected ? r * 0.5f : r;
        d->AddImageRounded((ImTextureID)tex, ImVec2(cx - r, cy - r), ImVec2(cx + r, cy + r), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rounding);
        if (selected) D::roundRectOutline(d, cx - r - 3, cy - r - 3, cx + r + 3, cy + r + 3, rounding + 3, D::c().primary, 3.0f);
        return;
    }
    D::avatar(d, cx, cy, r, g.id, g.name, selected);
}

void AppUi::drawEmbed(ImDrawList* d, const discord::Embed& e, float x, float y, const std::string& messageId, int picIdx, bool recordHit) {
    const EmbedBox b = measureEmbed(e, mv_->textW);
    if (b.bare) { // a GIF or an image link: the picture alone
        drawPicture(d, x, y, b.w, b.h, b.pictureUrl, 14.0f, "");
        if (recordHit) picHits_.push_back({x, y, x + b.w, y + b.h, messageId, picIdx});
        if (e.type == "gifv") { D::pill(d, x + 10, y + 10, x + 62, y + 38, D::alpha(D::c().surface, 0.8f)); D::textCentered(d, D::XS, x + 36, y + 14, D::c().onSurface, "GIF"); }
        return;
    }
    const ImU32 bar = e.color >= 0 ? IM_COL32((e.color >> 16) & 255, (e.color >> 8) & 255, e.color & 255, 255) : D::c().outline;
    D::roundRect(d, x, y, x + b.w, y + b.h, 14.0f, D::c().surfaceContainer);
    d->AddRectFilled(ImVec2(x, y + 6), ImVec2(x + 5, y + b.h - 6), bar, 3.0f);
    const float tx = x + 6.0f + kEmbedPad;
    float ty = y + 14.0f;
    if (b.providerH > 0) { D::text(d, D::XS, tx, ty, D::c().onSurfaceVariant, e.providerName, b.textW); ty += b.providerH; }
    if (b.authorH > 0) { D::text(d, D::S, tx, ty, D::c().onSurface, e.authorName, b.textW, true); ty += b.authorH; }
    if (b.titleH > 0) {
        D::wrapped(d, D::M, tx, ty, b.textW, e.url.empty() ? D::c().onSurface : D::c().primary, e.title);
        ty += b.titleH;
    }
    if (b.descH > 0) {
        d->PushClipRect(ImVec2(tx, ty), ImVec2(tx + b.textW + 4, ty + b.descH - 6), true);
        D::rich(d, D::S, tx, ty, b.textW, D::c().onSurface, e.description);
        d->PopClipRect();
        ty += b.descH;
    }
    const float inner = b.w - kEmbedPad * 2 - 6.0f;
    for (size_t i = 0; i < e.fields.size() && i < 6; i++) {
        D::text(d, D::XS, tx, ty, D::c().onSurfaceVariant, e.fields[i].name, inner, true);
        ty += lineHeight(D::XS) + 2.0f;
        const float vh = std::min(D::wrappedHeight(D::S, e.fields[i].value, inner), lineHeight(D::S) * 4.0f);
        d->PushClipRect(ImVec2(tx, ty), ImVec2(tx + inner + 4, ty + vh), true);
        D::wrapped(d, D::S, tx, ty, inner, D::c().onSurface, e.fields[i].value);
        d->PopClipRect();
        ty += vh + 8.0f;
    }
    if (b.hasImage) {
        drawPicture(d, tx, ty, b.image.w, b.image.h, b.pictureUrl, 10.0f, "");
        if (recordHit) picHits_.push_back({tx, ty, tx + b.image.w, ty + b.image.h, messageId, picIdx});
        ty += b.image.h + 10.0f;
    }
    if (b.footerH > 0) D::text(d, D::XS, tx, ty, D::c().outline, e.footerText, inner);
    if (b.hasThumb) {
        const float thx = x + b.w - kEmbedPad - b.thumb.w;
        drawPicture(d, thx, y + 14.0f, b.thumb.w, b.thumb.h, b.pictureUrl, 10.0f, "");
        if (recordHit) picHits_.push_back({thx, y + 14.0f, thx + b.thumb.w, y + 14.0f + b.thumb.h, messageId, picIdx});
    }
}

void AppUi::drawReactions(ImDrawList* d, const discord::Message& m, float x, float y, float width, bool selected) {
    ImDrawList* dl2 = d;
    float h = 0;
    const auto chips = layoutReactions(m.reactions, width, h);
    size_t ri = 0;
    for (const ChipLayout& c : chips) {
        const float x0 = x + c.x, y0 = y + c.y, x1 = x0 + c.w, y1 = y0 + kReactChipH;
        if (c.reactionIdx < 0) { // the "+" chip: add a reaction
            D::roundRectOutline(dl2, x0, y0, x1, y1, 10.0f, D::c().outline, 1.5f);
            D::icon(dl2, D::Icon::Plus, (x0 + x1) * 0.5f, (y0 + y1) * 0.5f, 18.0f, D::c().onSurfaceVariant);
            reactHits_.push_back({x0, y0, x1, y1, m.id, -1});
            continue;
        }
        const discord::Reaction& r = m.reactions[(size_t)c.reactionIdx];
        D::roundRect(dl2, x0, y0, x1, y1, 10.0f, r.me ? D::c().primaryContainer : D::c().surfaceHigh);
        if (selected) D::roundRectOutline(dl2, x0, y0, x1, y1, 10.0f, D::c().primary, 1.5f);
        const ImU32 ink = r.me ? D::c().onPrimaryContainer : D::c().onSurfaceVariant;
        if (r.emoji.isCustom()) {
            drawPicture(dl2, x0 + 6.0f, y0 + 5.0f, 24.0f, 24.0f, discord::cdn::emojiUrl(r.emoji, 24), 6.0f, "");
            D::text(dl2, D::XS, x0 + 36.0f, y0 + 8.0f, ink, std::to_string(r.count));
        } else {
            D::text(dl2, D::XS, x0 + 10.0f, y0 + 8.0f, ink, r.emoji.name + " " + std::to_string(r.count));
        }
        reactHits_.push_back({x0, y0, x1, y1, m.id, (int)ri});
        ri++;
        (void)ri;
    }
}

void AppUi::drawReplyBar(ImDrawList* d, float x0, float y0, float x1, float y1) {
    D::roundRect(d, x0, y0, x1, y1, 16.0f, D::c().surfaceHigh);
    const bool editing = !editingMsgId_.empty();
    D::icon(d, editing ? D::Icon::Edit : D::Icon::Reply, x0 + 24.0f, (y0 + y1) * 0.5f, 22.0f, D::c().primary);
    const std::string label = editing ? "Editing your message" : "Replying to " + replyAuthor_;
    D::text(d, D::S, x0 + 50.0f, y0 + 6.0f, D::c().onSurface, D::fit(D::S, label, x1 - x0 - 180.0f), 0.0f, true);
    if (!editing && !replySnippet_.empty()) D::text(d, D::XS, x0 + 50.0f, y0 + 26.0f, D::c().onSurfaceVariant, D::fit(D::XS, replySnippet_, x1 - x0 - 180.0f));
    const float cx = x1 - 32.0f, cyy = (y0 + y1) * 0.5f, hs = 9.0f;
    d->AddLine(ImVec2(cx - hs, cyy - hs), ImVec2(cx + hs, cyy + hs), D::c().onSurfaceVariant, 2.5f);
    d->AddLine(ImVec2(cx - hs, cyy + hs), ImVec2(cx + hs, cyy - hs), D::c().onSurfaceVariant, 2.5f);
}

// ---- breadcrumbs ------------------------------------------------------------------------------------------------------
// The first frames of the main screen log each stage BEFORE doing it, and every name that contains a character outside
// ASCII says which one: if the console dies while drawing, the last line says where and on what.

void AppUi::crumb(const std::string& what) {
    if (crumbs_ && crumbLines_ < 140) { crumbLines_++; dcu::logf("ui: %s", what.c_str()); }
}

void AppUi::crumbName(const char* what, const std::string& s) {
    if (!crumbs_ || crumbLines_ >= 140) return;
    for (size_t i = 0; i < s.size(); i++) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x80) continue;
        unsigned cp = c >= 0xF0 ? (c & 0x07) : c >= 0xE0 ? (c & 0x0F) : (c & 0x1F);
        const int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
        for (int k = 1; k <= extra && i + (size_t)k < s.size(); k++) cp = (cp << 6) | ((unsigned char)s[i + (size_t)k] & 0x3F);
        crumbLines_++;
        dcu::logf("ui: %s has a non-ASCII character, first one U+%04X (name is %d bytes)", what, cp, (int)s.size());
        return;
    }
}



void AppUi::drawConnecting(bool drc) {
    ImDrawList* d = dl();
    const ConnInfo ci = host_.conn();
    const bool failed = ci.kind == ConnInfo::Failed;
    if (failed) D::icon(d, D::Icon::Alert, W * 0.5f, 270.0f, 96.0f, D::c().error);
    else D::loader(d, W * 0.5f, 270.0f, 64.0f, D::c().primary);
    D::textCentered(d, D::XL, W * 0.5f, 360.0f, D::c().onSurface, failed ? "Can't reach Discord" : "Connecting");
    const std::string detail = D::fit(D::M, ci.detail, 1000.0f);
    D::textCentered(d, D::M, W * 0.5f, 424.0f, D::c().onSurfaceVariant, detail);
    float x = 440.0f;
    if (failed) x += D::hintChip(d, x, 560.0f, "A", "Retry");
    D::hintChip(d, x, 560.0f, "B", "Sign out");
    (void)drc;
}

void AppUi::drawRiskWarning() {
    ImDrawList* d = dl();
    const float x = 190.0f, w = 900.0f;
    D::icon(d, D::Icon::Alert, 640.0f, 90.0f, 72.0f, D::c().error);
    D::textCentered(d, D::XL, 640.0f, 138.0f, D::c().error, "Your account can be banned");
    D::wrapped(d, D::M, x, 220.0f, w, D::c().onSurface,
               "DiiscordU is an unofficial client, which is against Discord's Terms of Service. "
               "Some people who used it have had their account suspended or banned, in one case seconds after signing in.");
    D::wrapped(d, D::M, x, 360.0f, w, D::c().onSurface,
               "Do not use your main account, or any account you cannot afford to lose. "
               "A throw-away account lowers the risk to your main one but may not remove it.");
    D::wrapped(d, D::S, x, 500.0f, w, D::c().onSurfaceVariant, "You use DiiscordU entirely at your own risk.");
    float hx = x;
    hx += D::hintChip(d, hx, FOOTER_Y, "X", "I understand, continue");
    if (!host_.accounts().empty()) D::hintChip(d, hx, FOOTER_Y, "B", "Back to my account");
}

void AppUi::drawLogin(bool drc) {
    if (!riskAccepted_) { drawRiskWarning(); return; }
    ImDrawList* d = dl();
    const bool mfa = host_.loginNeedsMfa();
    const bool busy = host_.loginBusy();
    const std::string status = host_.loginStatus();

    // Branding: a cookie with the chat bubble, the name, one line of tagline.
    const float cx = 300.0f, cy = 300.0f;
    D::cookie(d, cx, cy, 168.0f, 9, 0.07f, (float)ImGui::GetTime() * 0.05f, D::c().primaryContainer);
    D::icon(d, D::Icon::Chat, cx, cy + 4.0f, 150.0f, D::c().onPrimaryContainer);
    D::textCentered(d, D::XL + 8, cx, 500.0f, D::c().onSurface, "DiiscordU");
    D::textCentered(d, D::S, cx, 562.0f, D::c().onSurfaceVariant, "Discord on the Wii U");

    D::text(d, D::L, LOGIN_X, 112.0f, D::c().onSurface, mfa ? "Two-factor code" : "Sign in", 0.0f, true);
    D::text(d, D::S, LOGIN_X, 156.0f, D::c().onSurfaceVariant, mfa ? "Enter the code from your authenticator app." : "Use a test account: third-party clients break Discord's terms.", LOGIN_W);

    struct Item { D::Icon icon; const char* label; const char* sub; };
    const Item itemsA[3] = {{D::Icon::Check, "QR code", "Scan with the Discord app on your phone"},
                            {D::Icon::Key, "Token", "Paste an account token"},
                            {D::Icon::Mail, "Email and password", "Discord may ask for a captcha"}};
    const Item itemsB[2] = {{D::Icon::Check, "Enter code", "6 digits"}, {D::Icon::Back, "Cancel", "Start over"}};
    const Item* items = mfa ? itemsB : itemsA;
    const int itemCount = mfa ? 2 : 3;
    for (int i = 0; i < itemCount; i++) {
        const float y0 = LOGIN_TOP + (float)i * (LOGIN_ROW_H + LOGIN_ROW_GAP), y1 = y0 + LOGIN_ROW_H;
        const bool sel = i == loginSel_ && !busy;
        ImU32 ink = D::c().onSurface, sub = D::c().onSurfaceVariant;
        if (sel) {
            D::focusSurface(d, LOGIN_X, y0, LOGIN_X + LOGIN_W, y1, 22.0f, drc ? m3e::hashRect(LOGIN_X, y0, LOGIN_X + LOGIN_W, y1) : 0);
            ink = D::c().onPrimaryContainer;
            sub = D::alpha(D::c().onPrimaryContainer, 0.8f);
        } else {
            D::roundRect(d, LOGIN_X, y0, LOGIN_X + LOGIN_W, y1, 22.0f, busy ? D::c().surfaceLow : D::c().surfaceContainer);
        }
        D::icon(d, items[i].icon, LOGIN_X + 44.0f, (y0 + y1) * 0.5f, 34.0f, sel ? D::c().onPrimaryContainer : D::c().primary);
        D::text(d, D::M, LOGIN_X + 84.0f, y0 + 11.0f, ink, items[i].label, 0.0f, sel);
        D::text(d, D::XS, LOGIN_X + 84.0f, y0 + 44.0f, sub, items[i].sub);
    }
    const float sy = LOGIN_TOP + (float)itemCount * (LOGIN_ROW_H + LOGIN_ROW_GAP) + 14.0f;
    if (busy) {
        D::loader(d, LOGIN_X + 24.0f, sy + 22.0f, 22.0f, D::c().primary);
        D::text(d, D::S, LOGIN_X + 64.0f, sy + 8.0f, D::c().onSurface, D::fit(D::S, status.empty() ? "Working" : status, LOGIN_W - 70.0f));
    } else if (!status.empty()) {
        D::icon(d, D::Icon::Alert, LOGIN_X + 22.0f, sy + 20.0f, 28.0f, D::c().error);
        D::wrapped(d, D::S, LOGIN_X + 56.0f, sy + 6.0f, LOGIN_W - 60.0f, D::c().onSurface, status);
    }
    float x = 60.0f;
    x += D::hintChip(d, x, FOOTER_Y, "A", "Select");
    if (busy || mfa) D::hintChip(d, x, FOOTER_Y, "B", "Cancel");
    else if (!host_.accounts().empty()) D::hintChip(d, x, FOOTER_Y, "B", "Back to my account");
}

void AppUi::drawQr(bool drc) {
    ImDrawList* d = dl();
    const QrInfo q = host_.qr();
    const bool haveCode = q.kind == QrInfo::Showing || q.kind == QrInfo::Scanned;

    // The code: dark modules on a white card (scanners need the contrast whatever the theme is), integer module size so
    // the edges stay sharp on both displays.
    const float cardX = 96.0f, cardY = 120.0f, cardS = 470.0f;
    D::roundRect(d, cardX, cardY, cardX + cardS, cardY + cardS, 34.0f, haveCode ? IM_COL32(255, 255, 255, 255) : D::c().surfaceContainer);
    if (haveCode) {
        if (q.url != qrCodeUrl_) {
            qrCodeUrl_ = q.url;
            auth::QrCode::encode(q.url, auth::QrCode::Low, qrCode_);
        }
        const int n = qrCode_.size();
        if (n > 0) {
            const int px = std::max(3, (int)((cardS - 56.0f) / (float)n));
            const float qx = cardX + (cardS - (float)(px * n)) * 0.5f, qy = cardY + (cardS - (float)(px * n)) * 0.5f;
            const ImU32 ink = IM_COL32(16, 16, 20, 255);
            for (int y = 0; y < n; y++)
                for (int x = 0; x < n; x++)
                    if (qrCode_.dark(x, y)) d->AddRectFilled(ImVec2(qx + (float)(x * px), qy + (float)(y * px)), ImVec2(qx + (float)((x + 1) * px), qy + (float)((y + 1) * px)), ink);
        }
        if (q.kind == QrInfo::Scanned) { // a veil: it has been scanned, the phone is waiting for the user
            D::roundRect(d, cardX, cardY, cardX + cardS, cardY + cardS, 34.0f, IM_COL32(255, 255, 255, 215));
            D::cookie(d, cardX + cardS * 0.5f, cardY + cardS * 0.5f - 20.0f, 80.0f, 9, 0.07f, 0.0f, D::c().primaryContainer);
            D::icon(d, D::Icon::Check, cardX + cardS * 0.5f, cardY + cardS * 0.5f - 20.0f, 64.0f, D::c().onPrimaryContainer);
            D::textCentered(d, D::M, cardX + cardS * 0.5f, cardY + cardS * 0.5f + 64.0f, IM_COL32(30, 30, 40, 255), "Confirm on your phone");
        }
    } else if (q.kind == QrInfo::Failed) {
        D::icon(d, D::Icon::Alert, cardX + cardS * 0.5f, cardY + cardS * 0.5f, 110.0f, D::c().error);
    } else {
        D::loader(d, cardX + cardS * 0.5f, cardY + cardS * 0.5f, 62.0f, D::c().primary);
    }

    // The steps and the state.
    const float x = 650.0f;
    D::text(d, D::XL, x, 120.0f, D::c().onSurface, "Sign in with a QR code", 0.0f, true);
    const char* steps[3] = {"Open Discord on your phone", "Go to Settings, then Scan QR Code", "Point the camera at this screen"};
    for (int i = 0; i < 3; i++) {
        const float y = 214.0f + (float)i * 66.0f;
        D::cookie(d, x + 26.0f, y + 22.0f, 26.0f, 9, 0.07f, 0.0f, D::c().secondaryContainer);
        D::textCentered(d, D::S, x + 26.0f, y + 8.0f, D::c().onSecondaryContainer, std::to_string(i + 1));
        D::text(d, D::M, x + 72.0f, y + 8.0f, D::c().onSurface, steps[i], 560.0f);
    }
    std::string status, hint;
    switch (q.kind) {
    case QrInfo::Preparing: status = "Preparing a secure key. The first time takes a little while."; break;
    case QrInfo::Showing: status = "Waiting for a scan"; break;
    case QrInfo::Scanned: status = q.user.empty() ? "Scanned. Confirm on your phone." : "Scanned by " + q.user + ". Confirm on your phone."; break;
    case QrInfo::Finishing: status = "Signing in"; break;
    case QrInfo::Failed: status = q.error.empty() ? "Something went wrong" : q.error; hint = "A"; break;
    default: break;
    }
    const float sy = 440.0f;
    if (q.kind == QrInfo::Failed) D::icon(d, D::Icon::Alert, x + 22.0f, sy + 22.0f, 30.0f, D::c().error);
    else if (q.kind == QrInfo::Preparing || q.kind == QrInfo::Finishing) D::loader(d, x + 22.0f, sy + 22.0f, 22.0f, D::c().primary);
    else D::icon(d, D::Icon::Dot, x + 22.0f, sy + 22.0f, 20.0f, D::c().online);
    D::wrapped(d, D::M, x + 62.0f, sy + 6.0f, 560.0f, D::c().onSurface, status);
    float fx = 60.0f;
    if (q.kind == QrInfo::Failed) fx += D::hintChip(d, fx, FOOTER_Y, "A", "Try again");
    D::hintChip(d, fx, FOOTER_Y, "B", "Cancel");
    (void)drc;
}



void AppUi::drawSendPreview() {
    ImDrawList* d = dl();
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), D::c().scrim);
    const float x0 = 160.0f, x1 = W - 160.0f, y0 = 110.0f, y1 = H - 110.0f;
    D::roundRect(d, x0, y0, x1, y1, 36.0f, D::c().surfaceContainer);
    D::text(d, D::L, x0 + 32.0f, y0 + 26.0f, D::c().onSurface, "Preview", 0.0f, true);
    const float tw = x1 - x0 - 64.0f, th = D::richHeight(D::M, previewText_, tw);
    d->PushClipRect(ImVec2(x0 + 32.0f, y0 + 80.0f), ImVec2(x1 - 32.0f, y1 - 90.0f), true);
    D::rich(d, D::M, x0 + 32.0f, y0 + 80.0f, tw, D::c().onSurface, previewText_, true);
    d->PopClipRect();
    (void)th;
    float x = x0 + 32.0f;
    x += D::hintChip(d, x, y1 - 62.0f, "A", "Send");
    x += D::hintChip(d, x, y1 - 62.0f, "X", "Edit");
    D::hintChip(d, x, y1 - 62.0f, "B", "Cancel");
}

void AppUi::drawActionSheet() {
    ImDrawList* d = dl();
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), D::c().scrim);
    const float cx = W * 0.5f, x0 = cx - 300.0f, x1 = cx + 300.0f, y0 = kActionTop - 70.0f;

    if (actionConfirmDelete_) {
        const float y1 = kActionTop + 2 * kActionRowH + 30.0f;
        D::roundRect(d, x0, y0, x1, y1, 36.0f, D::c().surfaceContainer);
        D::text(d, D::L, x0 + 32.0f, y0 + 26.0f, D::c().onSurface, "Delete this message?", 0.0f, true);
        const char* labels[2] = {"Delete", "Cancel"};
        for (int i = 0; i < 2; i++) {
            const float ry0 = kActionTop + (float)i * kActionRowH, ry1 = ry0 + kActionRowH - 10.0f;
            const bool sel = i == actionSel_;
            if (sel) D::focusSurface(d, x0 + 24.0f, ry0, x1 - 24.0f, ry1, 20.0f, m3e::hashRect(x0, ry0, x1, ry1));
            const ImU32 ink = i == 0 ? D::c().error : (sel ? D::c().onPrimaryContainer : D::c().onSurface);
            D::icon(d, i == 0 ? D::Icon::Trash : D::Icon::Back, x0 + 60.0f, (ry0 + ry1) * 0.5f, 26.0f, ink);
            D::text(d, D::M, x0 + 96.0f, ry0 + 16.0f, ink, labels[i], 0.0f, sel);
        }
        D::hintChip(d, x0 + 24.0f, y1 - 42.0f, "A", "Confirm");
        return;
    }

    const int n = actionSheetRowCount();
    const float y1 = kActionTop + (float)n * kActionRowH + 20.0f;
    D::roundRect(d, x0, y0, x1, y1, 36.0f, D::c().surfaceContainer);
    D::text(d, D::L, x0 + 32.0f, y0 + 26.0f, D::c().onSurface, "Message", 0.0f, true);
    static const D::Icon kRowIcons[5] = {D::Icon::Reply, D::Icon::Smiley, D::Icon::Edit, D::Icon::Trash, D::Icon::Image};
    for (int i = 0; i < n; i++) {
        const ActionRow row = actionSheetRow(i);
        const float ry0 = kActionTop + (float)i * kActionRowH, ry1 = ry0 + kActionRowH - 10.0f;
        const bool sel = i == actionSel_;
        if (sel) D::focusSurface(d, x0 + 24.0f, ry0, x1 - 24.0f, ry1, 20.0f, m3e::hashRect(x0, ry0, x1, ry1));
        const ImU32 ink = row.kind == ActionRow::Delete ? D::c().error : (sel ? D::c().onPrimaryContainer : D::c().onSurface);
        D::icon(d, kRowIcons[(int)row.kind], x0 + 60.0f, (ry0 + ry1) * 0.5f, 26.0f, row.kind == ActionRow::Delete ? D::c().error : (sel ? D::c().onPrimaryContainer : D::c().primary));
        D::text(d, D::M, x0 + 96.0f, ry0 + 16.0f, ink, row.label, 0.0f, sel);
    }
    float hx = x0 + 24.0f;
    hx += D::hintChip(d, hx, y1 - 42.0f, "A", "Select");
    D::hintChip(d, hx, y1 - 42.0f, "B", "Close");
}

void AppUi::drawEmojiPicker() {
    ImDrawList* d = dl();
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), D::c().scrim);
    const float x0 = kPickerX0 - 20.0f, x1 = kPickerX1 + 20.0f, y0 = 110.0f, y1 = 630.0f;
    D::roundRect(d, x0, y0, x1, y1, 36.0f, D::c().surfaceContainer);
    D::text(d, D::L, x0 + 28.0f, y0 + 14.0f, D::c().onSurface, pickerTargetMsgId_.empty() ? "Pick an emoji" : "Add a reaction", 0.0f, true);

    const int tabs = pickerTabCount();
    const float tabW = (kPickerX1 - kPickerX0) / (float)std::max(1, tabs);
    for (int i = 0; i < tabs; i++) {
        const char* label = "";
        pickerTab(i, &label);
        const float tx0 = kPickerX0 + (float)i * tabW, tx1 = tx0 + tabW;
        const bool sel = i == pickerCat_;
        if (sel) D::pill(d, tx0 + 4.0f, kPickerTabY0, tx1 - 4.0f, kPickerTabY1, D::c().primaryContainer);
        D::textCentered(d, D::XS, (tx0 + tx1) * 0.5f, kPickerTabY0 + 14.0f, sel ? D::c().onPrimaryContainer : D::c().onSurfaceVariant, D::fit(D::XS, label, tabW - 10.0f));
    }

    const auto emoji = pickerTab(pickerCat_, nullptr);
    d->PushClipRect(ImVec2(kPickerX0 - 4.0f, kPickerGridY0 - 4.0f), ImVec2(kPickerX1 + 4.0f, y1 - 60.0f), true);
    if (emoji.empty()) {
        D::textCentered(d, D::S, (kPickerX0 + kPickerX1) * 0.5f, kPickerGridY0 + 60.0f, D::c().onSurfaceVariant, "Nothing here yet");
    }
    for (int i = 0; i < (int)emoji.size(); i++) {
        const int col = i % kPickerCols, row = i / kPickerCols;
        const float cx = kPickerX0 + (float)col * kCellSize, cy = kPickerGridY0 + (float)row * kCellSize;
        if (cy > y1 - 60.0f) break;
        const bool sel = i == pickerSel_;
        if (sel) D::roundRect(d, cx + 4.0f, cy + 4.0f, cx + kCellSize - 4.0f, cy + kCellSize - 4.0f, 14.0f, D::c().primaryContainer);
        if (emoji[(size_t)i].isSticker()) drawPicture(d, cx + 8.0f, cy + 8.0f, kCellSize - 16.0f, kCellSize - 16.0f, discord::cdn::stickerUrl(emoji[(size_t)i], 128), 8.0f, "");
        else if (emoji[(size_t)i].isCustom()) drawPicture(d, cx + 14.0f, cy + 14.0f, kCellSize - 28.0f, kCellSize - 28.0f, discord::cdn::emojiUrl(emoji[(size_t)i], 48), 8.0f, "");
        else D::textCentered(d, 40.0f, cx + kCellSize * 0.5f, cy + kCellSize * 0.5f - 24.0f, D::c().onSurface, emoji[(size_t)i].name);
    }
    d->PopClipRect();

    float hx = x0 + 24.0f;
    hx += D::hintChip(d, hx, y1 - 42.0f, "L R", "Category");
    hx += D::hintChip(d, hx, y1 - 42.0f, "A", "Pick");
    D::hintChip(d, hx, y1 - 42.0f, "B", "Close");
}

void AppUi::drawImageViewer() {
    ImDrawList* d = dl();
    d->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), IM_COL32(0, 0, 0, 235));
    if (viewerUrls_.empty() || viewerIndex_ < 0 || viewerIndex_ >= (int)viewerUrls_.size()) {
        D::textCentered(d, D::M, W * 0.5f, H * 0.5f, D::c().onSurfaceVariant, "No picture to show");
        return;
    }
    const std::string& url = viewerUrls_[(size_t)viewerIndex_];
    const uint64_t tex = host_.image(url);
    const float cx = W * 0.5f + viewerPanX_, cy = H * 0.5f + 20.0f + viewerPanY_;
    float w = 0, h = 0;
    viewerFitSize(w, h);
    // While the big picture loads, the chat's small copy of it stands in (blurry, but the right shape and no spinner).
    uint64_t shown = tex;
    std::string shownUrl = url;
    if (!tex && viewerIndex_ == viewerThumbIndex_ && !viewerThumb_.empty()) {
        const uint64_t th = host_.image(viewerThumb_);
        if (th) { shown = th; shownUrl = viewerThumb_; }
    }
    if (shown) {
        int iw = 0, ih = 0;
        float dw = w, dh = h;
        if (shownUrl != url && host_.imageSize(shownUrl, iw, ih) && iw > 0 && ih > 0) {   // the stand-in has its own shape: fit it the same way
            const float sc = std::min(viewerBoxW() / (float)iw, viewerBoxH() / (float)ih) * viewerZoom_;
            dw = (float)iw * sc;
            dh = (float)ih * sc;
        }
        d->PushClipRect(ImVec2(40.0f, 70.0f), ImVec2(W - 40.0f, H - 90.0f), true);
        d->AddImage((ImTextureID)shown, ImVec2(cx - dw * 0.5f, cy - dh * 0.5f), ImVec2(cx + dw * 0.5f, cy + dh * 0.5f));
        d->PopClipRect();
        if (!tex) D::loader(d, W * 0.5f, H - 120.0f, 20.0f, D::c().primary);   // still fetching the sharp one
    } else if (host_.imageFailed(url)) {
        D::icon(d, D::Icon::Alert, cx, cy, 72.0f, D::c().error);
        D::textCentered(d, D::M, cx, cy + 56.0f, D::c().onSurfaceVariant, "This picture could not be loaded");
    } else {
        D::loader(d, cx, cy, 44.0f, D::c().primary);
    }
    // the close button (touch) and the zoom level
    d->AddCircleFilled(ImVec2(W - 56.0f, 46.0f), 30.0f, IM_COL32(255, 255, 255, 40));
    D::icon(d, D::Icon::Close, W - 56.0f, 46.0f, 26.0f, D::c().onSurface);
    if (viewerZoom_ > 1.01f) D::text(d, D::S, 48.0f, 30.0f, D::c().onSurface, std::to_string((int)(viewerZoom_ * 100.0f + 0.5f)) + "%");
    if (viewerUrls_.size() > 1) D::textCentered(d, D::S, W * 0.5f, 30.0f, D::c().onSurface, std::to_string(viewerIndex_ + 1) + " / " + std::to_string(viewerUrls_.size()));
    float hx = 40.0f;
    if (viewerUrls_.size() > 1) hx += D::hintChip(d, hx, H - 56.0f, "L R", "Next picture");
    hx += D::hintChip(d, hx, H - 56.0f, "ZL ZR", "Zoom");
    hx += D::hintChip(d, hx, H - 56.0f, "Tap", viewerZoom_ > 1.01f ? "Zoom out" : "Zoom in");
    D::hintChip(d, hx, H - 56.0f, "B", "Close");
}





// ====================================================================================================================
// channels: opening, joining, finding on the rail
// ====================================================================================================================

void AppUi::openChannelById(const std::string& id) {
    if (id.empty()) return;
    if (id != openChannelId_) {
        unreadAnchor_.erase(openChannelId_);   // leaving a channel: its "NEW" divider goes with it
        std::string ack;
        std::lock_guard<std::mutex> l(host_.state().mutex());
        if (host_.state().hasUnreadSince(id, ack)) unreadAnchor_[id] = ack;   // where reading stopped, for the divider and "jump to first unread"
    }
    openChannelId_ = id;
    scroll_ = 0.0f;
    olderRequested_ = false;
    viewDrc_.channel.clear();
    viewTv_.channel.clear();
    selectedMsgId_.clear();
    replyToId_.clear();
    editingMsgId_.clear();
    host_.openChannel(id);
}

// Puts the rail and the sidebar selection on `channelId` (a banner just opened a DM: the sidebar should show it).
void AppUi::focusChannel(const std::string& channelId) {
    std::lock_guard<std::mutex> l(host_.state().mutex());
    const discord::State& st = host_.state();
    const discord::Channel* c = st.channel(channelId);
    if (!c) return;
    int rail = 0;
    if (!c->isDm()) {
        rail = -1;
        for (size_t i = 0; i < st.guilds().size(); i++) if (st.guilds()[i].id == c->guildId) rail = (int)i + 1;
        if (rail < 0) return;
    }
    rail_ = rail;
    int k = 0;
    for (const auto& r : currentRows()) {
        if (r.isCategory) continue;
        if (r.channel->id == channelId) { chan_ = k; break; }
        k++;
    }
    sideEnsure_ = true;
}

// The selected sidebar row: a text channel opens in the chat, a voice channel is joined (what clicking it does in the desktop client).
void AppUi::openSelectedChannel() {
    std::string id;
    bool voiceChannel = false;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        int k = 0;
        for (const auto& r : currentRows()) {
            if (r.isCategory) continue;
            if (k++ == chan_) { id = r.channel->id; voiceChannel = r.channel->type == discord::CT_Voice || r.channel->type == discord::CT_Stage; break; }
        }
    }
    if (id.empty()) return;
    if (voiceChannel) {
        const voice::CallInfo ci = host_.callInfo();
        if (ci.state != voice::CallState::Idle && ci.channelId == id) return;   // already there
        host_.startCall(id);
        return;
    }
    openChannelById(id);
    pane_ = Pane::Messages;
}

static const char* const kQuickReplies[3] = {"GGs!", "Ready up", "Joining VC"};

void AppUi::sendQuick(int index) {
    if (index < 0 || index > 2) return;
    if (openChannelId_.empty()) { toast_ = "Open a channel first"; toastLeft_ = 3.0f; return; }
    host_.sendMessage(openChannelId_, kQuickReplies[index], "");
    scroll_ = 0.0f;
    selectedMsgId_.clear();
}

void AppUi::cycleTvMode() {
    if (host_.callInfo().state == voice::CallState::Idle) {
        tvMode_ = TvMode::Messages;
        toast_ = "Join a voice channel to use the call and stream views";
        toastLeft_ = 3.0f;
        return;
    }
    tvMode_ = tvMode_ == TvMode::Messages ? TvMode::Call : tvMode_ == TvMode::Call ? TvMode::Stream : TvMode::Messages;
}

// ====================================================================================================================
// input
// ====================================================================================================================

const AppUi::Hit* AppUi::hitAt(float x, float y) const {
    for (size_t i = hits_.size(); i-- > 0;) {
        const Hit& h = hits_[i];
        if (x >= h.x0 && x < h.x1 && y >= h.y0 && y < h.y1) return &h;
    }
    return nullptr;
}

bool AppUi::toggleValue(int id) {
    const Prefs p = host_.prefs();
    if (isPluginToggle(id)) {
        const plugins::Registry& reg = host_.pluginRegistry();
        const size_t i = (size_t)(id - SID_PluginBase);
        return i < reg.count() && plugins::Registry::isOn(p.plugins, reg.at(i).id());
    }
    switch (id) {
    case SID_ConsoleIcon: return host_.presenceEnabled();
    case SID_EchoCancel: return p.echoCancel;
    case SID_ReceiveVideo: return p.receiveVideo;
    case SID_BadNetwork: return p.badNetwork;
    case SID_PlaintextToken: return p.allowPlaintextToken;
    case SID_MarkReadDiscord: return p.markReadOnDiscord;
    case SID_CheckUpdates: return p.checkUpdates;
    case SID_NotifyMessages: return p.notifyMessages;
    case SID_SoundNotification: return p.soundNotification;
    case SID_SoundRingtone: return p.soundRingtone;
    case SID_LedMessage: return p.ledMessage;
    case SID_LedCall: return p.ledCall;
    case SID_SdLog: return host_.logging();
    default: return false;
    }
}

void AppUi::flipToggle(int id) {
    Prefs p = host_.prefs();
    if (isPluginToggle(id)) {
        const plugins::Registry& reg = host_.pluginRegistry();
        const size_t i = (size_t)(id - SID_PluginBase);
        if (i >= reg.count()) return;
        const std::string pid = reg.at(i).id();
        const bool on = plugins::Registry::isOn(p.plugins, pid);
        if (!on && reg.at(i).warning() && warnArmId_ != id) {   // a plugin with a warning needs a second press
            warnArmId_ = id;
            warnArm_ = 6.0f;
            return;
        }
        warnArmId_ = 0;
        p.plugins[pid] = !on;
        host_.setPrefs(p);
        return;
    }
    if (id == SID_ConsoleIcon && !host_.presenceEnabled() && !(warnArmId_ == id && warnArm_ > 0.0f)) {   // turning it on: ask again
        warnArmId_ = id;
        warnArm_ = 6.0f;
        return;
    }
    warnArmId_ = 0;
    switch (id) {
    case SID_ConsoleIcon: host_.setPresenceEnabled(!host_.presenceEnabled()); return;
    case SID_SdLog: host_.setLogging(!host_.logging()); return;
    case SID_EchoCancel: p.echoCancel = !p.echoCancel; break;
    case SID_ReceiveVideo: p.receiveVideo = !p.receiveVideo; break;
    case SID_BadNetwork: p.badNetwork = !p.badNetwork; break;
    case SID_PlaintextToken: p.allowPlaintextToken = !p.allowPlaintextToken; break;
    case SID_MarkReadDiscord: p.markReadOnDiscord = !p.markReadOnDiscord; break;
    case SID_CheckUpdates: p.checkUpdates = !p.checkUpdates; break;
    case SID_NotifyMessages: p.notifyMessages = !p.notifyMessages; break;
    case SID_SoundNotification: p.soundNotification = !p.soundNotification; break;
    case SID_SoundRingtone: p.soundRingtone = !p.soundRingtone; break;
    case SID_LedMessage: p.ledMessage = !p.ledMessage; break;
    case SID_LedCall: p.ledCall = !p.ledCall; break;
    default: return;
    }
    host_.setPrefs(p);
}

int AppUi::sliderMax(int id) const {
    return id == SID_SoundVolume || id == SID_BgOpacity || id == SID_PanelOpacity || id == SID_PickS || id == SID_PickV ? 100 : id == SID_PickH ? 360 : id == SID_MixerUser ? 200 : 300;
}

int AppUi::sliderValue(int id) {
    const Prefs p = host_.prefs();
    switch (id) {
    case SID_MicVolume: return p.micVolume;
    case SID_OutputVolume: return p.outputVolume;
    case SID_SoundVolume: return p.soundVolume;
    case SID_BgOpacity: return theme_.bgOpacity;
    case SID_PanelOpacity: return theme_.panelOpacity;
    case SID_PickH: return (int)(pickH_ * 360.0f + 0.5f);
    case SID_PickS: return (int)(pickS_ * 100.0f + 0.5f);
    case SID_PickV: return (int)(pickV_ * 100.0f + 0.5f);
    default: return 0;
    }
}

void AppUi::stepSlider(int id, int dir) {
    if (id == SID_MixerUser) return;
    if (id == SID_BgOpacity || id == SID_PanelOpacity || id == SID_PickH || id == SID_PickS || id == SID_PickV) {
        applySlider(id, "", (float)(sliderValue(id) + dir * (id == SID_PickH ? 10 : 5)) / (float)sliderMax(id));
        return;
    }
    Prefs p = host_.prefs();
    const int step = id == SID_SoundVolume ? 5 : 10;
    int* v = id == SID_MicVolume ? &p.micVolume : id == SID_OutputVolume ? &p.outputVolume : id == SID_SoundVolume ? &p.soundVolume : nullptr;
    if (!v) return;
    *v = std::max(0, std::min(sliderMax(id), *v + dir * step));
    host_.setPrefs(p);
}

void AppUi::applySlider(int id, const std::string& user, float f) {
    f = std::max(0.0f, std::min(1.0f, f));
    const int step = id == SID_SoundVolume ? 5 : 5;
    const int value = (int)std::floor(f * (float)sliderMax(id) / (float)step + 0.5f) * step;
    if (id == SID_MixerUser) { host_.setUserVolume(user, value); return; }
    if (id == SID_BgOpacity) { theme_.bgOpacity = value; saveTheme(); return; }
    if (id == SID_PanelOpacity) { theme_.panelOpacity = std::max(20, value); saveTheme(); return; }
    if (id == SID_PickH) { pickH_ = std::min(0.9999f, (float)value / 360.0f); colorApply(); return; }
    if (id == SID_PickS) { pickS_ = (float)value / 100.0f; colorApply(); return; }
    if (id == SID_PickV) { pickV_ = (float)value / 100.0f; colorApply(); return; }
    Prefs p = host_.prefs();
    if (id == SID_MicVolume) p.micVolume = value;
    else if (id == SID_OutputVolume) p.outputVolume = value;
    else if (id == SID_SoundVolume) p.soundVolume = value;
    else return;
    host_.setPrefs(p);
}

std::vector<SettingsItem> AppUi::settingsItemsNow() {
    if (settingsPage_ == kPluginsPage) return pluginItems(host_.pluginRegistry());
    if (settingsPage_ == kLedPage) return ledPageItems();
    if (settingsPage_ == kVoicePluginPage) return voiceItems();
    if (settingsPage_ == kAdvancedPage) {
        std::vector<SettingsItem> v = settingsItems(settingsPage_);
        aboutLabel_ = std::string("DiiscordU ") + dcu::version();
        aboutHint_ = std::string("Built ") + dcu::buildTime();
        v.push_back({SI_Button, SID_About, aboutLabel_.c_str(), aboutHint_.c_str()});   // information only: A does nothing
        const UpdateInfo u = host_.updateInfo();
        switch (u.state) {
        case UpdateInfo::Checking:
            updateLabel_ = "Checking for updates...";
            updateHint_ = "Asking github.com.";
            break;
        case UpdateInfo::UpToDate:
            updateLabel_ = "Check for updates now";
            updateHint_ = "You have the latest version.";
            break;
        case UpdateInfo::Available:
            updateLabel_ = "Update available: " + u.latest;
            updateHint_ = "Download it from github.com/antu2010/DiiscordU/releases and install it yourself. Press A to check again.";
            break;
        case UpdateInfo::Failed:
            updateLabel_ = "Check for updates now";
            updateHint_ = "Could not check: " + u.error;
            break;
        default:
            updateLabel_ = "Check for updates now";
            updateHint_ = "Looks at github.com for a newer release. Nothing is downloaded.";
            break;
        }
        v.push_back({SI_Button, SID_CheckNow, updateLabel_.c_str(), updateHint_.c_str()});
        return v;
    }
    if (settingsPage_ != 0) return settingsItems(settingsPage_);
    acct_ = host_.accounts();
    acctLabels_.clear();
    for (const AccountInfo& a : acct_) acctLabels_.push_back(a.name);
    return settingsItems(settingsPage_, acctLabels_);
}

void AppUi::activateButton(int id) {
    if (id == SID_AddAccount) {
        settingsOpen_ = false;
        host_.addAccount();           // keeps every saved account; the sign-in screen adds the new one
        openChannelId_.clear();
        rail_ = chan_ = 0;
        return;
    }
    if (isAccountButton(id)) {
        const size_t i = (size_t)(id - SID_AccountBase);
        if (i >= acct_.size()) return;
        if (acct_[i].current) { toast_ = "You are already using this account"; toastLeft_ = 2.5f; return; }
        settingsOpen_ = false;
        host_.switchAccount((int)i);
        openChannelId_.clear();
        rail_ = chan_ = 0;
        return;
    }
    switch (id) {
    case SID_LogOut:
        if (logoutArm_ > 0.0f) {
            logoutArm_ = 0.0f;
            settingsOpen_ = false;
            host_.logout();
            openChannelId_.clear();
            rail_ = chan_ = 0;
        } else {
            logoutArm_ = 3.0f;   // a second press within three seconds
        }
        break;
    case SID_Reconnect: settingsOpen_ = false; host_.reconnect(); break;
    case SID_CheckNow: host_.checkForUpdates(); break;
    case SID_VoicePlugin:
        if (host_.voicePlugin().enabled) host_.voicePluginStart(VoiceAction::Disable);
        else if (!host_.voicePlugin().installed) host_.voicePluginStart(VoiceAction::Enable);   // (says what is missing)
        else voiceCard_ = VoiceCard::ConfirmEnable;
        break;
    case SID_AudioBridge: voiceCard_ = VoiceCard::ConfirmUpdate; break;
    case SID_VoiceHelp: voiceCard_ = VoiceCard::Help; break;
    case SID_TestDing: host_.testSound(false); break;
    case SID_TestRing: host_.testSound(true); break;
    case SID_LedMessagePreset: case SID_LedCallPreset: {
        Prefs p = host_.prefs();
        int& v = id == SID_LedMessagePreset ? p.ledMessagePreset : p.ledCallPreset;
        v = (v + 1) % led::kPresetCount;
        host_.setPrefs(p);
        if (led::hardwareSlot(v) >= 0) host_.ledPreviewPreset(v);
        else host_.ledPreview(led::presetPattern(v, p.ledCustom));
        break;
    }
    case SID_LedEdit: openLedEditor(); break;
    case SID_LedTestMessage: case SID_LedTestCall: {
        const Prefs p = host_.prefs();
        const int pr = id == SID_LedTestMessage ? p.ledMessagePreset : p.ledCallPreset;
        if (led::hardwareSlot(pr) >= 0) host_.ledPreviewPreset(pr);
        else host_.ledPreview(led::presetPattern(pr, p.ledCustom));
        toast_ = "Playing on the Home button";
        toastLeft_ = 2.0f;
        break;
    }
    default: break;
    }
}

void AppUi::onHit(const Hit& h) {
    switch (h.kind) {
    case HitRail: selectRail(h.a); pane_ = Pane::Channels; break;
    case HitChannel: chan_ = h.a; pane_ = Pane::Channels; sideEnsure_ = false; openSelectedChannel(); break;
    case HitSettings: settingsOpen_ = true; settingsSel_ = 0; break;
    case HitMic: {
        const voice::CallInfo ci = host_.callInfo();
        if (ci.state == voice::CallState::Idle) { toast_ = "Join a voice channel to use the microphone"; toastLeft_ = 2.5f; }
        else host_.setCallMuted(!ci.muted);
        break;
    }
    case HitDeaf: {
        const voice::CallInfo ci = host_.callInfo();
        if (ci.state == voice::CallState::Idle) { toast_ = "Join a voice channel first"; toastLeft_ = 2.5f; }
        else host_.setCallDeafened(!ci.deafened);
        break;
    }
    case HitCamera: {
        const voice::CallInfo ci = host_.callInfo();
        if (ci.state != voice::CallState::Active) { toast_ = "Join a voice channel first"; toastLeft_ = 2.5f; }
        else if (host_.cameraOn()) host_.setCallCamera(false);
        else host_.setCallCamera(true);    // a failure to start shows on the button
        break;
    }
    case HitLeave: host_.endCall(); break;
    case HitGoLive:
        if (host_.streaming()) host_.setStreaming(false);
        else { host_.setStreaming(true); toast_ = "Going live isn't available on the Wii U yet"; toastLeft_ = 3.0f; }
        break;
    case HitMixer: mixerOpen_ = true; mixerSel_ = 0; break;
    case HitWatch: watchOpen_ = true; watchSel_ = 0; break;
    case HitWatchCard: toggleCamera(h.s); break;
    case HitWatchStream: toggleStream(h.s); break;
    case HitTvMode: cycleTvMode(); break;
    case HitMarkRead: markReadHere(); break;
    case HitJump: jumpToUnread(); break;
    case HitNewest: scroll_ = 0.0f; jumpChannel_.clear(); selectedMsgId_.clear(); break;
    case HitCallView: openCallView(); break;
    case HitCallBack: if (callFocus_.empty()) closeCallView(); else focusTile(""); break;
    case HitCallTile: focusTile(h.s == callFocus_ ? std::string() : h.s); callSel_ = h.a; break;
    case HitCallMode: cycleTvMode(); break;
    case HitAppRow: appSel_ = h.a; activateAppRow(h.a, h.s == "L" ? -1 : h.s == "R" ? 1 : 0); break;
    case HitPreset: appSel_ = 1; theme_.applyPreset(h.a); saveTheme(); break;
    case HitSegment: appSel_ = h.a >> 8; { const int row = h.a >> 8, idx = h.a & 0xFF; if (row == 0) { theme_.mode = idx; saveTheme(); } } break;
    case HitSwatch: {   // a quick colour in the picker
        theme::Rgb8 c;
        if (theme::parseHex(h.s, c)) { const theme::Hsv hv = theme::toHsv(c); pickH_ = hv.h; pickS_ = hv.s; pickV_ = hv.v; colorApply(); }
        break;
    }
    case HitPickDone: colorOpen_ = false; break;
    case HitPickReset: if (colorTarget_ >= 0) { theme_.custom[colorTarget_] = false; saveTheme(); colorOpen_ = false; } else { theme_.applyPreset(0); saveTheme(); colorOpen_ = false; } break;
    case HitPickAuto: if (colorTarget_ == kPickAccent2) { theme_.setAccent2(theme::autoSecond(theme_.accent)); saveTheme(); openColorPicker(kPickAccent2); } break;
    case HitPickHex: {
        std::string out;
        if (host_.prompt(u"Colour (#RRGGBB)", theme::toHex(colorTarget_ == kPickAccent ? theme_.accent : colorTarget_ == kPickAccent2 ? theme_.accent2 : theme_.color[colorTarget_]), false, out)) {
            theme::Rgb8 c;
            if (theme::parseHex(out, c)) { const theme::Hsv hv = theme::toHsv(c); pickH_ = hv.h; pickS_ = hv.s; pickV_ = hv.v; colorApply(); }
            else { toast_ = "That is not a colour. Use six hex digits, like #5865F2"; toastLeft_ = 4.0f; }
        }
        break;
    }
    case HitCall: if (!callChannelForButton_.empty()) host_.startCall(callChannelForButton_); break;
    case HitQuick: sendQuick(h.a); break;
    case HitComposer: case HitSend: compose(); break;
    case HitAttach: openAttach(); break;
    case HitAttachBack: closeAttach(); break;
    case HitAttachRow: if (attachMode_ == AttachMode::Menu) attachActivateMenu(h.a); break;
    case HitAttachShot: if (attachMode_ == AttachMode::Shots) attachPick(h.a); break;
    case HitAttachSend: if (attachMode_ == AttachMode::Preview) attachSend(); break;
    case HitEmoji: if (!openChannelId_.empty()) openEmojiPicker(""); break;
    case HitClose:
        if (h.a == 1) { replyToId_.clear(); editingMsgId_.clear(); }
        else if (h.a == 2) { settingsOpen_ = false; logoutArm_ = 0.0f; }
        else if (h.a == 3) mixerOpen_ = false;
        else if (h.a == 4) watchOpen_ = false;
        else if (h.a == 5) closeProfile();
        break;
    case HitProfile: openProfile(); break;
    case HitProfileRow: activateProfileRow(h.a); break;
    case HitVoiceYes: voiceCardAnswer(true); break;
    case HitVoiceNo: voiceCardAnswer(false); break;
    case HitSettingsPage: settingsPage_ = h.a; settingsSel_ = 0; logoutArm_ = 0.0f; warnArmId_ = 0; break;
    case HitToggle: flipToggle(h.a); break;
    case HitLedRow: ledEdit(0, h.a, 0); break;
    case HitLedToggle: ledEdit(1, h.a, 0); break;
    case HitLedAdj: ledEdit(2, h.a, h.s == "-" ? -1 : 1); break;
    case HitLedAdd: ledEdit(3, ledSel_, 0); break;
    case HitLedDel: ledEdit(4, ledSel_, 0); break;
    case HitLedDone: ledEdit(5, 0, 0); break;
    case HitButton: activateButton(h.a); break;
    case HitMuteUser: host_.setUserMuted(h.s, !host_.userMuted(h.s)); break;
    default: break;
    }
}

void AppUi::onDesktopTap(float x, float y) {
    if (const Hit* h = hitAt(x, y)) onHit(*h);
}

void AppUi::updateSliderTouch(const input::State& in) {
    if (sliderActive_ < 0) return;
    if (in.touched) {
        const float span = std::max(1.0f, sliderX1_ - sliderX0_);
        applySlider(sliderActive_, sliderUser_, (in.touchX - sliderX0_) / span);
    }
}

// Press, drag and release for everything that is touched. `lists` = the chat and the sidebar are live (no overlay on top).
void AppUi::updateTouch(const input::State& in, float dt, bool lists) {
    const bool press = in.touched && !wasTouched_;
    const bool release = !in.touched && wasTouched_;
    if (press) {
        touchStartX_ = in.touchX;
        touchStartY_ = in.touchY;
        touchDragging_ = false;
        touchRegion_ = 0;
        const Hit* h = hitAt(in.touchX, in.touchY);
        if (h && h->kind == HitSlider) {
            touchRegion_ = 3;
            sliderActive_ = h->a;
            sliderUser_ = h->s;
            sliderX0_ = h->sx0;
            sliderX1_ = h->sx1;
        } else if (settingsOpen_ && settingsPage_ == kAppearancePage && !colorOpen_ && in.touchX >= 330.0f && in.touchY >= 104.0f && in.touchY < H - 74.0f) {
            touchRegion_ = 5;   // a list of rows: drag scrolls, a tap presses
            sideDragLastY_ = in.touchY;
        } else if (lists) {
            const float bottom = messagesBottom();
            const bool inChat = in.touchX >= mv_->x0 - 20.0f && in.touchX <= mv_->x1 + 10.0f && in.touchY >= mv_->y0 && in.touchY < bottom;
            const float listBottom = host_.callInfo().state != voice::CallState::Idle ? VOICE_Y0 : USER_Y0;
            const bool inSide = in.touchX >= SIDE_X0 && in.touchX < SIDE_X1 && in.touchY >= SIDE_LIST_Y0 && in.touchY < listBottom;
            if (h && h->kind != HitChannel && h->kind != HitNone) touchRegion_ = 0;   // a button sitting over a list wins
            else if (inChat) touchRegion_ = 1;
            else if (inSide) { touchRegion_ = 2; sideDragLastY_ = in.touchY; }
        }
    }
    if (touchRegion_ == 3) {
        updateSliderTouch(in);
    } else if (touchRegion_ == 1) {
        updateMessagesTouch(in, dt);
    } else if (touchRegion_ == 5) {
        if (in.touched) {
            if (!touchDragging_ && std::fabs(in.touchY - touchStartY_) > 12.0f) touchDragging_ = true;
            if (touchDragging_) appScroll_ -= in.touchY - sideDragLastY_;
            sideDragLastY_ = in.touchY;
        } else if (release && !touchDragging_) {
            onDesktopTap(touchStartX_, touchStartY_);
        }
    } else if (touchRegion_ == 2) {
        if (in.touched) {
            if (!touchDragging_ && std::fabs(in.touchY - touchStartY_) > 12.0f) touchDragging_ = true;
            if (touchDragging_) { sideScroll_ -= in.touchY - sideDragLastY_; sideEnsure_ = false; }
            sideDragLastY_ = in.touchY;
        } else if (release && !touchDragging_) {
            onDesktopTap(touchStartX_, touchStartY_);
        }
    } else if (release) {
        onDesktopTap(touchStartX_, touchStartY_);
    }
    if (!in.touched) { touchRegion_ = 0; sliderActive_ = -1; }
}

bool AppUi::updateCall(const input::State& in) {
    const voice::CallInfo ci = host_.callInfo();
    const bool inCall = ci.state != voice::CallState::Idle;
    const bool free = !settingsOpen_ && !mixerOpen_ && !watchOpen_ && !profileOpen_ && attachMode_ == AttachMode::None && overlay_ == Overlay::None;
    // L + R together: answer a ringing call, hang up the current one, or start a call in the open DM.
    if (free && (in.trigger & (pad::L | pad::R)) && (in.hold & pad::L) && (in.hold & pad::R)) {
        if (inCall) { host_.endCall(); return true; }
        if (host_.incomingCall().ringing()) { host_.answerCall(true); return true; }
        if (!callChannelForButton_.empty()) { host_.startCall(callChannelForButton_); return true; }
    }
    return false;
}

// The banner at the top of the GamePad: an incoming call (until it is answered or stops ringing) or a message (a few seconds).
bool AppUi::updateNotice(const input::State& in, float dt) {
    const voice::IncomingCall inc = host_.incomingCall();
    const bool inCall = host_.callInfo().state != voice::CallState::Idle;
    if (inc.ringing() && !inCall) {
        if (noticeKind_ != 2) { noticeKind_ = 2; noticeLeft_ = 1e9f; }
    } else if (noticeKind_ == 2) {
        noticeKind_ = 0;
    }
    if (noticeKind_ != 2) {
        Notice n;
        if (noticeKind_ == 0 && host_.takeNotice(n)) { notice_ = n; noticeKind_ = 1; noticeLeft_ = 6.0f; }
        else if (noticeKind_ == 1) { noticeLeft_ -= dt; if (noticeLeft_ <= 0.0f) noticeKind_ = 0; }
    }
    if (noticeKind_ == 0) return false;

    auto accept = [&] {
        if (noticeKind_ == 2) host_.answerCall(true);
        else { focusChannel(notice_.channelId); openChannelById(notice_.channelId); pane_ = Pane::Messages; }
        noticeKind_ = 0;
    };
    auto decline = [&] {
        if (noticeKind_ == 2) host_.answerCall(false);
        noticeKind_ = 0;
    };
    // buttons
    if (in.trigger & pad::A) { accept(); return true; }
    if (in.trigger & pad::B) { decline(); return true; }
    // touch on the banner: it owns the touch from the press to the release
    const bool press = in.touched && !wasTouched_;
    const bool release = !in.touched && wasTouched_;
    if (press) {
        const Hit* h = hitAt(in.touchX, in.touchY);
        if (h && (h->kind == HitNoticeYes || h->kind == HitNoticeNo || h->kind == HitNoticeBody)) {
            touchRegion_ = 4;
            touchStartX_ = in.touchX;
            touchStartY_ = in.touchY;
            return true;
        }
    }
    if (touchRegion_ == 4) {
        if (release) {
            touchRegion_ = 0;
            const Hit* h = hitAt(touchStartX_, touchStartY_);
            if (h && h->kind == HitNoticeYes) accept();
            else if (h && h->kind == HitNoticeNo) decline();
            else if (h && h->kind == HitNoticeBody && noticeKind_ == 1) accept();
        }
        return true;
    }
    return false;
}

void AppUi::updateMixer(const input::State& in, float dt) {
    (void)dt;
    const uint32_t t = in.trigger;
    std::vector<std::string> others;
    for (const voice::Participant& p : host_.callInfo().participants) if (!p.self) others.push_back(p.userId);
    if (others.empty()) mixerSel_ = 0;
    else mixerSel_ = std::max(0, std::min((int)others.size() - 1, mixerSel_));
    if (t & (pad::B | pad::Y)) { mixerOpen_ = false; return; }
    if (others.empty()) return;
    if (t & kUp) mixerSel_ = std::max(0, mixerSel_ - 1);
    if (t & kDown) mixerSel_ = std::min((int)others.size() - 1, mixerSel_ + 1);
    const std::string& u = others[(size_t)mixerSel_];
    if (t & kLeft) host_.setUserVolume(u, std::max(0, host_.userVolume(u) - 10));
    if (t & kRight) host_.setUserVolume(u, std::min(200, host_.userVolume(u) + 10));
    if (t & pad::A) host_.setUserMuted(u, !host_.userMuted(u));
}

std::vector<SettingsItem> AppUi::voiceItems() {
    const VoicePluginView v = host_.voicePlugin();
    const std::string restart = v.needsRestart ? " (restart the console)" : "";
    voiceLabels_[0] = std::string("Voice calls in games: ") + (!v.installed ? "not installed" : v.enabled ? "On" : "Off") + restart;
    voiceHints_[0] = "The DiiscordU Voice plugin. A: switch it (asks first).";
    voiceLabels_[1] = "AudioBridge module: " + (!v.bridgePresent ? std::string("not installed") : v.bridgeTag.empty() ? std::string("installed") : v.bridgeTag);
    voiceHints_[1] = "Experimental. A: download the latest version and replace it.";
    voiceLabels_[2] = std::string("Other AudioBridge plugins: ") + (v.othersOn.empty() ? "all off" : "on");
    voiceHints_[2] = v.othersOn.empty() ? "They have to be off while voice in games is on." : "On now: " + v.othersOn;
    return {{SI_Button, SID_VoicePlugin, voiceLabels_[0].c_str(), voiceHints_[0].c_str()},
            {SI_Button, SID_AudioBridge, voiceLabels_[1].c_str(), voiceHints_[1].c_str()},
            {SI_Button, SID_VoiceOthers, voiceLabels_[2].c_str(), voiceHints_[2].c_str()},
            {SI_Button, SID_VoiceHelp, "How it works", "What turning it on does, and what to watch out for."}};
}

void AppUi::voiceCardAnswer(bool yes) {
    const VoiceCard card = voiceCard_;
    voiceCard_ = VoiceCard::None;
    if (card == VoiceCard::Busy) { host_.voicePluginCancel(); return; }
    if (!yes || (card != VoiceCard::ConfirmEnable && card != VoiceCard::ConfirmUpdate)) return;
    host_.voicePluginStart(card == VoiceCard::ConfirmEnable ? VoiceAction::Enable : VoiceAction::UpdateBridge);
    if (host_.voicePluginBusy()) voiceCard_ = VoiceCard::Busy;
}

bool AppUi::updateVoiceCard(const input::State& in) {
    if (voiceCard_ == VoiceCard::None || voiceCard_ == VoiceCard::Busy) {
        VoiceMessage m;
        if (host_.takeVoiceMessage(m)) { voiceMessage_ = m; voiceCard_ = VoiceCard::Result; return true; }   // (this press is not for it)
        if (voiceCard_ == VoiceCard::Busy && !host_.voicePluginBusy()) voiceCard_ = VoiceCard::None;
        if (voiceCard_ == VoiceCard::None) return false;
    }
    if (in.trigger & pad::A) { if (voiceCard_ != VoiceCard::Busy) voiceCardAnswer(true); }
    else if (in.trigger & pad::B) voiceCardAnswer(false);
    return true;
}

void AppUi::updateSettings(const input::State& in, float dt) {
    (void)dt;
    const uint32_t t = in.trigger;
    if (t & (pad::B | pad::PLUS)) { settingsOpen_ = false; logoutArm_ = 0.0f; return; }
    if (t & pad::L) { settingsPage_ = (settingsPage_ + kSettingsPageCount - 1) % kSettingsPageCount; settingsSel_ = 0; logoutArm_ = 0.0f; warnArmId_ = 0; }
    if (t & pad::R) { settingsPage_ = (settingsPage_ + 1) % kSettingsPageCount; settingsSel_ = 0; logoutArm_ = 0.0f; warnArmId_ = 0; }
    if (settingsPage_ == kAppearancePage) { updateAppearance(in, dt); return; }
    const auto items = settingsItemsNow();
    settingsSel_ = std::max(0, std::min((int)items.size() - 1, settingsSel_));
    const int selBefore = settingsSel_;
    if (t & kUp) settingsSel_ = std::max(0, settingsSel_ - 1);
    if (t & kDown) settingsSel_ = std::min((int)items.size() - 1, settingsSel_ + 1);
    if (settingsSel_ != selBefore) warnArmId_ = 0;   // moving away cancels a pending warning
    const SettingsItem& it = items[(size_t)settingsSel_];
    if (it.kind == SI_Slider) {
        if (t & kLeft) stepSlider(it.id, -1);
        if (t & kRight) stepSlider(it.id, +1);
    }
    if (t & pad::A) {
        if (it.kind == SI_Toggle) flipToggle(it.id);
        else if (it.kind == SI_Button) activateButton(it.id);
    }
}

void AppUi::updateMain(const input::State& in, float dt) {
    const uint32_t t = in.trigger;
    if (updateNotice(in, dt)) return;
    if (updateVoiceCard(in)) { updateTouch(in, dt, false); return; }

    if (settingsOpen_) {
        if (colorOpen_) updateColorPicker(in, dt);
        else if (ledEditOpen_) updateLedEditor(in, dt);
        else updateSettings(in, dt);
        updateTouch(in, dt, false);
        return;
    }
    if (overlay_ != Overlay::None) { updateOverlay(in, dt); return; }
    if (attachMode_ != AttachMode::None) { updateAttach(in, dt); updateTouch(in, dt, false); return; }
    if (profileOpen_) { updateProfile(in, dt); updateTouch(in, dt, false); return; }
    if (mixerOpen_) { updateMixer(in, dt); updateTouch(in, dt, false); return; }
    if (watchOpen_) { updateWatch(in, dt); updateTouch(in, dt, false); return; }
    if (callViewOpen_) { updateCallView(in, dt); updateTouch(in, dt, false); return; }

    const voice::CallInfo ci = host_.callInfo();
    const bool inCall = ci.state != voice::CallState::Idle;

    if (t & pad::PLUS) { settingsOpen_ = true; settingsSel_ = 0; return; }
    if (t & pad::MINUS) cycleTvMode();
    if (t & pad::Y) {
        if (inCall) { mixerOpen_ = true; mixerSel_ = 0; }
        else openProfile();   // outside a call Y opens your profile: status and custom status
    }
    if (t & pad::X) compose();
    // L: mark the open server (or the DMs) as read. R: jump to the first unread message / channel; during a call, R in the lists opens the call
    // on the GamePad instead (the call view has the Watch panel one tap away). With a message selected L and R keep their reaction jobs.
    if ((t & pad::L) && (pane_ != Pane::Messages || selectedMsgId_.empty())) markReadHere();
    if ((t & pad::R) && (pane_ != Pane::Messages || selectedMsgId_.empty())) {
        if (inCall && pane_ != Pane::Messages) openCallView();
        else jumpToUnread();
    }

    // Scrolling the messages: right stick, ZL / ZR for a page. Any of these drops the message cursor (the player asked to look at
    // something else), the way scrolling a feed deselects things on a phone.
    float v = 0.0f;
    if (in.hold & pad::STICK_R_UP) v += 1.0f;
    if (in.hold & pad::STICK_R_DOWN) v -= 1.0f;
    if (v != 0.0f) { scroll_ += v * dt * 760.0f; selectedMsgId_.clear(); }
    if (t & pad::ZL) { scroll_ += mv_->viewH * 0.8f; selectedMsgId_.clear(); }
    if (t & pad::ZR) { scroll_ -= mv_->viewH * 0.8f; selectedMsgId_.clear(); }

    updateTouch(in, dt, true);

    const int up = nav(in, kUp, dt, 0), down = nav(in, kDown, dt, 1);
    int railCount;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        railCount = 1 + (int)host_.state().guilds().size();
    }
    if (pane_ == Pane::Rail) {
        const int n = rail_ + down - up;
        if (n != rail_) selectRail(std::max(0, std::min(railCount - 1, n)));
        if (t & (pad::A | kRight)) pane_ = Pane::Channels;
    } else if (pane_ == Pane::Channels) {
        if (up || down) moveChannelSelection(down - up);
        if (t & kLeft) pane_ = Pane::Rail;
        if (t & pad::B) pane_ = Pane::Rail;
        if (t & kRight) pane_ = Pane::Messages;
        if (t & pad::A) openSelectedChannel();
    } else {
        if (up) { moveMessageCursor(-1); scrollToMessage(selectedMsgId_); }
        if (down) { moveMessageCursor(1); scrollToMessage(selectedMsgId_); }
        if ((t & pad::L) && !selectedMsgId_.empty()) quickReact(selectedMsgId_);
        if ((t & pad::R) && !selectedMsgId_.empty()) openEmojiPicker(selectedMsgId_);
        if ((t & pad::A) && !selectedMsgId_.empty()) openActionSheet(selectedMsgId_);
        if (t & kLeft) pane_ = Pane::Channels;
        if (t & pad::B) {
            if (!replyToId_.empty() || !editingMsgId_.empty()) { replyToId_.clear(); editingMsgId_.clear(); }
            else pane_ = Pane::Channels;
        }
    }

    clampScroll();
    // At the very top of what is loaded: ask for older messages, once.
    if (!openChannelId_.empty() && !olderRequested_ && mv_->viewH > 0 && mv_->total > mv_->viewH && scroll_ >= mv_->total - mv_->viewH - 40.0f && mv_->count > 0) {
        olderRequested_ = true;
        host_.loadOlder(openChannelId_);
    }
}

void AppUi::update(const input::State& in, float dt) {
    runTime_ += dt;
    if (in.trigger || in.touched) host_.userActive();
    applyTheme();
    toastLeft_ = std::max(0.0f, toastLeft_ - dt);
    logoutArm_ = std::max(0.0f, logoutArm_ - dt);
    warnArm_ = std::max(0.0f, warnArm_ - dt);
    if (warnArm_ <= 0.0f) warnArmId_ = 0;
    const std::string err = host_.takeError();
    if (!err.empty()) { toast_ = err; toastLeft_ = 5.0f; }
    else {
        const std::string note = host_.takeUpdateNotice();
        if (!note.empty()) { toast_ = note; toastLeft_ = 10.0f; infoToast_ = note; }
    }

    const ConnInfo ci = host_.conn();
    bool ready;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        ready = host_.state().ready();
    }
    if (ci.kind == ConnInfo::SignedOut) {
        const QrInfo q = host_.qr();
        if (q.kind != lastQrKind_) {
            dcu::logf("ui: QR screen state %d -> %d", (int)lastQrKind_, (int)q.kind);
            lastQrKind_ = q.kind;
        }
        if (q.kind != QrInfo::Idle) {
            if (in.trigger & pad::B) host_.cancelQr();
            else if ((in.trigger & pad::A) && q.kind == QrInfo::Failed) host_.startQr();
        } else {
            updateLogin(in);
        }
    } else if (!ready) {
        if (in.trigger & pad::B) host_.logout();
        else if ((in.trigger & pad::A) && ci.kind == ConnInfo::Failed) host_.reconnect();
    } else {
        mv_ = &viewDrc_;
        const bool inCall = host_.callInfo().state != voice::CallState::Idle;
        {   // the TV follows the stream: it shows it as soon as there is one to watch, and goes back to the call when it ends
            const StreamInfo si = host_.streamInfo();
            if (si.state != lastStreamState_) {
                if (si.state == StreamInfo::Starting || si.state == StreamInfo::Watching) tvMode_ = TvMode::Stream;
                else if (tvMode_ == TvMode::Stream && inCall) tvMode_ = TvMode::Call;
                if (si.state == StreamInfo::Failed && !si.error.empty()) { toast_ = "Stream: " + si.error; toastLeft_ = 5.0f; }
                lastStreamState_ = si.state;
            }
            if (!inCall && !wantCams_.empty()) { wantCams_.clear(); host_.watchCameras({}); }
            if (!inCall) watchOpen_ = false;
        }
        if (inCall != wasInCall_) {   // the TV follows the call: it shows it while it runs, and goes back to the messages after
            wasInCall_ = inCall;
            tvMode_ = inCall ? TvMode::Call : TvMode::Messages;
            if (!inCall) mixerOpen_ = false;
        }
        updateJump();
        if (callViewOpen_ && !inCall) closeCallView();
        if (!updateCall(in)) updateMain(in, dt);
    }
    wasTouched_ = in.touched;
    prevHold_ = in.hold;
}


// ====================================================================================================================
// drawing: the two displays and the message list they share
// ====================================================================================================================

void AppUi::drawTv() {
    D::beginFrame();
    mv_ = &viewTv_;
    ImDrawList* d = dl();
    D::background(d);
    const ConnInfo ci = host_.conn();
    bool ready;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        ready = host_.state().ready();
    }
    if (ci.kind == ConnInfo::SignedOut) { if (host_.qr().kind != QrInfo::Idle) drawQr(false); else drawLogin(false); }
    else if (!ready) drawConnecting(false);
    else {
        refreshVideo();
        crumbs_ = mainFrames_ < 4;
        if (crumbs_) crumb("main screen, TV pass " + std::to_string(mainFrames_));
        const bool inCall = host_.callInfo().state != voice::CallState::Idle;
        const TvMode mode = inCall ? tvMode_ : TvMode::Messages;
        if (mode == TvMode::Call) drawTvCall();
        else if (mode == TvMode::Stream) drawTvStream();
        else drawTvMessages();
        if (overlay_ == Overlay::ImageViewer) drawImageViewer();
        mainFrames_++;
        crumbs_ = false;
    }
    drawToast();
}

void AppUi::drawDrc() {
    D::beginFrame();
    mv_ = &viewDrc_;
    ImDrawList* d = dl();
    D::background(d);
    const ConnInfo ci = host_.conn();
    bool ready;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        ready = host_.state().ready();
    }
    hits_.clear();
    if (ci.kind == ConnInfo::SignedOut) { if (host_.qr().kind != QrInfo::Idle) drawQr(true); else drawLogin(true); }
    else if (!ready) drawConnecting(true);
    else {
        refreshVideo();
        crumbs_ = mainFrames_ < 4;
        if (crumbs_) crumb("main screen, GamePad pass " + std::to_string(mainFrames_));
        drawDesktop();
        if (overlay_ == Overlay::ActionSheet) drawActionSheet();
        else if (overlay_ == Overlay::SendPreview) drawSendPreview();
        else if (overlay_ == Overlay::EmojiPicker) drawEmojiPicker();
        else if (overlay_ == Overlay::ImageViewer) drawImageViewer();
        if (callViewOpen_) drawCallView();
        if (mixerOpen_) drawMixer();
        if (watchOpen_) drawWatch();
        if (profileOpen_) drawProfile();
        if (attachMode_ != AttachMode::None) drawAttach();
        if (settingsOpen_) drawSettings();
        if (voiceCard_ != VoiceCard::None) drawVoiceCard();
        drawNotice();
        crumbs_ = false;
    }
    drawToast();
}

void AppUi::drawToast() {
    if (toastLeft_ <= 0.0f || toast_.empty()) return;
    ImDrawList* d = dl();
    const float a = std::min(1.0f, toastLeft_ * 2.0f);
    const std::string t = D::fit(D::S, toast_, 900.0f);
    const float w = D::textSize(D::S, t).x + 64.0f;
    const float x0 = (W - w) * 0.5f, y0 = 556.0f;
    const bool info = !infoToast_.empty() && toast_ == infoToast_;
    const ImU32 bg = info ? D::c().primaryContainer : D::c().errorContainer;
    const ImU32 fg = info ? D::c().onPrimaryContainer : D::c().onErrorContainer;
    D::roundRect(d, x0, y0, x0 + w, y0 + 52.0f, 26.0f, D::alpha(bg, a));
    D::icon(d, info ? D::Icon::Refresh : D::Icon::Alert, x0 + 28.0f, y0 + 26.0f, 22.0f, D::alpha(fg, a));
    D::text(d, D::S, x0 + 50.0f, y0 + 13.0f, D::alpha(fg, a), t);
}

// The message rows of the current MsgView. `interactive`: the GamePad's list (selection, touch hit boxes, the "newest" pill);
// otherwise the TV's read-only cards.
void AppUi::drawMessageList(bool interactive) {
    ImDrawList* d = dl();
    crumb("messages: start");
    std::lock_guard<std::mutex> lock(host_.state().mutex());
    const discord::State& st = host_.state();
    const discord::Channel* ch = openChannelId_.empty() ? nullptr : st.channel(openChannelId_);
    const std::vector<discord::Message>* msgs = ch ? st.messages(ch->id) : nullptr;
    if (interactive) { picHits_.clear(); reactHits_.clear(); }

    const float msgBottom = interactive ? messagesBottom() : mv_->y1;
    mv_->viewH = msgBottom - mv_->y0;
    const float midX = (mv_->x0 + mv_->x1) * 0.5f, midY = (mv_->y0 + msgBottom) * 0.5f;
    if (!ch) {
        D::cookie(d, midX, midY - 50.0f, 70.0f, 9, 0.07f, 0.0f, D::c().secondaryContainer);
        D::icon(d, D::Icon::Chat, midX, midY - 48.0f, 62.0f, D::c().onSecondaryContainer);
        D::textCentered(d, D::L, midX, midY + 40.0f, D::c().onSurface, "Welcome to DiiscordU");
        D::textCentered(d, D::S, midX, midY + 86.0f, D::c().onSurfaceVariant, interactive ? "Pick a server and a channel on the left." : "Pick a channel on the GamePad.");
        return;
    }
    layoutMessages(mv_->textW);
    if (interactive) clampScroll();
    const float maxScrollNow = std::max(0.0f, mv_->total - mv_->viewH);
    float sc;
    if (interactive) {
        sc = std::max(0.0f, std::min(scroll_, maxScrollNow));
    } else {
        // The TV's list is taller than the GamePad's (cards), so the same pixel offset would not be the same place. It follows the
        // GamePad's position proportionally: at the newest message on one, at the newest on the other; half way up, half way up.
        const float padMax = std::max(0.0f, viewDrc_.total - viewDrc_.viewH);
        sc = padMax > 0.0f ? std::min(1.0f, scroll_ / padMax) * maxScrollNow : 0.0f;
    }
    const bool loading = !msgs || host_.channelLoading(ch->id);
    d->PushClipRect(ImVec2(mv_->x0 - 10, mv_->y0), ImVec2(mv_->x1 + 10, msgBottom), true);
    if (loading && (!msgs || msgs->empty())) {
        D::loader(d, midX, midY, 40.0f, D::c().primary);
    } else if (msgs && msgs->empty()) {
        D::textCentered(d, D::M, midX, midY - 14.0f, D::c().onSurfaceVariant, interactive ? "No messages here yet. Press X to say something." : "No messages here yet.");
    }
    const bool presenceOn = host_.presenceEnabled();
    for (const Row& r : mv_->rows) {
        const float top = msgBottom - (mv_->total - r.y) + sc;
        if (top + r.h < mv_->y0 || top > msgBottom) continue;
        if (r.kind == 2) {   // the "NEW" divider: a red line and tag, like the desktop client's
            const float cy = top + r.h * 0.5f;
            d->AddLine(ImVec2(mv_->x0, cy), ImVec2(mv_->x1 - 24.0f, cy), D::alpha(D::c().error, 0.8f), 2.0f);
            const float tw = D::textSize(16.0f, "NEW").x + 22.0f;
            D::roundRect(d, mv_->x1 - 24.0f - tw, cy - 13.0f, mv_->x1 - 24.0f, cy + 13.0f, 13.0f, D::c().error);
            D::textCentered(d, 16.0f, mv_->x1 - 24.0f - tw * 0.5f, cy - 10.0f, D::c().light ? IM_COL32(255, 255, 255, 255) : D::c().onErrorContainer, "NEW");
            continue;
        }
        if (r.kind == 1) {
            const float cy = top + r.h * 0.5f;
            d->AddLine(ImVec2(mv_->x0, cy), ImVec2(mv_->x1 - 24.0f, cy), D::c().surfaceHighest, 2.0f);
            const float tw = D::textSize(D::XS, r.label).x + 36.0f, cx = (mv_->x0 + mv_->x1 - 24.0f) * 0.5f;
            D::pill(d, cx - tw * 0.5f, cy - 16.0f, cx + tw * 0.5f, cy + 16.0f, D::c().surface);
            D::pill(d, cx - tw * 0.5f, cy - 16.0f, cx + tw * 0.5f, cy + 16.0f, D::c().surfaceHigh);
            D::textCentered(d, D::XS, cx, cy - 11.0f, D::c().onSurfaceVariant, r.label);
            continue;
        }
        const discord::Message& m = (*msgs)[r.idx];
        const bool cards = mv_->cards;
        float y = top + (cards ? 14.0f : 0.0f);
        float textY;
        const float ox = (!interactive || !touchSwipeArmed_ || touchTargetId_ != m.id) ? 0.0f : touchDragDx_;
        const bool selected = interactive && m.id == selectedMsgId_;
        if (cards) {
            D::roundRect(d, mv_->x0, top + 4.0f, mv_->x1 - 24.0f, top + r.h - 6.0f, 24.0f, D::c().surfaceContainer);
            D::roundRectOutline(d, mv_->x0, top + 4.0f, mv_->x1 - 24.0f, top + r.h - 6.0f, 24.0f, D::alpha(D::c().outline, 0.45f), 1.5f);
        }
        if (selected) D::roundRect(d, mv_->x0 - 8.0f, top - 2.0f, mv_->x1 + 4.0f, top + r.h - 2.0f, 16.0f, D::alpha(D::c().surfaceHigh, 0.75f));
        if (ox > 4.0f) D::icon(d, D::Icon::Reply, mv_->x0 - 20.0f, top + r.h * 0.5f, 26.0f, D::alpha(D::c().primary, std::min(1.0f, ox / 60.0f)));
        int picIdx = 0;
        const bool hasReply = !m.replyToId.empty() && (!m.replySnippet.empty() || !m.replyAuthor.empty());
        const float nameSize = cards ? (float)D::M : (float)D::S;
        if (!r.grouped) {
            float cy = y + 12.0f;
            if (hasReply) {
                D::icon(d, D::Icon::Reply, mv_->avX + ox, y + 21.0f, 18.0f, D::c().outline);
                const std::string quote = "@" + m.replyAuthor + "  " + m.replySnippet;
                D::text(d, D::XS, mv_->textX, y + 9.0f, D::c().onSurfaceVariant, quote, mv_->textW - 20.0f);
                cy += 28.0f;
            }
            drawUserAvatar(d, mv_->avX + ox, cy + (cards ? 26.0f : 22.0f), cards ? 26.0f : AVATAR_R, m.author);
            const std::string name = D::fit(nameSize, m.author.display(), 420.0f);
            D::text(d, nameSize, mv_->textX + ox, cy, D::nameColor(m.author.id), name, 0.0f, true);
            float tx = mv_->textX + ox + D::textSize(nameSize, name).x + 14.0f;
            auto badge = [&](const char* label, ImU32 bg, ImU32 fg) {
                const float bw = D::textSize(16.0f, label).x + 18.0f;
                D::roundRect(d, tx, cy + 3.0f, tx + bw, cy + 26.0f, 8.0f, bg);
                D::textCentered(d, 16.0f, tx + bw * 0.5f, cy + 5.0f, fg, label);
                tx += bw + 10.0f;
            };
            if (m.author.bot) badge("BOT", D::c().primaryContainer, D::c().onPrimaryContainer);
            else if (presenceOn && m.author.id == st.me().id) badge("CONSOLE", D::alpha(D::c().online, 0.22f), D::c().online);
            std::string flag = m.edited ? "  (edited)" : "";
            if (!m.editedFrom.empty()) {   // message logger: what it said before
                std::string was = m.editedFrom.back();
                for (char& ch : was) if (ch == '\n') ch = ' ';
                if (was.size() > 48) { size_t cut = 48; while (cut > 0 && ((unsigned char)was[cut] & 0xC0) == 0x80) cut--; was = was.substr(0, cut) + "..."; }
                flag = "  (edited, was: " + was + ")";
            }
            if (m.deleted) flag += "  (deleted)";
            const std::string when = (cards ? "Today at " : "") + discord::clockOf(m.timestamp) + flag;
            D::text(d, D::XS, tx, cy + 5.0f, m.deleted ? D::c().error : D::c().outline, when);
            textY = cy + 30.0f;
        } else {
            textY = y + 3.0f;
        }
        const std::string body = m.isSystem() ? m.author.display() + " " + systemLabel(m) : onlyTheEmbedLink(m) ? std::string() : m.text;
        const ImU32 ink = m.isSystem() ? D::c().onSurfaceVariant : D::c().onSurface;
        const float th = D::richHeight(D::M, body, mv_->textW);
        if (th > 0) D::rich(d, D::M, mv_->textX + ox, textY, mv_->textW, ink, body, m.id == selectedMsgId_);
        float ay = textY + th + (th > 0 ? 4.0f : 0.0f);
        for (const discord::Attachment& a : m.attachments) {
            if (a.isImage() && a.width > 0 && a.height > 0) {
                const Fit f = fitInto((float)a.width, (float)a.height, std::min(kImgMaxW, mv_->textW), kImgMaxH);
                const float px = mv_->textX + ox;
                drawPicture(d, px, ay, f.w, f.h, discord::cdn::resized(a.source(), (int)f.w, (int)f.h), 14.0f, a.filename);
                if (interactive && ox == 0.0f) picHits_.push_back({px, ay, px + f.w, ay + f.h, m.id, picIdx, discord::cdn::resized(a.source(), (int)f.w, (int)f.h)});
                picIdx++;
                ay += f.h + 8.0f;
                continue;
            }
            const std::string label = D::fit(D::S, a.filename, 420.0f);
            const float cw = D::textSize(D::S, label).x + 70.0f;
            D::roundRect(d, mv_->textX + ox, ay, mv_->textX + ox + cw, ay + 36.0f, 14.0f, D::c().surfaceHigh);
            D::icon(d, D::Icon::Attach, mv_->textX + ox + 26.0f, ay + 18.0f, 22.0f, D::c().primary);
            D::text(d, D::S, mv_->textX + ox + 50.0f, ay + 6.0f, D::c().onSurface, label);
            ay += kAttachH;
        }
        for (const discord::Embed& e : m.embeds) {
            const EmbedBox box = measureEmbed(e, mv_->textW);
            if (ay + box.h >= mv_->y0 && ay <= msgBottom) drawEmbed(d, e, mv_->textX + ox, ay, m.id, picIdx, interactive && ox == 0.0f);
            if (box.hasImage || box.hasThumb || box.bare) picIdx++;
            ay += box.h + 8.0f;
        }
        if (m.stickerCount > 0) {
            D::roundRect(d, mv_->textX + ox, ay, mv_->textX + ox + 150.0f, ay + 32.0f, 14.0f, D::c().secondaryContainer);
            D::text(d, D::S, mv_->textX + ox + 18.0f, ay + 4.0f, D::c().onSecondaryContainer, "sticker");
            ay += kChipH;
        }
        if (!m.reactions.empty()) drawReactions(d, m, mv_->textX + ox, ay, mv_->textW, selected);
    }
    d->PopClipRect();
    // scroll_ counts up from the NEWEST message (0 = pinned to the bottom); the scrollbar wants the distance from the TOP.
    D::scrollbar(d, mv_->x1 - 4.0f, mv_->y0, msgBottom, mv_->viewH, mv_->total, std::max(0.0f, std::min(maxScrollNow, maxScrollNow - sc)), D::c().outline);
    if (interactive) {   // "N new messages": a pill at the top that jumps to the first unread one (also R)
        const auto an = unreadAnchor_.find(ch->id);
        std::string firstUnread;
        if (an != unreadAnchor_.end() && msgs)
            for (const discord::Message& m : *msgs)
                if (discord::snowflakeLess(an->second, m.id) && m.author.id != st.me().id) { firstUnread = m.id; break; }
        if (!firstUnread.empty()) {
            // visible unless the divider itself is already on screen
            bool dividerVisible = false;
            for (const Row& r : mv_->rows) {
                if (r.kind != 2) continue;
                const float rt = msgBottom - (mv_->total - r.y) + sc;
                dividerVisible = rt + r.h > mv_->y0 + 4.0f && rt < msgBottom;
            }
            if (!dividerVisible) {
                const std::string label = "Jump to first unread";
                const float w = D::textSize(D::XS, label).x + 86.0f, y0 = mv_->y0 + 8.0f;
                D::gradPill(d, midX - w * 0.5f, y0, midX + w * 0.5f, y0 + 40.0f, true);
                D::icon(d, D::Icon::Jump, midX - w * 0.5f + 26.0f, y0 + 20.0f, 20.0f, D::c().onGrad);
                D::text(d, D::XS, midX - w * 0.5f + 46.0f, y0 + 20.0f - D::XS * 0.5f - 1.0f, D::c().onGrad, label, 0.0f, true);
                hit(midX - w * 0.5f, y0, midX + w * 0.5f, y0 + 40.0f, HitJump);
            }
        }
    }
    if (interactive && sc > 60.0f) {   // a way back to the newest
        D::pill(d, midX - 130.0f, msgBottom - 52.0f, midX + 130.0f, msgBottom - 8.0f, D::c().secondaryContainer);
        D::textCentered(d, D::S, midX, msgBottom - 45.0f, D::c().onSecondaryContainer, "Scroll to newest");
        hit(midX - 130.0f, msgBottom - 52.0f, midX + 130.0f, msgBottom - 8.0f, HitNewest);
    }
}


// ====================================================================================================================
// video: who is on camera, what we watch
// ====================================================================================================================

void AppUi::refreshVideo() {
    cams_ = host_.cameras();
    streamNow_ = host_.streamInfo();
    streamers_.clear();
    const voice::CallInfo ci = host_.callInfo();
    if (ci.state == voice::CallState::Idle) return;
    std::lock_guard<std::mutex> l(host_.state().mutex());
    for (const discord::VoiceMember& m : host_.state().voiceMembers(ci.channelId))
        if (m.selfStream && m.user.id != host_.state().me().id) streamers_.push_back(m.user.id);
}

const CameraInfo* AppUi::cameraOf(const std::string& userId) const {
    for (const CameraInfo& c : cams_) if (c.userId == userId) return &c;
    return nullptr;
}

bool AppUi::isStreamer(const std::string& userId) const {
    for (const std::string& s : streamers_) if (s == userId) return true;
    return false;
}

void AppUi::toggleCamera(const std::string& userId) {
    if (userId.empty() || !cameraOf(userId)) return;      // no camera, nothing to watch
    if (wantCams_.count(userId)) {
        wantCams_.erase(userId);
    } else {
        int active = 0;
        for (const std::string& u : wantCams_) if (cameraOf(u)) active++;
        if (active >= host_.maxCameras()) {
            toast_ = "The console can show " + std::to_string(host_.maxCameras()) + " cameras at once";
            toastLeft_ = 3.0f;
            return;
        }
        wantCams_.insert(userId);
    }
    host_.watchCameras(std::vector<std::string>(wantCams_.begin(), wantCams_.end()));
}

void AppUi::toggleStream(const std::string& streamerId) {
    const StreamInfo si = host_.streamInfo();
    const bool on = (si.state == StreamInfo::Starting || si.state == StreamInfo::Watching) && si.streamerId == streamerId;
    if (on) { host_.watchStream(""); return; }
    host_.watchStream(streamerId);        // one stream at a time: this replaces any other
    tvMode_ = TvMode::Stream;
}

bool AppUi::drawVideoFit(ImDrawList* d, const VideoView& v, float x0, float y0, float x1, float y1, float rounding) {
    if (!v.tex || v.w <= 0 || v.h <= 0) return false;
    const float bw = x1 - x0, bh = y1 - y0;
    const float s = std::min(bw / (float)v.w, bh / (float)v.h);
    const float w = (float)v.w * s, h = (float)v.h * s;
    const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
    D::roundRect(d, x0, y0, x1, y1, rounding, IM_COL32(0, 0, 0, 255));
    d->AddImageRounded((ImTextureID)v.tex, ImVec2(cx - w * 0.5f, cy - h * 0.5f), ImVec2(cx + w * 0.5f, cy + h * 0.5f), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE,
                       (w >= bw - 1.0f && h >= bh - 1.0f) ? rounding : 0.0f);
    return true;
}

void AppUi::updateWatch(const input::State& in, float dt) {
    (void)dt;
    const uint32_t t = in.trigger;
    if (t & (pad::B | pad::PLUS)) { watchOpen_ = false; return; }
    std::vector<std::string> people;
    for (const voice::Participant& p : host_.callInfo().participants) if (!p.self) people.push_back(p.userId);
    const int S = (int)streamers_.size(), P = (int)people.size(), total = S + P;
    if (total == 0) return;
    watchSel_ = std::max(0, std::min(total - 1, watchSel_));
    const int cols = 4;
    if (watchSel_ < S) {                       // the streams are one row
        if (t & kLeft) watchSel_ = std::max(0, watchSel_ - 1);
        if (t & kRight) watchSel_ = std::min(S - 1, watchSel_ + 1);
        if ((t & kDown) && P > 0) watchSel_ = S;
    } else {                                   // the people form a grid
        const int i = watchSel_ - S;
        if (t & kLeft) watchSel_ = S + std::max(0, i - 1);
        if (t & kRight) watchSel_ = S + std::min(P - 1, i + 1);
        if (t & kDown) watchSel_ = S + std::min(P - 1, i + cols);
        if (t & kUp) { if (i - cols >= 0) watchSel_ = S + i - cols; else if (S > 0) watchSel_ = std::min(S - 1, i); }
    }
    if (t & pad::A) {
        if (watchSel_ < S) toggleStream(streamers_[(size_t)watchSel_]);
        else toggleCamera(people[(size_t)(watchSel_ - S)]);
    }
}

} // namespace ui
