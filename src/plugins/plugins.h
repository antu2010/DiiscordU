// Small text helpers the built-in plugins use (see plugin.h for the framework itself; docs/PLUGINS.md for how to write one).
#pragma once
#include <cstdint>
#include <set>
#include <string>

namespace plugins {

// What goes into a message's JSON besides its text.
struct SendOptions {
    bool silent = false;       // flags: SUPPRESS_NOTIFICATIONS (4096)
    bool noReplyPing = false;  // allowed_mentions.replied_user = false
};

// Removes tracking query parameters from every http(s) link in `text` (the rest of the text is untouched). A link whose only query
// was tracking loses the "?" as well; "#fragments" stay.
std::string clearUrls(const std::string& text);

// "<16 random-looking hex digits><the original extension>" ("holiday.PNG" -> "3fa9c2d1b07e44a8.png"); the extension is what decides
// how Discord shows the file, so it is kept (lower-cased, at most 5 characters).
std::string anonymousFileName(const std::string& name, uint64_t seed);

// Custom emoji in `text` ("<:name:id>" / "<a:name:id>") whose id is not in `usable` become a link to the emoji's picture, which
// Discord shows as the emoji. Emoji in `usable` (this server's own) stay as they are.
std::string fakeEmoji(const std::string& text, const std::set<std::string>& usable);
std::string emojiLink(const std::string& id, const std::string& name, bool animated);
// The link a sticker is sent as. `format` is Discord's format_type (1 PNG, 2 APNG, 4 GIF).
std::string stickerLink(const std::string& id, const std::string& name, int format);

// Messages kept by the logger per edited message, newest last.
constexpr size_t kMaxEditHistory = 3;

} // namespace plugins
