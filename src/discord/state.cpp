#include "state.h"

#include <algorithm>

#include "../plugins/plugins.h"

#include "../net/net_time.h"

namespace discord {

namespace {
using djson::View;
std::string str(const View& o, const char* key) { return o.id(key); }   // every string read here is an id
std::string nameOf(const View& o, const char* key) { return o.str(key, djson::kMaxName); }
} // namespace

long long State::nowMs() const { return clock_ ? clock_() : (long long)nettime::nowMs(); }

void State::clear() {
    std::lock_guard<std::mutex> l(mutex_);
    typing_.clear();
    unread_.clear();
    read_.clear();
    muted_.clear();
    ready_ = false;
    me_ = User();
    guilds_.clear();
    dms_.clear();
    messages_.clear();
    voice_.clear();
    users_.clear();
}

void State::applyReady(Ready&& r) {
    // Ordering by the user's own server order, anything unlisted keeps READY order after them.
    if (!r.guildOrder.empty()) {
        std::stable_sort(r.guilds.begin(), r.guilds.end(), [&](const Guild& a, const Guild& b) {
            auto rank = [&](const Guild& g) {
                const auto it = std::find(r.guildOrder.begin(), r.guildOrder.end(), g.id);
                return it == r.guildOrder.end() ? (long)r.guildOrder.size() : (long)(it - r.guildOrder.begin());
            };
            return rank(a) < rank(b);
        });
    }
    std::lock_guard<std::mutex> l(mutex_);
    me_ = std::move(r.me);
    guilds_ = std::move(r.guilds);
    dms_ = std::move(r.dms);
    voice_.clear();
    // What we had read before this session (a reconnect sends READY again: it replaces what we guessed).
    read_.clear();
    unread_.clear();
    for (const ReadEntry& e : r.readStates) { ReadInfo& ri = read_[e.channelId]; ri.ack = e.lastAckId; ri.mentions = e.mentions; }
    resolveMutes(r.mutes);
    for (const Channel& c : dms_) refreshUnread(c);
    for (const Guild& g : guilds_) for (const Channel& c : g.channels) refreshUnread(c);
    noteUser(me_);
    for (const Channel& c : dms_) for (const User& u : c.recipients) noteUser(u);
    for (const Guild& g : guilds_)
        for (const auto& vs : g.voiceStates) { noteUser(vs.second.user); voice_[vs.first].push_back(vs.second); }
    ready_ = true;
}

// A channel is muted by its own override, else by its category's, else by its server's.
void State::resolveMutes(const MuteSettings& m) {
    muted_.clear();
    const std::set<std::string> mg(m.guilds.begin(), m.guilds.end()), mc(m.channels.begin(), m.channels.end()), um(m.unmutedChannels.begin(), m.unmutedChannels.end());
    for (const Guild& g : guilds_) {
        const bool guildMuted = mg.count(g.id) > 0;
        for (const Channel& c : g.channels) {
            bool muted = guildMuted;
            if (!c.parentId.empty()) { if (mc.count(c.parentId)) muted = true; else if (um.count(c.parentId)) muted = false; }
            if (mc.count(c.id)) muted = true; else if (um.count(c.id)) muted = false;
            if (muted) muted_.insert(c.id);
        }
    }
    for (const std::string& id : mc) muted_.insert(id);   // DMs and anything else muted by id
}

void State::refreshUnread(const Channel& c) {
    if (c.id.empty() || !c.isTextual()) return;
    const auto it = read_.find(c.id);
    if (it == read_.end()) return;   // never opened on any device: Discord shows no badge for it either
    if (!c.lastMessageId.empty() && snowflakeLess(it->second.ack, c.lastMessageId)) unread_.insert(c.id);
    else unread_.erase(c.id);
}

void State::noteUser(const User& u) {
    if (u.id.empty()) return;
    if (u.username.empty() && u.globalName.empty()) return;   // nothing worth remembering
    users_[u.id] = u;
}

User State::userById(const std::string& id) const {
    if (id == me_.id && !me_.id.empty()) return me_;
    const auto it = users_.find(id);
    if (it != users_.end()) return it->second;
    User u;
    u.id = id;
    return u;
}

bool State::mentionsMe(const Message& m) const {
    if (me_.id.empty()) return false;
    if (m.content.find("<@" + me_.id + ">") != std::string::npos || m.content.find("<@!" + me_.id + ">") != std::string::npos) return true;
    for (const auto& p : m.mentionNames) if (p.first == me_.id) return true;
    return false;
}

std::vector<VoiceMember> State::voiceMembers(const std::string& channelId) const {
    std::vector<VoiceMember> out;
    const auto it = voice_.find(channelId);
    if (it == voice_.end()) return out;
    for (VoiceMember m : it->second) {
        if (m.user.username.empty() && m.user.globalName.empty()) {
            const User known = userById(m.user.id);
            if (!known.username.empty() || !known.globalName.empty()) m.user = known;
        }
        out.push_back(m);
    }
    return out;
}

void State::setVoiceState(const std::string& channelId, const VoiceMember& m) {
    noteUser(m.user);
    for (auto& kv : voice_)
        kv.second.erase(std::remove_if(kv.second.begin(), kv.second.end(), [&](const VoiceMember& x) { return x.user.id == m.user.id; }), kv.second.end());
    if (!channelId.empty()) voice_[channelId].push_back(m);
    for (auto it = voice_.begin(); it != voice_.end();) it = it->second.empty() ? voice_.erase(it) : std::next(it);
}

const Guild* State::guild(const std::string& id) const {
    for (const Guild& g : guilds_)
        if (g.id == id) return &g;
    return nullptr;
}

const Channel* State::channel(const std::string& id) const {
    for (const Channel& c : dms_)
        if (c.id == id) return &c;
    for (const Guild& g : guilds_)
        for (const Channel& c : g.channels)
            if (c.id == id) return &c;
    return nullptr;
}

Channel* State::mutableChannel(const std::string& id) {
    return const_cast<Channel*>(static_cast<const State*>(this)->channel(id));
}

const std::vector<Message>* State::messages(const std::string& channelId) const {
    const auto it = messages_.find(channelId);
    return it == messages_.end() ? nullptr : &it->second;
}

void State::resolveNames(Message& m) const {
    if (m.content.find("<#") == std::string::npos) return;
    NameLookup names;
    names.users = m.mentionNames;
    for (size_t p = m.content.find("<#"); p != std::string::npos; p = m.content.find("<#", p + 2)) {
        const size_t end = m.content.find('>', p);
        if (end == std::string::npos) break;
        const std::string id = m.content.substr(p + 2, end - p - 2);
        if (const Channel* c = channel(id)) names.channels.emplace_back(id, c->name);
    }
    m.text = readableContent(m.content, names);
}

void State::trim(std::vector<Message>& v) {
    if (v.size() > kMaxMessagesPerChannel) v.erase(v.begin(), v.begin() + (long)(v.size() - kMaxMessagesPerChannel));
}

void State::setMessages(const std::string& channelId, std::vector<Message> msgs) {
    std::lock_guard<std::mutex> l(mutex_);
    for (Message& m : msgs) { resolveNames(m); noteUser(m.author); }
    trim(msgs);
    messages_[channelId] = std::move(msgs);
}

void State::prependMessages(const std::string& channelId, std::vector<Message> older) {
    std::lock_guard<std::mutex> l(mutex_);
    for (Message& m : older) resolveNames(m);
    std::vector<Message>& cur = messages_[channelId];
    // Drop anything already present (pages can overlap).
    older.erase(std::remove_if(older.begin(), older.end(), [&](const Message& m) {
        return std::any_of(cur.begin(), cur.end(), [&](const Message& c) { return c.id == m.id; });
    }), older.end());
    cur.insert(cur.begin(), older.begin(), older.end());
    if (cur.size() > kMaxMessagesPerChannel * 2) cur.resize(kMaxMessagesPerChannel * 2); // keep the newest side if huge
}

void State::setDms(std::vector<Channel> dms) {
    std::stable_sort(dms.begin(), dms.end(), [](const Channel& a, const Channel& b) { return snowflakeLess(b.lastMessageId, a.lastMessageId); });
    std::lock_guard<std::mutex> l(mutex_);
    dms_ = std::move(dms);
    for (const Channel& c : dms_) refreshUnread(c);   // READY's read states were kept: the DMs that arrive late get their badges now
}

void State::addLocalMessage(Message m) {
    std::lock_guard<std::mutex> l(mutex_);
    resolveNames(m);
    std::vector<Message>& v = messages_[m.channelId];
    for (const Message& e : v)
        if (e.id == m.id) return;
    v.push_back(std::move(m));
    trim(v);
}

Message* State::findMessage(const std::string& channelId, const std::string& messageId) {
    auto it = messages_.find(channelId);
    if (it == messages_.end()) return nullptr;
    for (Message& m : it->second)
        if (m.id == messageId) return &m;
    return nullptr;
}

void State::replaceMessage(const Message& m) {
    std::lock_guard<std::mutex> l(mutex_);
    if (Message* e = findMessage(m.channelId, m.id)) {
        Message n = m;
        resolveNames(n);
        *e = std::move(n);
    }
}

void State::removeMessage(const std::string& channelId, const std::string& messageId) {
    std::lock_guard<std::mutex> l(mutex_);
    auto it = messages_.find(channelId);
    if (it == messages_.end()) return;
    auto& v = it->second;
    v.erase(std::remove_if(v.begin(), v.end(), [&](const Message& m) { return m.id == messageId; }), v.end());
}

bool State::applyReactionLocal(const std::string& channelId, const std::string& messageId, const Emoji& e, bool add) {
    std::lock_guard<std::mutex> l(mutex_);
    Message* m = findMessage(channelId, messageId);
    if (!m) return false;
    for (size_t i = 0; i < m->reactions.size(); i++) {
        Reaction& r = m->reactions[i];
        if (!r.emoji.sameAs(e)) continue;
        if (add) {
            if (r.me) return false;
            r.me = true;
            r.count++;
        } else {
            if (!r.me) return false;
            r.me = false;
            if (--r.count <= 0) m->reactions.erase(m->reactions.begin() + (long)i);
        }
        return true;
    }
    if (!add) return false;
    Reaction r;
    r.emoji = e;
    r.count = 1;
    r.me = true;
    m->reactions.push_back(r);
    return true;
}

void State::setActiveChannel(const std::string& channelId) {
    std::lock_guard<std::mutex> l(mutex_);
    active_ = channelId;
    // Opening a channel is reading it (the caller tells Discord with markRead()). The old ack stays until then, so the screen can
    // still show where the new messages began.
    unread_.erase(channelId);
    auto it = read_.find(channelId);
    if (it != read_.end()) it->second.mentions = 0;
}

bool State::guildUnread(const Guild& g) const {
    for (const Channel& c : g.channels)
        if (unread_.count(c.id) && !muted_.count(c.id)) return true;
    return false;
}

int State::mentionCount(const std::string& channelId) const {
    const auto it = read_.find(channelId);
    return it == read_.end() ? 0 : it->second.mentions;
}

int State::guildMentions(const Guild& g) const {
    int n = 0;
    for (const Channel& c : g.channels) n += mentionCount(c.id);
    return n;
}

int State::dmMentions() const {
    int n = 0;
    for (const Channel& c : dms_) n += std::max(mentionCount(c.id), unread_.count(c.id) && !muted_.count(c.id) ? 1 : 0);
    return n;
}

int State::unreadDmCount() const {
    int n = 0;
    for (const Channel& c : dms_) n += isUnread(c.id) ? 1 : 0;
    return n;
}

const std::string& State::lastAck(const std::string& channelId) const {
    static const std::string none;
    const auto it = read_.find(channelId);
    return it == read_.end() ? none : it->second.ack;
}

std::vector<std::string> State::unreadChannelIds(const std::string& guildId, bool includeMuted) const {
    std::vector<std::string> out;
    auto want = [&](const Channel& c) { return (unread_.count(c.id) || mentionCount(c.id) > 0) && (includeMuted || !muted_.count(c.id) || mentionCount(c.id) > 0); };
    if (guildId.empty()) {
        for (const Channel& c : dms_) if (want(c)) out.push_back(c.id);
        return out;
    }
    const Guild* g = guild(guildId);
    if (!g) return out;
    for (const ChannelRow& r : channelRows(*g, false))   // the sidebar's order: first unread in the list, not in creation order
        if (!r.isCategory && want(*r.channel)) out.push_back(r.channel->id);
    return out;
}

bool State::hasUnreadSince(const std::string& channelId, std::string& ack) const {
    const auto it = read_.find(channelId);
    const Channel* c = channel(channelId);
    if (it == read_.end() || !c || c->lastMessageId.empty()) return false;
    if (!snowflakeLess(it->second.ack, c->lastMessageId)) return false;
    ack = it->second.ack;
    return true;
}

std::vector<State::AckItem> State::markRead(const std::string& channelId) {
    std::lock_guard<std::mutex> l(mutex_);
    std::vector<AckItem> out;
    const Channel* c = channel(channelId);
    if (!c) return out;
    ReadInfo& ri = read_[channelId];
    const bool had = unread_.count(channelId) > 0 || ri.mentions > 0;
    // The newest message we know of (the channel's, or the newest loaded one: the gateway keeps both current).
    std::string newest = c->lastMessageId;
    if (const auto* v = messages(channelId)) if (!v->empty() && snowflakeLess(newest, v->back().id)) newest = v->back().id;
    const bool moved = !newest.empty() && snowflakeLess(ri.ack, newest);
    unread_.erase(channelId);
    ri.mentions = 0;
    if (moved) ri.ack = newest;
    if ((had || moved) && !newest.empty()) out.push_back({channelId, newest});
    return out;
}

std::vector<State::AckItem> State::markGuildRead(const std::string& guildId) {
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> l(mutex_);
        if (guildId.empty()) { for (const Channel& c : dms_) ids.push_back(c.id); }
        else if (const Guild* g = guild(guildId)) for (const Channel& c : g->channels) if (c.isTextual()) ids.push_back(c.id);
    }
    std::vector<AckItem> out;
    for (const std::string& id : ids) {
        {   // only channels that have something: a server with 300 quiet channels must not send 300 requests
            std::lock_guard<std::mutex> l(mutex_);
            const auto it = read_.find(id);
            if (!unread_.count(id) && (it == read_.end() || it->second.mentions == 0)) continue;
        }
        const std::vector<AckItem> one = markRead(id);
        out.insert(out.end(), one.begin(), one.end());
    }
    return out;
}

std::string State::nameOfTyper(djson::View d, const std::string& channelId, const std::string& userId) const {
    const View member = d["member"];
    if (member.isObject()) {
        std::string n = nameOf(member, "nick");
        if (n.empty()) {
            const User u = parseUser(member["user"]);
            n = u.display();
        }
        if (!n.empty()) return n;
    }
    for (const Channel& c : dms_)
        if (c.id == channelId)
            for (const User& u : c.recipients)
                if (u.id == userId && !u.display().empty()) return u.display();
    auto it = messages_.find(channelId);
    if (it != messages_.end())
        for (auto m = it->second.rbegin(); m != it->second.rend(); ++m)
            if (m->author.id == userId && !m->author.display().empty()) return m->author.display();
    return "Someone";
}

std::vector<std::string> State::typingNames(const std::string& channelId) const {
    std::vector<std::string> out;
    auto it = typing_.find(channelId);
    if (it == typing_.end()) return out;
    const long long now = nowMs();
    for (auto t = it->second.rbegin(); t != it->second.rend(); ++t)
        if (t->until > now) out.push_back(t->name);
    return out;
}

Change State::applyDispatch(const std::string& ev, djson::View d) {
    Change ch;
    if (!d.valid()) return ch;

    if (ev == "MESSAGE_CREATE") {
        Message m = parseMessage(d);
        if (m.id.empty() || m.channelId.empty()) return ch;
        std::lock_guard<std::mutex> l(mutex_);
        resolveNames(m);
        noteUser(m.author);
        Channel* cch = mutableChannel(m.channelId);
        if (cch) cch->lastMessageId = m.id;
        if (m.author.id != me_.id && m.channelId != active_) {
            unread_.insert(m.channelId);   // something new, somewhere else
            // A ping: a DM (every message is one), a mention of us, or @everyone / @here. (A role mention needs our roles: not known.)
            if ((cch && cch->isDm()) || mentionsMe(m) || m.mentionEveryone) read_[m.channelId].mentions++;
        } else if (m.channelId == active_) {
            ReadInfo& ri = read_[m.channelId];   // being read right now: the ack follows (the app tells Discord a moment later)
            if (snowflakeLess(ri.ack, m.id)) ri.ack = m.id;
        } else if (m.author.id == me_.id) {
            ReadInfo& ri = read_[m.channelId];   // talking in a channel is reading it
            if (snowflakeLess(ri.ack, m.id)) ri.ack = m.id;
        }
        {   // a message ends that person's "is typing"
            auto ty = typing_.find(m.channelId);
            if (ty != typing_.end())
                ty->second.erase(std::remove_if(ty->second.begin(), ty->second.end(), [&](const Typing& t) { return t.userId == m.author.id; }), ty->second.end());
        }
        auto it = messages_.find(m.channelId);
        if (it != messages_.end()) {
            for (const Message& e : it->second)
                if (e.id == m.id) return ch; // already shown (our own send)
            it->second.push_back(m);
            trim(it->second);
        }
        ch.kind = Change::MessageNew;
        ch.channelId = m.channelId;
        ch.messageId = m.id;
    } else if (ev == "MESSAGE_UPDATE") {
        const std::string id = str(d, "id"), cid = str(d, "channel_id");
        std::lock_guard<std::mutex> l(mutex_);
        auto it = messages_.find(cid);
        if (it == messages_.end()) return ch;
        for (Message& e : it->second) {
            if (e.id != id) continue;
            // An update may carry only some fields (embeds resolving, for instance): merge what is there.
            if (d["content"].valid()) {
                Message n = parseMessage(d);
                resolveNames(n);
                if (logging() && e.content != n.content) {
                    e.editedFrom.push_back(e.text.empty() ? e.content : e.text);
                    if (e.editedFrom.size() > plugins::kMaxEditHistory) e.editedFrom.erase(e.editedFrom.begin());
                }
                e.content = n.content;
                e.text = n.text;
                e.mentionNames = n.mentionNames;
                e.edited = true;
            }
            if (d["embeds"].isArray()) { // links resolve into embeds a moment after the message is posted
                e.embeds.clear();
                for (const View& it : d["embeds"].items(20)) e.embeds.push_back(parseEmbed(it));
            }
            ch.kind = Change::MessageEdit;
            ch.channelId = cid;
            ch.messageId = id;
            break;
        }
    } else if (ev == "MESSAGE_DELETE") {
        const std::string id = str(d, "id"), cid = str(d, "channel_id");
        std::lock_guard<std::mutex> l(mutex_);
        auto it = messages_.find(cid);
        if (it == messages_.end()) return ch;
        auto& v = it->second;
        const size_t before = v.size();
        if (logging()) {
            bool found = false;
            for (Message& m : v) if (m.id == id) { m.deleted = true; found = true; }
            if (found) { ch.kind = Change::MessageEdit; ch.channelId = cid; ch.messageId = id; }
            return ch;
        }
        v.erase(std::remove_if(v.begin(), v.end(), [&](const Message& m) { return m.id == id; }), v.end());
        if (v.size() != before) {
            ch.kind = Change::MessageDelete;
            ch.channelId = cid;
            ch.messageId = id;
        }
    } else if (ev == "MESSAGE_REACTION_ADD" || ev == "MESSAGE_REACTION_REMOVE") {
        const std::string cid = str(d, "channel_id"), mid = str(d, "message_id"), uid = str(d, "user_id");
        const Emoji e = parseEmoji(d["emoji"]);
        const bool add = ev == "MESSAGE_REACTION_ADD";
        std::lock_guard<std::mutex> l(mutex_);
        Message* m = findMessage(cid, mid);
        if (!m) return ch;
        const bool mine = uid == me_.id;
        size_t idx = m->reactions.size();
        for (size_t i = 0; i < m->reactions.size(); i++)
            if (m->reactions[i].emoji.sameAs(e)) { idx = i; break; }
        if (add) {
            if (idx < m->reactions.size()) {
                Reaction& r = m->reactions[idx];
                if (mine && r.me) return ch;          // our own reaction coming back: already shown
                r.count++;
                if (mine) r.me = true;
            } else {
                Reaction r;
                r.emoji = e;
                r.count = 1;
                r.me = mine;
                m->reactions.push_back(r);
            }
        } else {
            if (idx >= m->reactions.size()) return ch;
            Reaction& r = m->reactions[idx];
            if (mine && !r.me) return ch;             // already removed locally
            if (mine) r.me = false;
            if (--r.count <= 0) m->reactions.erase(m->reactions.begin() + (long)idx);
        }
        ch.kind = Change::MessageEdit;
        ch.channelId = cid;
        ch.messageId = mid;
    } else if (ev == "MESSAGE_REACTION_REMOVE_ALL" || ev == "MESSAGE_REACTION_REMOVE_EMOJI") {
        const std::string cid = str(d, "channel_id"), mid = str(d, "message_id");
        std::lock_guard<std::mutex> l(mutex_);
        Message* m = findMessage(cid, mid);
        if (!m) return ch;
        if (ev == "MESSAGE_REACTION_REMOVE_ALL") {
            m->reactions.clear();
        } else {
            const Emoji e = parseEmoji(d["emoji"]);
            m->reactions.erase(std::remove_if(m->reactions.begin(), m->reactions.end(), [&](const Reaction& r) { return r.emoji.sameAs(e); }), m->reactions.end());
        }
        ch.kind = Change::MessageEdit;
        ch.channelId = cid;
        ch.messageId = mid;
    } else if (ev == "MESSAGE_ACK") {
        const std::string cid = str(d, "channel_id"), mid = str(d, "message_id");
        if (cid.empty()) return ch;
        std::lock_guard<std::mutex> l(mutex_);
        ReadInfo& ri = read_[cid];
        if (!mid.empty() && snowflakeLess(ri.ack, mid)) ri.ack = mid;
        ri.mentions = d["mention_count"].isNumber() ? std::max(0, d.integer("mention_count")) : 0;
        if (const Channel* c = channel(cid)) {
            if (c->lastMessageId.empty() || !snowflakeLess(ri.ack, c->lastMessageId)) unread_.erase(cid);
        } else {
            unread_.erase(cid);
        }
    } else if (ev == "TYPING_START") {
        const std::string cid = str(d, "channel_id"), uid = str(d, "user_id");
        std::lock_guard<std::mutex> l(mutex_);
        if (uid.empty() || uid == me_.id) return ch;
        std::vector<Typing>& v = typing_[cid];
        const long long now = nowMs();
        v.erase(std::remove_if(v.begin(), v.end(), [&](const Typing& t) { return t.until <= now || t.userId == uid; }), v.end());
        v.push_back({uid, nameOfTyper(d, cid, uid), now + 10000}); // Discord shows "typing" for about ten seconds
    } else if (ev == "GUILD_EMOJIS_UPDATE") {
        const std::string gid = str(d, "guild_id");
        std::lock_guard<std::mutex> l(mutex_);
        for (Guild& g : guilds_) {
            if (g.id != gid) continue;
            g.emojis.clear();
            for (const View& it : d["emojis"].items(1000)) {
                Emoji e = parseEmoji(it);
                if (!e.id.empty() && !e.name.empty()) g.emojis.push_back(e);
            }
        }
        ch.kind = Change::ChannelsChanged;
    } else if (ev == "GUILD_STICKERS_UPDATE") {
        const std::string gid = str(d, "guild_id");
        std::lock_guard<std::mutex> l(mutex_);
        for (Guild& g : guilds_) if (g.id == gid) parseStickers(d["stickers"], g.stickers);
        ch.kind = Change::ChannelsChanged;
    } else if (ev == "VOICE_STATE_UPDATE") {
        std::string cid;
        VoiceMember m = parseVoiceMember(d, &cid);
        if (m.user.id.empty()) return ch;
        std::lock_guard<std::mutex> l(mutex_);
        setVoiceState(cid, m);
        ch.kind = Change::ChannelsChanged;
    } else if (ev == "CALL_CREATE" || ev == "CALL_UPDATE") {
        const std::string cid = str(d, "channel_id");
        const View vs = d["voice_states"];
        if (cid.empty() || !vs.isArray()) return ch;
        std::lock_guard<std::mutex> l(mutex_);
        voice_.erase(cid);
        for (const View& it : vs.items(5000)) {
            std::string ignored;
            VoiceMember m = parseVoiceMember(it, &ignored);
            if (!m.user.id.empty()) { noteUser(m.user); voice_[cid].push_back(m); }
        }
        ch.kind = Change::ChannelsChanged;
    } else if (ev == "CALL_DELETE") {
        const std::string cid = str(d, "channel_id");
        std::lock_guard<std::mutex> l(mutex_);
        voice_.erase(cid);
        ch.kind = Change::ChannelsChanged;
    } else if (ev == "GUILD_CREATE") {
        Guild g = parseGuild(d);
        if (g.id.empty()) return ch;
        std::lock_guard<std::mutex> l(mutex_);
        for (auto& kv : voice_) {   // the guild is being (re)sent: its old voice rosters are replaced by what it lists now
            const Channel* c = nullptr;
            for (const Guild& og : guilds_) { if (og.id != g.id) continue; for (const Channel& oc : og.channels) if (oc.id == kv.first) c = &oc; }
            if (c) kv.second.clear();
        }
        for (const auto& vs : g.voiceStates) { noteUser(vs.second.user); voice_[vs.first].push_back(vs.second); }
        auto it = std::find_if(guilds_.begin(), guilds_.end(), [&](const Guild& x) { return x.id == g.id; });
        if (it != guilds_.end()) *it = std::move(g);
        else guilds_.push_back(std::move(g));
        ch.kind = Change::ChannelsChanged;
    } else if (ev == "GUILD_DELETE") {
        const std::string id = str(d, "id");
        std::lock_guard<std::mutex> l(mutex_);
        guilds_.erase(std::remove_if(guilds_.begin(), guilds_.end(), [&](const Guild& g) { return g.id == id; }), guilds_.end());
        ch.kind = Change::ChannelsChanged;
    } else if (ev == "CHANNEL_CREATE" || ev == "CHANNEL_UPDATE") {
        Channel c = parseChannel(d);
        if (c.id.empty()) return ch;
        std::lock_guard<std::mutex> l(mutex_);
        if (c.isDm()) {
            auto it = std::find_if(dms_.begin(), dms_.end(), [&](const Channel& x) { return x.id == c.id; });
            if (it != dms_.end()) *it = c;
            else dms_.insert(dms_.begin(), c);
        } else {
            for (Guild& g : guilds_) {
                if (g.id != c.guildId) continue;
                auto it = std::find_if(g.channels.begin(), g.channels.end(), [&](const Channel& x) { return x.id == c.id; });
                if (it != g.channels.end()) *it = c;
                else g.channels.push_back(c);
            }
        }
        ch.kind = Change::ChannelsChanged;
    } else if (ev == "CHANNEL_DELETE") {
        const std::string id = str(d, "id");
        std::lock_guard<std::mutex> l(mutex_);
        dms_.erase(std::remove_if(dms_.begin(), dms_.end(), [&](const Channel& c) { return c.id == id; }), dms_.end());
        for (Guild& g : guilds_)
            g.channels.erase(std::remove_if(g.channels.begin(), g.channels.end(), [&](const Channel& c) { return c.id == id; }), g.channels.end());
        ch.kind = Change::ChannelsChanged;
    }
    return ch;
}

std::vector<ChannelRow> State::channelRows(const Guild& g, bool withVoice) {
    std::vector<const Channel*> cats, plain;
    for (const Channel& c : g.channels) {
        if (c.type == CT_Category) cats.push_back(&c);
        else if (c.type == CT_Text || c.type == CT_Announcement) plain.push_back(&c);
        else if (withVoice && (c.type == CT_Voice || c.type == CT_Stage)) plain.push_back(&c);
    }
    auto isVoice = [](const Channel* c) { return c->type == CT_Voice || c->type == CT_Stage; };
    auto byPos = [&](const Channel* a, const Channel* b) {
        if (isVoice(a) != isVoice(b)) return !isVoice(a);   // text before voice, as the desktop client does
        return a->position != b->position ? a->position < b->position : snowflakeLess(a->id, b->id);
    };
    auto catByPos = [](const Channel* a, const Channel* b) { return a->position != b->position ? a->position < b->position : snowflakeLess(a->id, b->id); };
    std::sort(cats.begin(), cats.end(), catByPos);
    std::sort(plain.begin(), plain.end(), byPos);

    std::vector<ChannelRow> rows;
    for (const Channel* c : plain)
        if (c->parentId.empty()) rows.push_back({false, c});
    for (const Channel* cat : cats) {
        std::vector<ChannelRow> kids;
        for (const Channel* c : plain)
            if (c->parentId == cat->id) kids.push_back({false, c});
        if (kids.empty()) continue; // a category with nothing to show is hidden
        rows.push_back({true, cat});
        rows.insert(rows.end(), kids.begin(), kids.end());
    }
    return rows;
}

} // namespace discord
