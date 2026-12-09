// JSON (nlohmann, through djson::View) -> model. Pure functions, host-tested (tests/host/test_model.cpp). They never throw and tolerate
// missing fields: Discord adds fields all the time and user-account payloads differ from bot ones.
#pragma once
#include <string>
#include <vector>

#include "model.h"

#include "../util/json_safe.h"

namespace discord {

User parseUser(djson::View j);
Channel parseChannel(djson::View j, const std::string& guildId = "");
Attachment parseAttachment(djson::View j);
Embed parseEmbed(djson::View j);
Emoji parseEmoji(djson::View j);
// [text](https://link) -> text, <https://link> -> https://link: embeds use markdown links, the screen has no links to click.
std::string stripMarkdownLinks(const std::string& s);
// Mentions, custom emoji and channel links in `content` are made readable using the message's own `mentions`.
Message parseMessage(djson::View j);
// One entry of a voice_states list / a VOICE_STATE_UPDATE (user_id, member.user, self_mute...). channelId gets the entry's channel_id (empty = left).
VoiceMember parseVoiceMember(djson::View j, std::string* channelId);
// Accepts both the classic guild object and the "properties"-nested form (client state v2).
Guild parseGuild(djson::View j);
// Fills `out` from a "stickers" array (the kinds that can be shown as a picture).
void parseStickers(djson::View arr, std::vector<Emoji>& out);

// <@123> -> @name, <#123> -> #name, <:wave:123> -> :wave:, <@&123> -> @role. `lookupUser` / `lookupChannel` may be
// empty. Unknown ids keep a short readable form.
struct NameLookup {
    std::vector<std::pair<std::string, std::string>> users;    // id -> display name
    std::vector<std::pair<std::string, std::string>> channels; // id -> name
};
std::string readableContent(const std::string& content, const NameLookup& names);

// One entry of READY's read_state: how far we had read a channel, and how many mentions were waiting.
struct ReadEntry {
    std::string channelId, lastAckId;
    int mentions = 0;
};
// Muting, from READY's user_guild_settings (a muted server / channel / category shows no plain unread dot).
struct MuteSettings {
    std::vector<std::string> guilds, channels;   // ids that are muted
    std::vector<std::string> unmutedChannels;    // channel overrides that say "not muted" (they beat a muted category / server)
};

// Everything READY carries that the UI needs.
struct Ready {
    User me;
    std::string sessionId, resumeUrl;
    std::vector<Guild> guilds;
    std::vector<Channel> dms;
    std::vector<std::string> guildOrder; // from user settings, when present
    std::vector<ReadEntry> readStates;   // read_state (an array, or {entries: [...]}); empty for accounts that do not get it
    MuteSettings mutes;
};
Ready parseReady(djson::View d);

} // namespace discord
