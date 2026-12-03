// Emoji detection (what the UI draws as pictures) and the console identity sent to the gateway.
#include "check.h"

#include "tjson.h"
#include "discord/cdn.h"
#include "discord/presence.h"
#include "ui/emoji_text.h"

using namespace ui::emojitext;

static std::vector<std::string> emojiOf(const std::string& s) {
    std::vector<std::string> out;
    for (const Seg& g : segment(s))
        if (g.emoji) out.push_back(s.substr(g.begin, g.len));
    return out;
}

int main() {
    // plain text has none, and costs nothing
    CHECK(!hasEmoji("hello world, accents: à é ü ñ, 日本語, arrows → ← and ©"));
    CHECK(!mayHaveEmoji("hello"));
    CHECK(emojiOf("no emoji here").empty());

    // single emoji, with text around them: the segments cover every byte, in order
    {
        const std::string s = "hi 👍 there";
        const auto segs = segment(s);
        CHECK_EQ(segs.size(), (size_t)3);
        CHECK(!segs[0].emoji && segs[1].emoji && !segs[2].emoji);
        CHECK_STR(s.substr(segs[1].begin, segs[1].len), "👍");
        size_t covered = 0;
        for (const Seg& g : segs) { CHECK_EQ(g.begin, covered); covered += g.len; }
        CHECK_EQ(covered, s.size());
    }
    // several in a row are separate clusters
    {
        const auto e = emojiOf("😀😃😄");
        CHECK_EQ(e.size(), (size_t)3);
        if (e.size() == 3) CHECK_STR(e[1], "😃");
    }
    // variation selector stays with its base; a text-style symbol WITHOUT it stays text
    {
        const auto e = emojiOf("❤️ and ☺️ and ✌️");
        CHECK_EQ(e.size(), (size_t)3);
        if (!e.empty()) CHECK_STR(e[0], "❤️");
        CHECK(emojiOf("❤ alone").empty());
        CHECK_EQ(emojiOf("⭐ ✅ ❌ ✨ ☕").size(), (size_t)5);   // emoji by default, no selector needed
    }
    // skin tones, joiner sequences, flags, keycaps
    {
        CHECK_EQ(emojiOf("👍🏽").size(), (size_t)1);
        CHECK_EQ(emojiOf("👨‍👩‍👧‍👦").size(), (size_t)1);        // family
        CHECK_EQ(emojiOf("🏳️‍🌈").size(), (size_t)1);            // rainbow flag
        CHECK_EQ(emojiOf("🇮🇹").size(), (size_t)1);              // flag = two regional indicators
        CHECK_EQ(emojiOf("🇮🇹🇯🇵").size(), (size_t)2);
        CHECK_EQ(emojiOf("1️⃣").size(), (size_t)1);
        CHECK(emojiOf("room 101, #1, 5*3").empty());          // digits, # and * are not emoji by themselves
        CHECK_EQ(emojiOf("a ‍ b").size(), (size_t)0);          // a stray joiner is not an emoji
    }
    // malformed UTF-8 must not hang or crash
    {
        const std::string bad = std::string("ab\xF0\x9F") + "cd\xFF" + "👍";
        CHECK_EQ(emojiOf(bad).size(), (size_t)1);
    }

    // the picture names Twemoji uses
    CHECK_STR(discord::cdn::twemojiName("👍"), "1f44d");
    CHECK_STR(discord::cdn::twemojiName("❤️"), "2764");
    CHECK_STR(discord::cdn::twemojiName("1️⃣"), "31-20e3");
    CHECK_STR(discord::cdn::twemojiName("🇮🇹"), "1f1ee-1f1f9");
    {
        discord::Emoji e;
        e.name = "👍";
        CHECK(discord::cdn::emojiUrl(e, 72).find("/1f44d.png") != std::string::npos);
    }

    // the console identity
    {
        djson::Json j = tj(discord::identifyExtra(true, "xbox").c_str());
        CHECK(j.is_object());
        const djson::View v(j), props = v["properties"];
        CHECK(props.valid());
        CHECK_STR(props.str("browser").c_str(), "Discord Embedded");
        CHECK_STR(props.str("os").c_str(), "Xbox");
        CHECK_STR(props.str("device").c_str(), "Xbox");
        const djson::View acts = v["presence"]["activities"];
        CHECK(acts.isArray() && acts.size() == 0);   // never a "Playing ..." line
    }
    {
        djson::Json j = tj(discord::identifyExtra(true, "PlayStation").c_str());
        CHECK_STR(djson::View(j)["properties"].str("os").c_str(), "PlayStation 5");
    }
    {   // off: no `properties` at all, so gateway.cpp's plain ones stay; and still no activity
        djson::Json j = tj(discord::identifyExtra(false, "xbox").c_str());
        CHECK(!djson::View(j)["properties"].valid());
        CHECK_EQ(djson::View(j)["presence"]["activities"].size(), (size_t)0);
    }
    {   // status and custom line travel with IDENTIFY and as a presence update (op 3)
        using discord::MyStatus;
        djson::Json j = tj(discord::identifyExtra(true, "xbox", MyStatus::Invisible, "Back at 8").c_str());
        const djson::View pr = djson::View(j)["presence"];
        CHECK_STR(pr.str("status").c_str(), "invisible");
        CHECK_EQ(pr["activities"].size(), (size_t)1);
        CHECK_EQ(pr["activities"].at(0).integer("type"), 4);
        CHECK_STR(pr["activities"].at(0).str("state").c_str(), "Back at 8");
        djson::Json k = tj(discord::presenceUpdateFrame(MyStatus::DoNotDisturb, "").c_str());
        CHECK_EQ(djson::View(k).integer("op"), 3);
        CHECK_STR(djson::View(k)["d"].str("status").c_str(), "dnd");
        CHECK_EQ(djson::View(k)["d"]["activities"].size(), (size_t)0);
        CHECK(discord::normalizeStatus(7) == MyStatus::Online && discord::normalizeStatus(2) == MyStatus::DoNotDisturb);
        CHECK_STR(discord::cleanCustomStatus("  a\tb\n c  ").c_str(), "ab c");
        CHECK_EQ(discord::cleanCustomStatus(std::string(300, 'x')).size(), (size_t)128);
        std::string multi;
        for (int i = 0; i < 100; i++) multi += "\xC3\xA9";               // 200 bytes of 2-byte characters
        const std::string cut = discord::cleanCustomStatus(multi);
        CHECK(cut.size() <= 128 && cut.size() % 2 == 0);                    // never half a character
    }
    CHECK_STR(discord::normalizeConsole("nonsense"), "xbox");
    CHECK_STR(discord::normalizeConsole("PS5"), "playstation");

    return check::finish("test_emoji");
}
