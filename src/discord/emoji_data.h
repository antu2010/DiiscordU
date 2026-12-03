// The emoji the picker offers, by group, and the six quick reactions. Unicode only: the current server's own emoji come
// from the server (Guild::emojis).
#pragma once
#include <string>
#include <vector>

namespace discord {

struct EmojiCategory {
    const char* name;
    std::vector<std::string> emoji;   // UTF-8, each one a full emoji (with U+FE0F where needed)
};

const std::vector<EmojiCategory>& emojiCategories();
const std::vector<std::string>& quickReactions();

} // namespace discord
