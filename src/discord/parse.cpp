#include "parse.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#include "../util/json_safe.h"

namespace discord {

namespace {

using djson::View;

// Everything below reads untrusted JSON through djson::View: wrong types give defaults, strings are length-bounded,
// ids must look like ids (they end up in URL paths), and array walks are capped.
std::string text(const View& o, const char* key) { return o.str(key, djson::kMaxText); }
std::string name(const View& o, const char* key) { return o.str(key, djson::kMaxName); }
std::string url(const View& o, const char* key) { return o.str(key, djson::kMaxUrl); }
std::string id(const View& o, const char* key) { return o.id(key); }
int num(const View& o, const char* key, int def = 0) { return o.integer(key, def); }
bool flag(const View& o, const char* key) { return o.flag(key); }

constexpr size_t kMaxAttachments = 20, kMaxEmbeds = 20, kMaxReactions = 50, kMaxFields = 25, kMaxMentions = 200;
constexpr size_t kMaxRecipients = 50, kMaxGuilds = 2000, kMaxChannels = 5000, kMaxVoiceStates = 5000, kMaxEmojis = 1000, kMaxDms = 5000;

std::string lookup(const std::vector<std::pair<std::string, std::string>>& v, const std::string& id) {
    for (const auto& p : v)
        if (p.first == id) return p.second;
    return "";
}

} // namespace

std::string Channel::displayName() const {
    if (!isDm()) return name;
    if (!name.empty()) return name; // a named group DM
    std::string out;
    for (const User& u : recipients) {
        if (!out.empty()) out += ", ";
        out += u.display();
    }
    return out.empty() ? "Direct message" : out;
}

bool Attachment::isImage() const {
    if (contentType.compare(0, 6, "image/") == 0) return true;
    std::string f = filename;
    for (char& c : f) c = (char)tolower((unsigned char)c);
    for (const char* ext : {".png", ".jpg", ".jpeg", ".gif", ".webp"}) {
        const size_t n = strlen(ext);
        if (f.size() > n && f.compare(f.size() - n, n, ext) == 0) return true;
    }
    return false;
}

std::string clockOf(const std::string& iso) { return iso.size() >= 16 && iso[10] == 'T' ? iso.substr(11, 5) : ""; }
std::string dateOf(const std::string& iso) { return iso.size() >= 10 ? iso.substr(0, 10) : ""; }

// n digits at iso[pos..], or -1 when any of them is not a digit.
static int digitsAt(const std::string& iso, size_t pos, size_t n) {
    int v = 0;
    for (size_t i = 0; i < n; i++) {
        const char c = iso[pos + i];
        if (c < '0' || c > '9') return -1;
        v = v * 10 + (c - '0');
    }
    return v;
}

long long minutesOf(const std::string& iso) {
    // "YYYY-MM-DDTHH:MM..." read at fixed positions (no sscanf).
    if (iso.size() < 16 || iso[4] != '-' || iso[7] != '-' || iso[10] != 'T' || iso[13] != ':') return 0;
    int y = digitsAt(iso, 0, 4), mo = digitsAt(iso, 5, 2), d = digitsAt(iso, 8, 2), h = digitsAt(iso, 11, 2), mi = digitsAt(iso, 14, 2);
    if (y < 0 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59) return 0;
    // days from civil (Howard Hinnant)
    y -= mo <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long long days = era * 146097 + (long long)doe - 719468;
    return days * 1440 + h * 60 + mi;
}

User parseUser(View j) {
    User u;
    u.id = id(j, "id");
    u.username = name(j, "username");
    u.globalName = name(j, "global_name");
    u.avatar = name(j, "avatar");
    u.bot = flag(j, "bot");
    return u;
}

Channel parseChannel(View j, const std::string& guildId) {
    Channel c;
    c.id = id(j, "id");
    c.guildId = guildId.empty() ? id(j, "guild_id") : guildId;
    c.name = name(j, "name");
    c.parentId = id(j, "parent_id");
    c.lastMessageId = id(j, "last_message_id");
    c.topic = text(j, "topic");
    c.type = num(j, "type");
    c.position = num(j, "position");
    for (const View& it : j["recipients"].items(kMaxRecipients)) c.recipients.push_back(parseUser(it));
    return c;
}

Attachment parseAttachment(View j) {
    Attachment a;
    a.id = id(j, "id");
    a.filename = name(j, "filename");
    a.url = url(j, "url");
    a.proxyUrl = url(j, "proxy_url");
    a.contentType = name(j, "content_type");
    a.width = num(j, "width");
    a.height = num(j, "height");
    return a;
}

std::string readableContent(const std::string& s, const NameLookup& names) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] != '<') { out += s[i++]; continue; }
        const size_t end = s.find('>', i);
        if (end == std::string::npos || end - i > 80) { out += s[i++]; continue; }
        const std::string tag = s.substr(i + 1, end - i - 1);
        auto digits = [](const std::string& t) { return !t.empty() && std::all_of(t.begin(), t.end(), ::isdigit); };
        bool handled = false;
        if (tag.size() > 1 && tag[0] == '@') {
            std::string id = tag.substr(1);
            if (!id.empty() && id[0] == '!') id.erase(0, 1);
            if (!id.empty() && id[0] == '&') {
                if (digits(id.substr(1))) { out += "@role"; handled = true; }
            } else if (digits(id)) {
                const std::string n = lookup(names.users, id);
                out += "@" + (n.empty() ? std::string("user") : n);
                handled = true;
            }
        } else if (tag.size() > 1 && tag[0] == '#' && digits(tag.substr(1))) {
            const std::string n = lookup(names.channels, tag.substr(1));
            out += "#" + (n.empty() ? std::string("channel") : n);
            handled = true;
        } else if (tag.compare(0, 1, ":") == 0 || tag.compare(0, 2, "a:") == 0) {
            const size_t c1 = tag.find(':');
            const size_t c2 = tag.find(':', c1 + 1);
            if (c2 != std::string::npos && digits(tag.substr(c2 + 1))) {
                out += ":" + tag.substr(c1 + 1, c2 - c1 - 1) + ":";
                handled = true;
            }
        }
        if (handled) i = end + 1;
        else out += s[i++];
    }
    return out;
}

static EmbedMedia parseMedia(View o) {
    EmbedMedia m;
    if (!o.isObject()) return m;
    m.url = url(o, "url");
    m.proxyUrl = url(o, "proxy_url");
    m.width = num(o, "width");
    m.height = num(o, "height");
    return m;
}

std::string stripMarkdownLinks(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '[') {
            const size_t close = s.find(']', i + 1);
            if (close != std::string::npos && close + 1 < s.size() && s[close + 1] == '(') {
                const size_t end = s.find(')', close + 2);
                if (end != std::string::npos) {
                    out.append(s, i + 1, close - i - 1);
                    i = end + 1;
                    continue;
                }
            }
        } else if (s[i] == '<' && s.compare(i, 5, "<http") == 0) {
            const size_t end = s.find('>', i);
            if (end != std::string::npos && s.find(' ', i) > end) {
                out.append(s, i + 1, end - i - 1);
                i = end + 1;
                continue;
            }
        }
        out += s[i++];
    }
    return out;
}

static std::string withoutVariationSelector(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (i + 2 < s.size() + 0 && (unsigned char)s[i] == 0xEF && (unsigned char)s[i + 1] == 0xB8 && (unsigned char)s[i + 2] == 0x8F) { i += 2; continue; } // U+FE0F
        out += s[i];
    }
    return out;
}

bool Emoji::sameAs(const Emoji& o) const {
    if (isCustom() || o.isCustom()) return id == o.id;
    return withoutVariationSelector(name) == withoutVariationSelector(o.name);
}

Emoji parseEmoji(View j) {
    Emoji e;
    e.id = id(j, "id");
    e.name = name(j, "name");
    e.animated = flag(j, "animated");
    return e;
}

Embed parseEmbed(View j) {
    Embed e;
    e.type = name(j, "type");
    e.title = text(j, "title");
    e.description = stripMarkdownLinks(text(j, "description"));
    e.url = url(j, "url");
    e.color = j["color"].isNumber() ? j.integer("color") : -1;
    e.authorName = name(j["author"], "name");
    e.footerText = text(j["footer"], "text");
    e.providerName = name(j["provider"], "name");
    e.image = parseMedia(j["image"]);
    e.thumbnail = parseMedia(j["thumbnail"]);
    e.video = parseMedia(j["video"]);
    if (e.video.valid() && e.video.proxyUrl.empty() && e.video.url.find(".mp4") != std::string::npos) e.video = EmbedMedia(); // a video file is not a picture
    for (const View& it : j["fields"].items(kMaxFields)) {
        EmbedField field;
        field.name = stripMarkdownLinks(text(it, "name"));
        field.value = stripMarkdownLinks(text(it, "value"));
        field.inlineField = flag(it, "inline");
        if (!field.name.empty() || !field.value.empty()) e.fields.push_back(field);
    }
    return e;
}

Message parseMessage(View j) {
    Message m;
    m.id = id(j, "id");
    m.channelId = id(j, "channel_id");
    m.author = parseUser(j["author"]);
    m.content = text(j, "content");
    m.timestamp = j.str("timestamp", 64);
    m.type = num(j, "type");
    m.edited = j["edited_timestamp"].isString();
    for (const View& it : j["attachments"].items(kMaxAttachments)) m.attachments.push_back(parseAttachment(it));
    for (const View& it : j["embeds"].items(kMaxEmbeds)) m.embeds.push_back(parseEmbed(it));
    for (const View& it : j["reactions"].items(kMaxReactions)) {
        Reaction r;
        r.emoji = parseEmoji(it["emoji"]);
        r.count = num(it, "count");
        r.me = flag(it, "me");
        if ((!r.emoji.name.empty() || !r.emoji.id.empty()) && r.count > 0) m.reactions.push_back(r);
    }
    m.mentionEveryone = flag(j, "mention_everyone");
    m.stickerCount = (int)j["sticker_items"].size();

    NameLookup names;
    for (const View& it : j["mentions"].items(kMaxMentions)) {
        const User u = parseUser(it);
        names.users.emplace_back(u.id, u.display());
    }
    m.mentionNames = names.users;
    m.text = readableContent(m.content, names);

    m.replyToId = id(j["message_reference"], "message_id");
    const View r = j["referenced_message"];
    if (r.isObject()) {
        const User ru = parseUser(r["author"]);
        m.replyAuthor = ru.display();
        std::string snip = readableContent(text(r, "content"), NameLookup());
        std::replace(snip.begin(), snip.end(), '\n', ' ');
        if (snip.size() > 90) snip = djson::truncateUtf8(snip, 90) + "...";
        m.replySnippet = snip;
    }
    return m;
}

VoiceMember parseVoiceMember(View j, std::string* channelId) {
    VoiceMember m;
    const View user = j["member"]["user"];
    if (user.isObject()) m.user = parseUser(user);
    if (m.user.id.empty()) m.user.id = id(j, "user_id");
    m.selfMute = flag(j, "self_mute");
    m.selfDeaf = flag(j, "self_deaf");
    m.serverMute = flag(j, "mute");
    m.serverDeaf = flag(j, "deaf");
    m.selfVideo = flag(j, "self_video");
    m.selfStream = flag(j, "self_stream");
    if (channelId) *channelId = id(j, "channel_id");   // null when they left: id() gives ""
    return m;
}

void parseStickers(View arr, std::vector<Emoji>& out) {
    out.clear();
    for (const View& it : arr.items(kMaxEmojis)) {
        Emoji e;
        e.id = id(it, "id");
        e.name = name(it, "name");
        e.stickerFormat = it.integer("format_type");
        if (e.id.empty() || e.name.empty() || (e.stickerFormat != 1 && e.stickerFormat != 2 && e.stickerFormat != 4)) continue;   // Lottie cannot be shown as a picture
        e.animated = e.stickerFormat != 1;
        out.push_back(e);
    }
}

Guild parseGuild(View j) {
    Guild g;
    g.id = id(j, "id");
    const View props = j["properties"];
    const View src = props.isObject() ? props : j;
    g.name = name(src, "name");
    g.icon = name(src, "icon");
    for (const View& it : j["channels"].items(kMaxChannels)) g.channels.push_back(parseChannel(it, g.id));
    // threads are not shown yet
    for (const View& it : j["voice_states"].items(kMaxVoiceStates)) {
        std::string cid;
        VoiceMember m = parseVoiceMember(it, &cid);
        if (!cid.empty() && !m.user.id.empty()) g.voiceStates.push_back({cid, m});
    }
    for (const View& it : j["emojis"].items(kMaxEmojis)) {
        Emoji e = parseEmoji(it);
        if (!e.id.empty() && !e.name.empty() && !it["available"].isFalse()) g.emojis.push_back(e);
    }
    parseStickers(j["stickers"], g.stickers);
    return g;
}

Ready parseReady(View d) {
    Ready r;
    r.me = parseUser(d["user"]);
    r.sessionId = name(d, "session_id");
    r.resumeUrl = url(d, "resume_gateway_url");
    for (const View& it : d["guilds"].items(kMaxGuilds)) r.guilds.push_back(parseGuild(it));
    for (const View& it : d["private_channels"].items(kMaxDms)) r.dms.push_back(parseChannel(it));
    // Newest conversation first.
    std::stable_sort(r.dms.begin(), r.dms.end(), [](const Channel& a, const Channel& b) {
        return snowflakeLess(b.lastMessageId, a.lastMessageId);
    });
    // read_state: older payloads send the array, newer ones {entries: [...], version, partial}.
    {
        const View rs = d["read_state"];
        const View list = rs.isArray() ? rs : (rs.isObject() ? rs["entries"] : View());
        for (const View& it : list.items(kMaxGuilds * 8)) {
            ReadEntry e;
            e.channelId = it.id("id");
            if (e.channelId.empty()) e.channelId = it.id("channel_id");
            e.lastAckId = it.id("last_message_id");
            if (it["mention_count"].isNumber()) e.mentions = std::max(0, it.integer("mention_count"));
            if (!e.channelId.empty()) r.readStates.push_back(std::move(e));
        }
    }
    // user_guild_settings: {entries: [...]} or a plain array; every entry has guild_id (null for DMs), muted, channel_overrides.
    {
        const View gs = d["user_guild_settings"];
        const View list = gs.isArray() ? gs : (gs.isObject() ? gs["entries"] : View());
        for (const View& it : list.items(kMaxGuilds * 2)) {
            const std::string gid = it.id("guild_id");
            if (!gid.empty() && flag(it, "muted")) r.mutes.guilds.push_back(gid);
            for (const View& o : it["channel_overrides"].items(500)) {
                const std::string cid = o.id("channel_id");
                if (cid.empty()) continue;
                if (flag(o, "muted")) r.mutes.channels.push_back(cid);
                else if (o["muted"].isFalse()) r.mutes.unmutedChannels.push_back(cid);
            }
        }
    }
    for (const View& it : d["user_settings"]["guild_positions"].items(kMaxGuilds))
        if (it.isString()) r.guildOrder.push_back(it.asString(djson::kMaxId));
    return r;
}

} // namespace discord
