// Plain data for what DiiscordU shows. Ids are strings (Discord snowflakes do not fit a double, and JSON parsers
// that go through double lose them); compare them with snowflakeLess().
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace discord {

struct User {
    std::string id, username, globalName, avatar;
    bool bot = false;
    const std::string& display() const { return globalName.empty() ? username : globalName; }
};

enum ChannelType { CT_Text = 0, CT_DM = 1, CT_Voice = 2, CT_GroupDM = 3, CT_Category = 4, CT_Announcement = 5,
                   CT_AnnouncementThread = 10, CT_PublicThread = 11, CT_PrivateThread = 12, CT_Stage = 13, CT_Forum = 15 };

struct Channel {
    std::string id, guildId, name, parentId, lastMessageId, topic;
    int type = CT_Text;
    int position = 0;
    std::vector<User> recipients; // DMs
    bool isTextual() const { return type == CT_Text || type == CT_Announcement || type == CT_DM || type == CT_GroupDM; }
    bool isDm() const { return type == CT_DM || type == CT_GroupDM; }
    std::string displayName() const; // "general", or the other person's / people's names for a DM
};

// An emoji: a custom server emoji (has an id) or a unicode one (id empty, `name` is the character(s)).
struct Emoji {
    std::string id, name;
    bool animated = false;
    int stickerFormat = 0;   // > 0: this is a sticker, not an emoji (1 PNG, 2 APNG, 4 GIF; Lottie ones are not kept)
    bool isSticker() const { return stickerFormat > 0; }
    bool isCustom() const { return !id.empty(); }
    // What the reactions URL wants before percent-encoding: "name:id" for custom, the characters for unicode.
    std::string apiKey() const { return isCustom() ? name + ":" + id : name; }
    // The same emoji? (Unicode ones differ by an invisible variation selector between sources: ignored.)
    bool sameAs(const Emoji& o) const;
};

struct Reaction {
    Emoji emoji;
    int count = 0;
    bool me = false;   // did we react with it
};

struct Attachment {
    std::string id, filename, url, proxyUrl, contentType;
    int width = 0, height = 0;
    bool isImage() const;
    const std::string& source() const { return proxyUrl.empty() ? url : proxyUrl; }
};

// An image inside an embed (or its thumbnail / video preview). `proxyUrl` is Discord's own copy and is the one to fetch.
struct EmbedMedia {
    std::string url, proxyUrl;
    int width = 0, height = 0;
    bool valid() const { return !url.empty() || !proxyUrl.empty(); }
    const std::string& source() const { return proxyUrl.empty() ? url : proxyUrl; }
};

struct EmbedField {
    std::string name, value;
    bool inlineField = false;
};

// Link previews, bot cards, GIFs from Tenor/Giphy ("gifv"), pictures ("image"), videos (a preview image only).
struct Embed {
    std::string type, title, description, url, authorName, footerText, providerName;
    int color = -1;                  // 0xRRGGBB, -1 when none
    EmbedMedia image, thumbnail, video;
    std::vector<EmbedField> fields;
    // GIFs and plain pictures are shown as just the picture, without a card around it.
    bool isBareMedia() const { return (type == "gifv" || type == "image") && title.empty() && description.empty(); }
    // The picture that stands for this embed, preferring the big one.
    const EmbedMedia& picture() const { return image.valid() ? image : thumbnail.valid() ? thumbnail : video; }
};

struct Message {
    std::string id, channelId;
    User author;
    std::string content;           // as Discord sent it (mentions as <@id>)
    std::string text;              // `content` with mentions / emoji / channels made readable
    std::vector<std::pair<std::string, std::string>> mentionNames; // user id -> name, from the message's own `mentions`
    std::string timestamp;         // ISO 8601
    int type = 0;                  // 0 default, 19 reply, ... (others are system messages)
    bool edited = false;
    bool deleted = false;                       // Message logger: it was deleted on Discord, kept here
    std::vector<std::string> editedFrom;        // Message logger: what it said before each edit (oldest first)
    bool mentionEveryone = false;  // @everyone / @here in the message
    std::string replyToId;
    std::string replyAuthor, replySnippet;
    std::vector<Attachment> attachments;
    std::vector<Embed> embeds;
    std::vector<Reaction> reactions;
    int stickerCount = 0;
    bool isSystem() const { return type != 0 && type != 19 && type != 20; }
};

// Somebody sitting in a voice channel (or in a DM call): who, and whether they muted / deafened themselves or were muted by a moderator.
struct VoiceMember {
    User user;
    bool selfMute = false, selfDeaf = false, serverMute = false, serverDeaf = false;
    bool selfVideo = false;    // their camera is on
    bool selfStream = false;   // they are sharing their screen (Go Live)
    bool muted() const { return selfMute || serverMute || selfDeaf || serverDeaf; }
    bool deafened() const { return selfDeaf || serverDeaf; }
};

struct Guild {
    std::string id, name, icon;
    std::vector<Channel> channels;
    std::vector<Emoji> emojis;   // the server's own emoji
    std::vector<Emoji> stickers; // the server's own stickers (Emoji with stickerFormat set)
    std::vector<std::pair<std::string, VoiceMember>> voiceStates;   // (voice channel id, member) as the server listed them when it sent the guild
};

// Snowflake order = creation order: shorter is older, equal lengths compare as text.
inline bool snowflakeLess(const std::string& a, const std::string& b) {
    return a.size() != b.size() ? a.size() < b.size() : a < b;
}

// "2026-11-06T18:04:05.123000+00:00" -> "18:04"; and a date label for separators ("2026-11-06").
std::string clockOf(const std::string& iso);
std::string dateOf(const std::string& iso);
// Minutes since the epoch of an ISO timestamp (UTC), 0 when unreadable. Only used to group messages.
long long minutesOf(const std::string& iso);

} // namespace discord
