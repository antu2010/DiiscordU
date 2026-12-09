// What the client knows right now: who we are, the servers and their channels, the DMs, and the messages loaded per
// channel. The network threads write it, the UI thread reads it: hold mutex() while touching it. Big payloads (READY)
// are parsed OFF the lock (parseReady) and swapped in with applyReady(), so the UI never waits for a parse.
#pragma once
#include <functional>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "../plugins/plugin.h"
#include "model.h"
#include "parse.h"

#include "../util/json_safe.h"

namespace discord {

struct Change {
    enum Kind { None, Ready, MessageNew, MessageEdit, MessageDelete, ChannelsChanged } kind = None;
    std::string channelId, messageId;
};

// One row of a server's channel list, in display order.
struct ChannelRow {
    bool isCategory = false;
    const Channel* channel = nullptr; // the category itself, or a text channel
};

class State {
public:
    static const size_t kMaxMessagesPerChannel = 200;

    std::mutex& mutex() const { return mutex_; }

    // ---- writers (take the lock themselves) ----
    void applyReady(Ready&& r);
    Change applyDispatch(const std::string& event, djson::View d);
    // `msgs` oldest first. Replaces what is loaded for the channel (the first page).
    void setMessages(const std::string& channelId, std::vector<Message> msgs);
    // Older messages, oldest first, put in front.
    void prependMessages(const std::string& channelId, std::vector<Message> older);
    void setDms(std::vector<Channel> dms); // newest conversation first
    void addLocalMessage(Message m); // a message we sent, shown at once (the gateway echo is then ignored)
    void replaceMessage(const Message& m);                                   // an edited message (the REST answer)
    void removeMessage(const std::string& channelId, const std::string& messageId);
    // Plugins: when one of them keeps deleted messages, a message deleted by somebody else stays in the list marked `deleted`, and an
    // edited one keeps what it said before. (Not owned; set once at start-up.)
    void setPlugins(const plugins::Registry* r) { plugins_ = r; }
    // Our own reaction, shown before the server confirms it (its echo through the gateway is then ignored). true if it changed anything.
    bool applyReactionLocal(const std::string& channelId, const std::string& messageId, const Emoji& e, bool add);
    // The channel the user is looking at: messages arriving there are not "unread".
    void setActiveChannel(const std::string& channelId);
    // Reading: marks locally and says what Discord should be told (one entry per channel that really had something new).
    struct AckItem { std::string channelId, messageId; };
    std::vector<AckItem> markRead(const std::string& channelId);
    std::vector<AckItem> markGuildRead(const std::string& guildId);   // "" = every direct message
    void setClock(std::function<long long()> nowMs) { clock_ = std::move(nowMs); }   // tests
    void clear();

    // ---- readers (caller holds mutex()) ----
    bool ready() const { return ready_; }
    const User& me() const { return me_; }
    const std::vector<Guild>& guilds() const { return guilds_; }
    const std::vector<Channel>& dms() const { return dms_; }
    const Guild* guild(const std::string& id) const;
    const Channel* channel(const std::string& id) const; // any guild or DM
    const std::vector<Message>* messages(const std::string& channelId) const;
    // `withVoice`: voice and stage channels too (text first, then voice, inside each category), the way the desktop client lists them.
    static std::vector<ChannelRow> channelRows(const Guild& g, bool withVoice = false);
    // Who is in a voice channel / DM call right now. Names come from what the server sent, else from every user seen so far.
    std::vector<VoiceMember> voiceMembers(const std::string& channelId) const;
    // A user seen anywhere (messages, DMs, voice states, us). `id` only, empty names, when never seen.
    User userById(const std::string& id) const;
    // Is our own message a mention / reply target of us? (for notifications)
    bool mentionsMe(const Message& m) const;
    // Who is typing in a channel right now (other people, not us), newest first.
    std::vector<std::string> typingNames(const std::string& channelId) const;
    const std::string& activeChannel() const { return active_; }
    // ---- unread / mentions. A muted channel (itself, its category or its server) shows no plain "unread" but keeps its mention count.
    bool isUnread(const std::string& channelId) const { return unread_.count(channelId) > 0 && !muted_.count(channelId); }
    bool isMuted(const std::string& channelId) const { return muted_.count(channelId) > 0; }
    bool guildUnread(const Guild& g) const;                 // any channel with something new (muted ones do not count)
    int mentionCount(const std::string& channelId) const;   // how many messages ping us there (every unread message in a DM)
    int guildMentions(const Guild& g) const;                // the sum over the server's channels: the red badge on its icon
    int dmMentions() const;                                  // the sum over the DMs: the red badge on Home
    int unreadDmCount() const;                               // conversations with something new
    const std::string& lastAck(const std::string& channelId) const;   // the newest message we have read there ("" = unknown)
    // The channels of a server (guildId "" = the direct messages) that have something new, in the order the sidebar lists them.
    std::vector<std::string> unreadChannelIds(const std::string& guildId, bool includeMuted = false) const;
    // Did reading stop before the channel's newest message? `ack` gets where it stopped ("" = it was never read). Muted channels count.
    bool hasUnreadSince(const std::string& channelId, std::string& ack) const;

private:
    const plugins::Registry* plugins_ = nullptr;
    bool logging() const { return plugins_ && plugins_->keepDeletedMessages(); }
    Channel* mutableChannel(const std::string& id);
    // Rebuilds m.text so <#id> channel links show the channel's name (names are only known here). Caller holds the lock.
    void resolveNames(Message& m) const;
    void trim(std::vector<Message>& v);

    struct Typing { std::string userId, name; long long until = 0; };
    long long nowMs() const;
    std::string nameOfTyper(djson::View d, const std::string& channelId, const std::string& userId) const;
    Message* findMessage(const std::string& channelId, const std::string& messageId);

    mutable std::mutex mutex_;
    std::function<long long()> clock_;
    std::map<std::string, std::vector<Typing>> typing_;
    std::set<std::string> unread_;                              // channels with something newer than we read
    struct ReadInfo { std::string ack; int mentions = 0; };
    std::map<std::string, ReadInfo> read_;                      // READY's read_state + what we learn live
    std::set<std::string> muted_;                               // channels that are muted (resolved through category and server)
    void resolveMutes(const MuteSettings& m);
    void refreshUnread(const Channel& c);                       // lock held: unread_ for one channel from its last message and ack
    std::string active_;
    bool ready_ = false;
    User me_;
    std::vector<Guild> guilds_;
    std::vector<Channel> dms_;
    std::map<std::string, std::vector<Message>> messages_;
    std::map<std::string, std::vector<VoiceMember>> voice_;   // channel id -> members
    std::map<std::string, User> users_;                       // everybody seen so far, by id
    void noteUser(const User& u);                             // lock held
    void setVoiceState(const std::string& channelId, const VoiceMember& m);   // lock held; empty channelId = left
};

} // namespace discord
