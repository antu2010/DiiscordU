// The GamePad's main screen, drawn like the desktop Discord client: server rail on the left, then the channel sidebar (voice
// channels list who is in them), the open channel's messages with quick replies and the composer, and at the bottom left the voice
// panel (during a call) and your own panel. Everything is drawn in the same 1280x720 space as the rest and records its touch targets
// with hit() as it goes (see AppUi::updateTouch), so a tap needs no second layout pass.
//
// Colours are the Material 3 Expressive palette (dsn.h), arranged the way the desktop client layers its greys: the rail is the
// darkest column, the sidebar one step lighter, the chat lighter again.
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

std::string clockText(uint32_t s) {
    char b[16];
    if (s >= 3600) snprintf(b, sizeof(b), "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
    else snprintf(b, sizeof(b), "%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
    return b;
}

float textTop(float size, float cy) { return cy - size * 0.5f - 1.0f; }   // y for a line of text centred on cy

// A small round badge with a number (the red unread count on the home button).
void countBadge(ImDrawList* d, float cx, float cy, int n) {
    const std::string t = n > 99 ? "99+" : std::to_string(n);
    const float w = std::max(26.0f, D::textSize(16.0f, t).x + 14.0f);
    D::roundRect(d, cx - w * 0.5f - 3.0f, cy - 16.0f, cx + w * 0.5f + 3.0f, cy + 16.0f, 16.0f, D::c().surface);
    D::roundRect(d, cx - w * 0.5f, cy - 13.0f, cx + w * 0.5f, cy + 13.0f, 13.0f, D::c().error);
    D::textCentered(d, 16.0f, cx, cy - 10.0f, D::c().onErrorContainer, t);
}

// The red mention pill with a number, right-aligned at `right` (the sidebar's channels).
float mentionPill(ImDrawList* d, float right, float cy, int n) {
    const std::string t = n > 99 ? "99+" : std::to_string(n);
    const float w = std::max(28.0f, D::textSize(16.0f, t).x + 18.0f);
    D::roundRect(d, right - w, cy - 13.0f, right, cy + 13.0f, 13.0f, D::c().error);
    D::textCentered(d, 16.0f, right - w * 0.5f, cy - 10.0f, D::c().light ? IM_COL32(255, 255, 255, 255) : D::c().onErrorContainer, t);
    return w;
}

} // namespace

void AppUi::drawDesktop() {
    ImDrawList* d = dl();
    // the three layers of grey, left to right (translucent over a background picture; floating glass cards with "Glass panels")
    const bool glass = D::c().glass;
    D::panel(d, SIDE_X0 + (glass ? 3.0f : 0.0f), glass ? 6.0f : 0.0f, SIDE_X1 - (glass ? 3.0f : 0.0f), glass ? H - 6.0f : H, D::c().sidebar, 28.0f);
    D::panel(d, CHAT_X0 + (glass ? 3.0f : 0.0f), glass ? 6.0f : 0.0f, glass ? W - 6.0f : W, glass ? H - 6.0f : H, D::c().chat, 28.0f);
    drawRail();
    drawSidebar();
    drawChatHeader();
    drawMessageList(true);
    if (!replyToId_.empty() || !editingMsgId_.empty()) {
        float ry0, ry1;
        replyBarRect(ry0, ry1);
        drawReplyBar(d, mv_->x0, ry0, mv_->x1 - 6.0f, ry1);
        hit(mv_->x1 - 56.0f, ry0, mv_->x1, ry1, HitClose, 1);
    }
    drawQuickReplies();
    drawComposer();
    if (host_.callInfo().state != voice::CallState::Idle) drawVoicePanel();
    drawUserPanel();
}

// ---- server rail ---------------------------------------------------------------------------------------------------------

void AppUi::drawRail() {
    ImDrawList* d = dl();
    D::panel(d, D::c().glass ? 4.0f : 0.0f, D::c().glass ? 6.0f : 0.0f, D::c().glass ? RAIL_W - 4.0f : RAIL_W, D::c().glass ? H - 6.0f : H, D::c().rail, 28.0f);
    const voice::CallInfo call = host_.callInfo();
    std::lock_guard<std::mutex> l(host_.state().mutex());
    const discord::State& st = host_.state();

    // Home: your direct messages, with the count of conversations that have something new.
    {
        const int unread = st.dmMentions();
        const float cx = RAIL_W * 0.5f, cy = RAIL_Y0 + RAIL_R + 4.0f;
        const bool sel = rail_ == 0;
        const bool focus = pane_ == Pane::Rail && rail_ == 0;
        if (sel) D::gradRoundRect(d, cx - RAIL_R, cy - RAIL_R, cx + RAIL_R, cy + RAIL_R, RAIL_R * 0.55f, false);
        else D::roundRect(d, cx - RAIL_R, cy - RAIL_R, cx + RAIL_R, cy + RAIL_R, RAIL_R, D::c().surfaceHigh);
        D::icon(d, D::Icon::Chat, cx, cy, 30.0f, sel ? D::c().onGrad : D::c().onSurface);
        if (focus) D::roundRectOutline(d, cx - RAIL_R - 4, cy - RAIL_R - 4, cx + RAIL_R + 4, cy + RAIL_R + 4, RAIL_R * 0.7f, D::c().primary, 3.0f);
        if (sel) D::gradRoundRect(d, 0, cy - 22.0f, 6.0f, cy + 22.0f, 3.0f, false);
        if (unread > 0) countBadge(d, cx + RAIL_R - 6.0f, cy + RAIL_R - 8.0f, unread);
        hit(0, cy - RAIL_R - 8.0f, RAIL_W, cy + RAIL_R + 8.0f, HitRail, 0);
    }
    const float lineY = RAIL_Y0 + RAIL_R * 2.0f + 18.0f;
    d->AddLine(ImVec2(RAIL_W * 0.5f - 20.0f, lineY), ImVec2(RAIL_W * 0.5f + 20.0f, lineY), D::c().surfaceHighest, 2.0f);

    // The servers, scrolled so the selected one is always on screen.
    const float top = lineY + 12.0f, bottom = H - 84.0f;
    const float viewH = bottom - top;
    const int count = (int)st.guilds().size();
    float scroll = 0.0f;
    if (rail_ > 0) scroll = std::max(0.0f, (float)rail_ * RAIL_ITEM - viewH);
    d->PushClipRect(ImVec2(0, top), ImVec2(RAIL_W, bottom), true);
    for (int i = 0; i < count; i++) {
        const discord::Guild& g = st.guilds()[(size_t)i];
        const float cy = top + (float)i * RAIL_ITEM + RAIL_R + 4.0f - scroll, cx = RAIL_W * 0.5f;
        if (cy + RAIL_R < top || cy - RAIL_R > bottom) continue;
        const bool sel = rail_ == i + 1;
        const bool focus = pane_ == Pane::Rail && sel;
        drawGuildIcon(d, cx, cy, RAIL_R, g, sel);
        if (focus) D::roundRectOutline(d, cx - RAIL_R - 6, cy - RAIL_R - 6, cx + RAIL_R + 6, cy + RAIL_R + 6, RAIL_R * 0.7f + 3.0f, D::c().primary, 3.0f);
        if (sel) D::gradRoundRect(d, 0, cy - 22.0f, 6.0f, cy + 22.0f, 3.0f, false);
        else if (st.guildUnread(g)) D::roundRect(d, 0, cy - 6.0f, 6.0f, cy + 6.0f, 3.0f, D::c().onSurface);
        if (const int pings = st.guildMentions(g)) countBadge(d, cx + RAIL_R - 6.0f, cy - RAIL_R + 8.0f, pings);   // somebody pinged us there
        if (call.state != voice::CallState::Idle && !call.guildId.empty() && call.guildId == g.id) {   // you are talking in this server
            const float bx = cx + RAIL_R - 6.0f, by = cy + RAIL_R - 6.0f;
            D::roundRect(d, bx - 15.0f, by - 15.0f, bx + 15.0f, by + 15.0f, 15.0f, D::c().surface);
            D::roundRect(d, bx - 12.0f, by - 12.0f, bx + 12.0f, by + 12.0f, 12.0f, D::c().online);
            D::icon(d, D::Icon::Speaker, bx, by, 15.0f, D::c().surface);
        }
        hit(0, std::max(top, cy - RAIL_ITEM * 0.5f), RAIL_W, std::min(bottom, cy + RAIL_ITEM * 0.5f), HitRail, i + 1);
    }
    d->PopClipRect();

    // Settings, at the bottom.
    const float gy = H - 46.0f, gx = RAIL_W * 0.5f;
    D::roundRect(d, gx - 26.0f, gy - 26.0f, gx + 26.0f, gy + 26.0f, 26.0f, D::c().surfaceHigh);
    D::icon(d, D::Icon::Gear, gx, gy, 28.0f, D::c().onSurfaceVariant);
    hit(0, gy - 34.0f, RAIL_W, gy + 34.0f, HitSettings);
}

// ---- channel sidebar -------------------------------------------------------------------------------------------------------

void AppUi::drawSidebar() {
    ImDrawList* d = dl();
    const voice::CallInfo call = host_.callInfo();
    const bool inCall = call.state != voice::CallState::Idle;
    const float listTop = SIDE_LIST_Y0, listBottom = inCall ? VOICE_Y0 : USER_Y0;
    std::lock_guard<std::mutex> l(host_.state().mutex());
    const discord::State& st = host_.state();

    // header: the server's name
    std::string title = "Direct Messages";
    const discord::Guild* guild = nullptr;
    if (rail_ > 0 && rail_ - 1 < (int)st.guilds().size()) { guild = &st.guilds()[(size_t)rail_ - 1]; title = guild->name; }
    D::text(d, D::M, SIDE_X0 + 20.0f, textTop(D::M, TOP_H * 0.5f), D::c().onSurface, D::fit(D::M, title, SIDE_X1 - SIDE_X0 - 80.0f), 0.0f, true);
    D::gradBar(d, SIDE_X0 + (D::c().glass ? 18.0f : 0.0f), TOP_H - 1.0f, SIDE_X1 - (D::c().glass ? 18.0f : 0.0f), TOP_H + 1.0f, true, 0.85f);
    {   // "mark as read": one press for the whole server (L)
        const bool any = !st.unreadChannelIds(guild ? guild->id : std::string(), true).empty();
        const float bx = SIDE_X1 - 30.0f, by = TOP_H * 0.5f;
        if (any) D::gradCircle(d, bx, by, 17.0f, true);
        else D::roundRect(d, bx - 17.0f, by - 17.0f, bx + 17.0f, by + 17.0f, 17.0f, D::c().surfaceHigh);
        D::icon(d, D::Icon::DoubleCheck, bx, by, 20.0f, any ? D::c().onGrad : D::alpha(D::c().onSurfaceVariant, 0.6f));
        hit(bx - 22.0f, 4.0f, bx + 22.0f, TOP_H - 4.0f, HitMarkRead);
    }

    const auto rows = currentRows();
    const float rowGap = 4.0f;
    // First pass: how tall everything is, and where the selected row sits (so a button press can scroll it into view).
    struct Placed { const discord::ChannelRow* row; float y, h; int sel; std::vector<discord::VoiceMember> members; };
    std::vector<Placed> placed;
    float y = 0.0f, selTop = 0.0f, selBottom = 0.0f;
    int k = 0;
    for (const discord::ChannelRow& r : rows) {
        Placed p{&r, y, 0.0f, -1, {}};
        if (r.isCategory) {
            p.h = CAT_H;
        } else {
            p.sel = k;
            p.h = ROW_H;
            if (r.channel->type == discord::CT_Voice || r.channel->type == discord::CT_Stage) {
                p.members = st.voiceMembers(r.channel->id);
                p.h += (float)p.members.size() * VMEM_H;
            }
            if (k == chan_) { selTop = y; selBottom = y + p.h; }
            k++;
        }
        y += p.h + (r.isCategory ? 0.0f : rowGap);
        placed.push_back(std::move(p));
    }
    const float total = y, viewH = listBottom - listTop - 8.0f;
    if (sideEnsure_ && pane_ == Pane::Channels) {
        if (selTop < sideScroll_) sideScroll_ = selTop;
        else if (selBottom > sideScroll_ + viewH) sideScroll_ = selBottom - viewH;
    }
    sideEnsure_ = false;
    sideScroll_ = std::max(0.0f, std::min(std::max(0.0f, total - viewH), sideScroll_));

    d->PushClipRect(ImVec2(SIDE_X0, listTop), ImVec2(SIDE_X1, listBottom), true);
    if (rows.empty()) {
        D::textCentered(d, D::S, (SIDE_X0 + SIDE_X1) * 0.5f, listTop + 40.0f, D::c().onSurfaceVariant, rail_ == 0 ? "No conversations yet" : "No channels to show");
    }
    for (const Placed& p : placed) {
        const float top = listTop + 4.0f + p.y - sideScroll_;
        if (top + p.h < listTop || top > listBottom) continue;
        const discord::Channel& c = *p.row->channel;
        if (p.row->isCategory) {
            D::icon(d, D::Icon::Chevron, SIDE_X0 + 22.0f, top + CAT_H * 0.5f + 6.0f, 14.0f, D::c().onSurfaceVariant);
            std::string up = c.name;
            for (char& ch : up) ch = (char)toupper((unsigned char)ch);
            D::text(d, D::XS, SIDE_X0 + 38.0f, top + CAT_H * 0.5f - 2.0f, D::c().onSurfaceVariant, D::fit(D::XS, up, SIDE_X1 - SIDE_X0 - 60.0f), 0.0f, true);
            continue;
        }
        const bool voiceCh = c.type == discord::CT_Voice || c.type == discord::CT_Stage;
        const bool open = !voiceCh && c.id == openChannelId_;
        const bool joined = voiceCh && inCall && call.channelId == c.id;
        const bool focus = pane_ == Pane::Channels && p.sel == chan_;
        const float x0 = SIDE_X0 + 10.0f, x1 = SIDE_X1 - 10.0f, rowBottom = top + ROW_H;
        if (focus) D::focusSurface(d, x0, top, x1, rowBottom, 14.0f, m3e::hashRect(x0, top, x1, rowBottom));
        else if (open) D::roundRect(d, x0, top, x1, rowBottom, 14.0f, D::c().surfaceHighest);
        const ImU32 ink = focus ? D::c().onPrimaryContainer : (open || joined) ? D::c().onSurface : D::c().onSurfaceVariant;
        const float cy = top + ROW_H * 0.5f;
        std::string name = c.name;
        bool unread = false;
        const int pings = st.mentionCount(c.id);
        const bool muted = st.isMuted(c.id) && pings == 0;
        if (c.isDm()) {
            name = c.displayName();
            unread = st.isUnread(c.id);
            if (!c.recipients.empty()) drawUserAvatar(d, x0 + 30.0f, cy, 17.0f, c.recipients[0]);
            else D::icon(d, D::Icon::Person, x0 + 30.0f, cy, 24.0f, ink);
        } else {
            unread = !voiceCh && st.isUnread(c.id);
            D::icon(d, voiceCh ? D::Icon::Speaker : D::Icon::Hash, x0 + 28.0f, cy, 24.0f, joined ? D::c().online : ink);
        }
        const float nameX = x0 + 54.0f;
        const bool loud = unread || pings > 0;   // unread: the name is bold and bright
        const ImU32 nameInk = joined ? D::c().online : loud && !focus && !open ? D::c().onSurface : muted ? D::alpha(ink, 0.55f) : ink;
        D::text(d, D::S, nameX, textTop(D::S, cy), nameInk, D::fit(D::S, name, x1 - nameX - (pings > 0 ? 62.0f : unread ? 34.0f : 12.0f)), 0.0f, loud || open || joined);
        if (pings > 0) mentionPill(d, x1 - 12.0f, cy, pings);
        else if (unread) D::icon(d, D::Icon::Dot, x1 - 18.0f, cy, 14.0f, D::c().onSurface);
        if (loud && !focus && !open) D::gradRoundRect(d, x0 - 4.0f, cy - 9.0f, x0 + 1.0f, cy + 9.0f, 2.5f, false);   // the white-ish tick of the desktop client, in the accent
        hit(x0, std::max(listTop, top), x1, std::min(listBottom, rowBottom), HitChannel, p.sel, c.id);
        // who is in a voice channel, indented under it
        float my = rowBottom;
        for (const discord::VoiceMember& m : p.members) {
            const float mcy = my + VMEM_H * 0.5f;
            drawUserAvatar(d, x0 + 50.0f, mcy, 14.0f, m.user);
            D::text(d, D::XS, x0 + 74.0f, textTop(D::XS, mcy), D::c().onSurfaceVariant, D::fit(D::XS, m.user.display().empty() ? "User" : m.user.display(), x1 - x0 - 120.0f));
            if (m.muted()) {
                D::icon(d, m.deafened() ? D::Icon::Headset : D::Icon::Mic, x1 - 22.0f, mcy, 18.0f, D::c().error);
                d->AddLine(ImVec2(x1 - 31.0f, mcy - 9.0f), ImVec2(x1 - 13.0f, mcy + 9.0f), D::c().error, 2.5f);
            }
            my += VMEM_H;
        }
    }
    d->PopClipRect();
    D::scrollbar(d, SIDE_X1 - 5.0f, listTop, listBottom, viewH, total, sideScroll_, D::alpha(D::c().outline, 0.6f));
}

// ---- chat header -----------------------------------------------------------------------------------------------------------

void AppUi::drawChatHeader() {
    ImDrawList* d = dl();
    const voice::CallInfo call = host_.callInfo();
    const bool inCall = call.state != voice::CallState::Idle;
    std::string name, topic;
    bool dm = false;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        const discord::State& st = host_.state();
        if (const discord::Channel* ch = openChannelId_.empty() ? nullptr : st.channel(openChannelId_)) {
            dm = ch->isDm();
            name = dm ? ch->displayName() : ch->name;
            if (!dm) topic = ch->topic;
            callChannelForButton_ = dm ? ch->id : std::string();
        } else {
            callChannelForButton_.clear();
        }
    }
    D::gradBar(d, CHAT_X0 + (D::c().glass ? 20.0f : 0.0f), TOP_H - 1.0f, W - (D::c().glass ? 20.0f : 0.0f), TOP_H + 1.0f, true, 0.85f);
    const float cy = TOP_H * 0.5f;

    // right side first, so the title knows how much room it has
    float right = W - 20.0f;
    if (inCall || dm) {
        const char* label = inCall ? "Voice" : "Call";
        const float w = D::textSize(D::S, label).x + 62.0f;
        D::roundRect(d, right - w, cy - 20.0f, right, cy + 20.0f, 20.0f, inCall ? D::alpha(D::c().online, 0.20f) : D::c().online);
        D::icon(d, D::Icon::Phone, right - w + 26.0f, cy + 1.0f, 22.0f, inCall ? D::c().online : D::c().surface);
        D::text(d, D::S, right - w + 44.0f, textTop(D::S, cy), inCall ? D::c().online : D::c().surface, label, 0.0f, true);
        if (!inCall) hit(right - w, cy - 24.0f, right, cy + 24.0f, HitCall);
        right -= w + 12.0f;
    }
    {   // the TV's mode: Messages / Call / Stream
        const bool inC = inCall;
        const TvMode mode = inC ? tvMode_ : TvMode::Messages;
        const char* label = mode == TvMode::Call ? "TV: Call" : mode == TvMode::Stream ? "TV: Stream" : "TV: Chat";
        const float w = D::textSize(D::XS, label).x + 62.0f;
        D::roundRect(d, right - w, cy - 19.0f, right, cy + 19.0f, 19.0f, D::c().surfaceHigh);
        D::icon(d, D::Icon::Tv, right - w + 26.0f, cy, 22.0f, D::c().onSurfaceVariant);
        D::text(d, D::XS, right - w + 46.0f, textTop(D::XS, cy), D::c().onSurface, label);
        hit(right - w, cy - 24.0f, right, cy + 24.0f, HitTvMode);
        right -= w + 14.0f;
    }

    if (openChannelId_.empty()) {
        D::text(d, D::M, CHAT_X0 + 24.0f, textTop(D::M, cy), D::c().onSurfaceVariant, "Pick a channel", 0.0f, true);
        return;
    }
    float x = CHAT_X0 + 24.0f;
    D::icon(d, dm ? D::Icon::Person : D::Icon::Hash, x + 10.0f, cy, 24.0f, D::c().onSurfaceVariant);
    x += 34.0f;
    const std::string fitted = D::fit(D::M, name, std::max(120.0f, (right - x) * 0.55f));
    D::text(d, D::M, x, textTop(D::M, cy), D::c().onSurface, fitted, 0.0f, true);
    x += D::textSize(D::M, fitted).x + 16.0f;
    if (!topic.empty() && right - x > 120.0f) {
        d->AddLine(ImVec2(x, cy - 12.0f), ImVec2(x, cy + 12.0f), D::c().surfaceHighest, 2.0f);
        D::text(d, D::XS, x + 14.0f, textTop(D::XS, cy), D::c().onSurfaceVariant, D::fit(D::XS, topic, right - x - 30.0f));
    }
}

// ---- quick replies, composer -------------------------------------------------------------------------------------------------

void AppUi::drawQuickReplies() {
    if (openChannelId_.empty()) return;
    ImDrawList* d = dl();
    static const char* const labels[3] = {"GGs!", "Ready up", "Joining VC"};
    const float cy = (QUICK_Y0 + QUICK_Y1) * 0.5f;
    float x = mv_->x0;
    D::text(d, D::XS, x, textTop(D::XS, cy), D::c().outline, "QUICK:", 0.0f, true);
    x += D::textSize(D::XS, "QUICK:").x + 16.0f;
    for (int i = 0; i < 3; i++) {
        const float w = D::textSize(D::XS, labels[i]).x + 36.0f;
        D::pill(d, x, QUICK_Y0, x + w, QUICK_Y1, D::c().surfaceHigh);
        D::roundRectOutline(d, x, QUICK_Y0, x + w, QUICK_Y1, 16.0f, D::alpha(D::c().outline, 0.5f), 1.5f);
        D::textCentered(d, D::XS, x + w * 0.5f, textTop(D::XS, cy), D::c().onSurface, labels[i]);
        hit(x, QUICK_Y0 - 4.0f, x + w, QUICK_Y1 + 4.0f, HitQuick, i);
        x += w + 10.0f;
    }
    std::lock_guard<std::mutex> l(host_.state().mutex());
    const auto typing = host_.state().typingNames(openChannelId_);
    if (!typing.empty()) {
        const std::string line = typing.size() == 1 ? typing[0] + " is typing..." : typing.size() == 2 ? typing[0] + " and " + typing[1] + " are typing..." : "Several people are typing...";
        const std::string t = D::fit(D::XS, line, 300.0f);
        D::text(d, D::XS, mv_->x1 - D::textSize(D::XS, t).x, textTop(D::XS, cy), D::c().primary, t);
    }
}

void AppUi::drawComposer() {
    ImDrawList* d = dl();
    const float x0 = CHAT_X0 + 22.0f, x1 = W - 18.0f, y0 = D_COMP_Y0, y1 = D_COMP_Y1, cy = (y0 + y1) * 0.5f;
    const bool have = !openChannelId_.empty();
    D::pill(d, x0, y0, x1, y1, D::c().surfaceHigh);
    hit(x0, y0, x1, y1, HitComposer);
    // the plus: attachments (not supported yet)
    D::roundRect(d, x0 + 12.0f, cy - 22.0f, x0 + 56.0f, cy + 22.0f, 22.0f, D::c().surfaceHighest);
    D::icon(d, D::Icon::Plus, x0 + 34.0f, cy, 24.0f, D::c().onSurfaceVariant);
    hit(x0 + 8.0f, y0, x0 + 62.0f, y1, HitAttach);
    std::string hint = "Open a channel to write";
    if (!editingMsgId_.empty()) hint = "Editing...";
    else if (have) {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        if (const discord::Channel* ch = host_.state().channel(openChannelId_)) hint = ch->isDm() ? "Message " + ch->displayName() : "Message #" + ch->name;
    }
    D::text(d, D::M, x0 + 76.0f, textTop(D::M, cy), D::c().onSurfaceVariant, D::fit(D::M, hint, x1 - x0 - 380.0f));
    // the keyboard chip, the emoji, the send button
    const float sx = x1 - 36.0f;
    if (have) D::gradCircle(d, sx, cy, 22.0f, true);
    else d->AddCircleFilled(ImVec2(sx, cy), 22.0f, D::c().surfaceHighest, 32);
    D::icon(d, D::Icon::Send, sx + 1.0f, cy, 24.0f, have ? D::c().onGrad : D::c().outline);
    hit(sx - 26.0f, y0, x1, y1, HitSend);
    D::icon(d, D::Icon::Smiley, sx - 54.0f, cy, 28.0f, D::c().outline);
    hit(sx - 80.0f, y0, sx - 28.0f, y1, HitEmoji);
    const std::string kb = "nn::swkbd";
    const float kw = D::textSize(D::XS, kb).x + 28.0f, kx1 = sx - 90.0f;
    D::roundRect(d, kx1 - kw, cy - 17.0f, kx1, cy + 17.0f, 10.0f, D::c().surfaceHighest);
    D::textCentered(d, D::XS, kx1 - kw * 0.5f, textTop(D::XS, cy), D::c().primary, kb);
}

// ---- voice panel, your panel -----------------------------------------------------------------------------------------------

void AppUi::drawVoicePanel() {
    ImDrawList* d = dl();
    const voice::CallInfo ci = host_.callInfo();
    const float x0 = SIDE_X0 + 8.0f, x1 = SIDE_X1 - 8.0f, y0 = VOICE_Y0, y1 = VOICE_Y1;
    D::roundRect(d, x0, y0, x1, y1, 22.0f, D::c().surfaceHigh);

    const bool active = ci.state == voice::CallState::Active;
    const bool failed = ci.state == voice::CallState::Failed;
    const ImU32 tone = failed ? D::c().error : active ? D::c().online : D::c().tertiary;
    const char* status = failed ? "Call failed" : active ? "Voice Connected" : ci.state == voice::CallState::Joining ? "Joining..." : "Connecting...";
    D::icon(d, D::Icon::Signal, x0 + 26.0f, y0 + 26.0f, 22.0f, tone);
    D::text(d, D::S, x0 + 46.0f, textTop(D::S, y0 + 26.0f), tone, D::fit(D::S, status, x1 - x0 - 150.0f), 0.0f, true);
    // the red hang-up
    const float hx = x1 - 30.0f, hy = y0 + 28.0f;
    {   // the call, full screen on the GamePad (L / R in the lists, or this button)
        const float ex = hx - 54.0f;
        D::roundRect(d, ex - 22.0f, hy - 22.0f, ex + 22.0f, hy + 22.0f, 14.0f, D::c().primaryContainer);
        D::icon(d, D::Icon::Expand, ex, hy, 22.0f, D::c().onPrimaryContainer);
        hit(ex - 28.0f, hy - 28.0f, ex + 28.0f, hy + 28.0f, HitCallView);
    }
    D::roundRect(d, hx - 22.0f, hy - 22.0f, hx + 22.0f, hy + 22.0f, 14.0f, D::c().errorContainer);
    D::icon(d, D::Icon::Phone, hx, hy + 2.0f, 24.0f, D::c().onErrorContainer);
    hit(hx - 28.0f, hy - 28.0f, hx + 28.0f, hy + 28.0f, HitLeave);

    // where: "Turf War VC / Wii U Hub"
    std::string where = failed ? ci.error : "Voice call";
    if (!failed) {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        const discord::State& st = host_.state();
        if (const discord::Channel* c = st.channel(ci.channelId)) {
            where = c->isDm() ? c->displayName() : c->name;
            if (!c->isDm()) if (const discord::Guild* g = st.guild(c->guildId)) where += " / " + g->name;
        }
    }
    D::text(d, D::XS, x0 + 26.0f, y0 + 50.0f, D::c().onSurfaceVariant, D::fit(D::XS, where, x1 - x0 - 100.0f));

    // Go Live (not possible on the console yet: the button is there, and says so), Watch (the GamePad's copy of the call: pick whose
    // camera or which stream the TV shows) and the volume mixer
    const bool live = host_.streaming();
    const float by0 = y0 + 76.0f, by1 = y1 - 10.0f, sq = 52.0f, gap = 8.0f;
    const float mixX0 = x1 - 12.0f - sq, watchX0 = mixX0 - gap - sq, gx1 = watchX0 - gap;
    if (host_.cameraAvailable()) {
        // The wide button is the GamePad's camera when this build can encode video (Go Live is not possible on the console anyway).
        const bool on = host_.cameraOn();
        const std::string why = on ? std::string() : host_.cameraStatus();
        D::roundRect(d, x0 + 12.0f, by0, gx1, by1, 16.0f, on ? D::alpha(D::c().online, 0.22f) : D::c().surfaceHighest);
        D::icon(d, D::Icon::Video, x0 + 36.0f, (by0 + by1) * 0.5f, 20.0f, on ? D::c().online : D::c().onSurface);
        D::text(d, D::XS, x0 + 56.0f, textTop(D::XS, (by0 + by1) * 0.5f), on ? D::c().online : D::c().onSurface,
               on ? "Camera off" : why.empty() ? std::string("Camera") : D::fit(D::XS, why, gx1 - x0 - 80.0f), 0.0f, true);
        hit(x0 + 12.0f, by0, gx1, by1, HitCamera);
    } else {
    D::roundRect(d, x0 + 12.0f, by0, gx1, by1, 16.0f, live ? D::alpha(D::c().online, 0.22f) : D::c().surfaceHighest);
    D::icon(d, D::Icon::Monitor, x0 + 36.0f, (by0 + by1) * 0.5f, 20.0f, live ? D::c().online : D::c().onSurface);
    D::text(d, D::XS, x0 + 56.0f, textTop(D::XS, (by0 + by1) * 0.5f), live ? D::c().online : D::c().onSurface, live ? "Stop" : "Go Live", 0.0f, true);
    hit(x0 + 12.0f, by0, gx1, by1, HitGoLive);
    }
    const bool anyVideo = !cams_.empty() || !streamers_.empty();
    D::roundRect(d, watchX0, by0, watchX0 + sq, by1, 16.0f, anyVideo ? D::c().primaryContainer : D::c().surfaceHighest);
    D::icon(d, D::Icon::Tv, watchX0 + sq * 0.5f, (by0 + by1) * 0.5f + 1.0f, 22.0f, anyVideo ? D::c().onPrimaryContainer : D::c().onSurfaceVariant);
    if (anyVideo) d->AddCircleFilled(ImVec2(watchX0 + sq - 8.0f, by0 + 9.0f), 6.0f, IM_COL32(237, 66, 69, 255), 12);   // something to watch
    hit(watchX0, by0, watchX0 + sq, by1, HitWatch);
    D::roundRect(d, mixX0, by0, mixX0 + sq, by1, 16.0f, D::c().secondaryContainer);
    D::icon(d, D::Icon::Sliders, mixX0 + sq * 0.5f, (by0 + by1) * 0.5f, 24.0f, D::c().onSecondaryContainer);
    hit(mixX0, by0, mixX0 + sq, by1, HitMixer);
}

void AppUi::drawUserPanel() {
    ImDrawList* d = dl();
    const voice::CallInfo ci = host_.callInfo();
    const bool inCall = ci.state != voice::CallState::Idle;
    discord::User me;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        me = host_.state().me();
    }
    D::panel(d, SIDE_X0 + (D::c().glass ? 3.0f : 0.0f), USER_Y0, SIDE_X1 - (D::c().glass ? 3.0f : 0.0f), D::c().glass ? USER_Y1 - 6.0f : USER_Y1, D::c().chat, 28.0f, ImDrawFlags_RoundCornersBottom);
    const float cy = (USER_Y0 + USER_Y1) * 0.5f, ax = SIDE_X0 + 38.0f;
    drawUserAvatar(d, ax, cy, 24.0f, me);
    const ConnInfo conn = host_.conn();
    d->AddCircleFilled(ImVec2(ax + 18.0f, cy + 18.0f), 10.0f, D::c().surfaceContainer, 16);
    const PresenceInfo pr = host_.myPresence();
    const bool shownOnline = pr.status == 0;
    d->AddCircleFilled(ImVec2(ax + 18.0f, cy + 18.0f), 7.0f, conn.kind != ConnInfo::Online ? D::c().tertiary : shownOnline ? D::c().online : pr.status == 2 ? D::c().error : D::c().outline, 16);
    if (conn.kind == ConnInfo::Online && pr.status == 1) d->AddCircleFilled(ImVec2(ax + 18.0f, cy + 18.0f), 3.5f, D::c().surfaceContainer, 12);   // a hollow dot: invisible / offline
    const float tx = ax + 36.0f, maxW = SIDE_X1 - 124.0f - tx;
    D::text(d, D::S, tx, cy - 24.0f, D::c().onSurface, D::fit(D::S, me.display().empty() ? "You" : me.display(), maxW), 0.0f, true);
    D::text(d, D::XS, tx, cy + 2.0f, D::c().onSurfaceVariant,
            D::fit(D::XS, !pr.text.empty() ? pr.text : !shownOnline ? std::string(statusLabel(pr.status)) : host_.presenceEnabled() ? "On Wii U" : "Online", maxW));

    const bool muted = inCall && (ci.muted || ci.deafened);
    const float ix[3] = {SIDE_X1 - 98.0f, SIDE_X1 - 60.0f, SIDE_X1 - 24.0f};
    const ImU32 dim = D::alpha(D::c().onSurfaceVariant, inCall ? 1.0f : 0.55f);
    D::icon(d, D::Icon::Mic, ix[0], cy, 26.0f, muted ? D::c().error : dim);
    if (muted) d->AddLine(ImVec2(ix[0] - 13.0f, cy - 13.0f), ImVec2(ix[0] + 13.0f, cy + 13.0f), D::c().error, 3.0f);
    D::icon(d, D::Icon::Headset, ix[1], cy, 26.0f, inCall && ci.deafened ? D::c().error : dim);
    if (inCall && ci.deafened) d->AddLine(ImVec2(ix[1] - 13.0f, cy - 13.0f), ImVec2(ix[1] + 13.0f, cy + 13.0f), D::c().error, 3.0f);
    D::icon(d, D::Icon::Gear, ix[2], cy, 26.0f, D::c().onSurfaceVariant);
    hit(SIDE_X0, USER_Y0, ix[0] - 30.0f, USER_Y1, HitProfile);   // avatar + name: the profile fly-out
    hit(ix[0] - 19.0f, USER_Y0, ix[0] + 19.0f, USER_Y1, HitMic);
    hit(ix[1] - 19.0f, USER_Y0, ix[1] + 19.0f, USER_Y1, HitDeaf);
    hit(ix[2] - 19.0f, USER_Y0, ix[2] + 19.0f, USER_Y1, HitSettings);
}

// ---- the banner: an incoming call or a message --------------------------------------------------------------------------------

void AppUi::drawNotice() {
    if (noticeKind_ == 0) return;
    ImDrawList* d = dl();
    const bool call = noticeKind_ == 2;
    const float x0 = 250.0f, x1 = 1030.0f, y0 = 10.0f, y1 = 92.0f, cy = (y0 + y1) * 0.5f;
    const ImU32 tone = call ? D::c().online : D::c().primary;
    D::roundRect(d, x0 - 4.0f, y0 - 4.0f, x1 + 4.0f, y1 + 4.0f, 45.0f, D::alpha(D::c().scrim, 0.55f));   // a soft shadow
    D::roundRect(d, x0, y0, x1, y1, 41.0f, D::c().surfaceHighest);
    D::roundRectOutline(d, x0, y0, x1, y1, 41.0f, tone, 2.5f);
    hit(x0, y0, x1, y1, HitNoticeBody);

    std::string head, line1, line2;
    discord::User who;
    if (call) {
        const voice::IncomingCall inc = host_.incomingCall();
        head = inc.group ? "INCOMING GROUP CALL" : "INCOMING DM CALL";
        line1 = inc.callerName + " is calling...";
        std::lock_guard<std::mutex> l(host_.state().mutex());
        who = host_.state().userById(inc.callerId);
        if (who.username.empty() && who.globalName.empty()) who.username = inc.callerName;
    } else {
        head = "NEW MESSAGE";
        line1 = notice_.title;
        line2 = notice_.body;
        who = notice_.user;
    }
    drawUserAvatar(d, x0 + 50.0f, cy, 28.0f, who);
    if (call) {   // the little phone on the picture
        D::roundRect(d, x0 + 58.0f, cy + 8.0f, x0 + 84.0f, cy + 34.0f, 13.0f, D::c().surfaceHighest);
        D::roundRect(d, x0 + 61.0f, cy + 11.0f, x0 + 81.0f, cy + 31.0f, 10.0f, D::c().online);
        D::icon(d, D::Icon::Phone, x0 + 71.0f, cy + 22.0f, 13.0f, D::c().surface);
    }
    const float tx = x0 + 96.0f, btnW = 150.0f, btnX1 = x1 - 16.0f;
    const float textW = btnX1 - 2.0f * btnW - 12.0f - tx - 12.0f;
    D::text(d, 16.0f, tx, cy - 32.0f, tone, head, 0.0f, true);
    if (line2.empty()) {
        D::text(d, D::M, tx, cy - 10.0f, D::c().onSurface, D::fit(D::M, line1, textW), 0.0f, true);
    } else {
        D::text(d, D::S, tx, cy - 14.0f, D::c().onSurface, D::fit(D::S, line1, textW), 0.0f, true);
        D::text(d, D::XS, tx, cy + 12.0f, D::c().onSurfaceVariant, D::fit(D::XS, line2, textW));
    }
    // the two buttons: A and B
    auto button = [&](float bx0, float bx1, ImU32 bg, ImU32 fg, const char* key, const char* label, int kind) {
        D::pill(d, bx0, cy - 24.0f, bx1, cy + 24.0f, bg);
        D::roundRect(d, bx0 + 8.0f, cy - 16.0f, bx0 + 40.0f, cy + 16.0f, 16.0f, D::alpha(fg, 0.22f));
        D::textCentered(d, D::XS, bx0 + 24.0f, textTop(D::XS, cy), fg, key);
        D::text(d, D::S, bx0 + 50.0f, textTop(D::S, cy), fg, label, 0.0f, true);
        hit(bx0, cy - 28.0f, bx1, cy + 28.0f, kind);
    };
    const float b1x0 = btnX1 - 2.0f * btnW - 8.0f, b2x0 = btnX1 - btnW;
    if (call) {
        button(b1x0, b1x0 + btnW, D::c().online, D::c().surface, "A", "Accept", HitNoticeYes);
        button(b2x0, b2x0 + btnW, IM_COL32(222, 56, 66, 255), IM_COL32(255, 255, 255, 255), "B", "Decline", HitNoticeNo);
    } else {
        button(b1x0, b1x0 + btnW, D::c().primary, D::c().onPrimary, "A", "Open", HitNoticeYes);
        button(b2x0, b2x0 + btnW, D::c().surfaceHigh, D::c().onSurface, "B", "Dismiss", HitNoticeNo);
    }
}

// ---- unread: mark as read, jump to the first unread --------------------------------------------------------------------------

// The server whose channels the sidebar shows ("" = the direct messages).
static std::string scopeGuildId(const discord::State& st, int rail) {
    return rail > 0 && rail - 1 < (int)st.guilds().size() ? st.guilds()[(size_t)rail - 1].id : std::string();
}

int AppUi::unreadScopeCount() {
    std::lock_guard<std::mutex> l(host_.state().mutex());
    return (int)host_.state().unreadChannelIds(scopeGuildId(host_.state(), rail_), true).size();
}

void AppUi::markReadHere() {
    std::string gid;
    bool any;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        gid = scopeGuildId(host_.state(), rail_);
        any = !host_.state().unreadChannelIds(gid, true).empty();
    }
    if (!any) { toast_ = rail_ == 0 ? "No unread messages in your DMs" : "Nothing unread in this server"; toastLeft_ = 2.0f; return; }
    host_.markGuildRead(gid);
    unreadAnchor_.erase(openChannelId_);   // the divider has done its job
    toast_ = rail_ == 0 ? "All direct messages marked as read" : "Server marked as read";
    toastLeft_ = 2.0f;
}

void AppUi::jumpToUnread() {
    // 1. the open channel has unread messages: go to the first of them
    if (!openChannelId_.empty() && unreadAnchor_.count(openChannelId_)) {
        jumpChannel_ = openChannelId_;
        jumpTries_ = jumpWait_ = 0;
        jumpCount_ = 0;
        pane_ = Pane::Messages;
        return;
    }
    // 2. otherwise the first unread channel of this server (in the sidebar's order), and its first unread message
    std::string target;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        for (const std::string& id : host_.state().unreadChannelIds(scopeGuildId(host_.state(), rail_), false))
            if (id != openChannelId_) { target = id; break; }
    }
    if (target.empty()) { toast_ = "Nothing unread here"; toastLeft_ = 2.0f; return; }
    focusChannel(target);
    openChannelById(target);
    pane_ = Pane::Messages;
    jumpChannel_ = target;
    jumpTries_ = jumpWait_ = 0;
    jumpCount_ = 0;
}

// Finishes a jump once the messages it needs are there: if even the oldest loaded message is unread, older ones are fetched (a few
// pages at most) until reading's starting point shows up.
void AppUi::updateJump() {
    if (jumpChannel_.empty()) return;
    if (jumpChannel_ != openChannelId_) { jumpChannel_.clear(); return; }
    const auto an = unreadAnchor_.find(jumpChannel_);
    if (an == unreadAnchor_.end()) { jumpChannel_.clear(); return; }
    std::string firstId;
    size_t idx = 0, count = 0;
    {
        std::lock_guard<std::mutex> l(host_.state().mutex());
        const discord::State& st = host_.state();
        const auto* msgs = st.messages(jumpChannel_);
        if (!msgs || msgs->empty()) { if (++jumpWait_ > 900) jumpChannel_.clear(); return; }   // still loading
        count = msgs->size();
        for (size_t i = 0; i < msgs->size(); i++)
            if (discord::snowflakeLess(an->second, (*msgs)[i].id) && (*msgs)[i].author.id != st.me().id) { firstId = (*msgs)[i].id; idx = i; break; }
    }
    if (firstId.empty()) { jumpChannel_.clear(); return; }   // nothing unread is loaded (all of it was ours)
    if (idx == 0 && jumpTries_ < 4) {   // the oldest loaded message is already unread: the start of the unread part may be older still
        if (jumpTries_ == 0 || count != jumpCount_ || ++jumpWait_ > 180) {
            if (jumpTries_ > 0 && count == jumpCount_) { jumpTries_ = 4; return; }   // the last page brought nothing new: this is as far back as it goes
            jumpCount_ = count;
            jumpTries_++;
            jumpWait_ = 0;
            host_.loadOlder(jumpChannel_);
        }
        return;
    }
    selectedMsgId_ = firstId;   // the cursor sits on it, and the list scrolls there
    scrollToMessage(firstId);
    scroll_ += 80.0f;   // a little further up, so the "NEW" divider above the message is in view too
    clampScroll();
    jumpChannel_.clear();
}

} // namespace ui
