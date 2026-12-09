// Where Discord's pictures live, as URLs (pure functions, host-tested). Everything asks for PNG (the decoder does PNG and
// JPEG, not WebP) at about the size it will be drawn, so the console downloads and decodes a few KB, not megabytes.
#pragma once
#include <string>

#include "model.h"

namespace discord {
namespace cdn {

// A user's avatar as PNG (animated ones give their first frame). Users without one get Discord's default avatar.
std::string avatarUrl(const User& u, int size);
// One of Discord's six default avatars, chosen from the user id like the official clients do.
std::string defaultAvatarUrl(const std::string& userId);
// A server's icon, "" when it has none.
std::string guildIconUrl(const Guild& g, int size);
// An attachment / embed picture at (at most) width x height as PNG, through Discord's media proxy. Other hosts are
// returned unchanged. https only: anything else gives "".
std::string resized(const std::string& url, int width, int height);
// A copy that fits inside maxDim x maxDim WITHOUT changing its shape. The proxy crops to exactly width x height when it is given both, so
// the request carries the picture's own proportions (srcW x srcH, from Discord's metadata); when those are unknown only the width is
// sent, which the proxy scales without cropping. Never enlarges.
std::string resizedToFit(const std::string& url, int srcW, int srcH, int maxDim);

// A picture for an emoji at about `size` pixels. Custom emoji live on Discord's CDN. Unicode emoji have no picture there (and
// there is no colour-emoji font on the console), so they come from the Twemoji set, named by their code points ("1f44d"),
// from `emojiBase` (settable: a different mirror, or a test server).
std::string emojiUrl(const Emoji& e, int size);
// A sticker's picture ("png", or "gif" for the animated GIF kind).
std::string stickerUrl(const Emoji& s, int size);
void setUnicodeEmojiBase(const std::string& base);       // default: jsDelivr's copy of jdecked/twemoji 15.1.0 (72x72 PNGs)
// "1f44d", "1f468-200d-1f469-200d-1f467" ...: Twemoji's file names (the variation selector U+FE0F is dropped unless the
// sequence has a zero-width joiner, as Twemoji does).
std::string twemojiName(const std::string& utf8);

} // namespace cdn
} // namespace discord
