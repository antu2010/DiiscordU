// Host test for the optional plugins: the text helpers, the sending options in the JSON, the message logger in the chat state, and
// that everything is off by default and survives a save and load.
#include <cstdio>
#include <cstdlib>
#include <set>
#include <unistd.h>

#include "app/settings.h"
#include "check.h"
#include "discord/api.h"
#include "discord/parse.h"
#include "discord/state.h"
#include "discord/upload.h"
#include "plugins/plugin.h"
#include "plugins/plugins.h"
#include "tjson.h"

using namespace discord;

int main() {
    // ---- the registry: everything starts off and changes nothing
    plugins::Registry reg;
    plugins::registerBuiltins(reg);
    {
        CHECK_EQ(reg.count(), (size_t)9);
        for (size_t i = 0; i < reg.count(); i++) CHECK(!reg.enabled(i));
        plugins::OutgoingContext ctx;
        ctx.channelId = "5"; ctx.isReply = true;
        CHECK(reg.allowTyping());
        CHECK_STR(reg.outgoingText(ctx, "hi https://x.com/?utm_a=1 <:z:9>"), "hi https://x.com/?utm_a=1 <:z:9>");
        const plugins::SendOptions o = reg.sendOptions(ctx);
        CHECK(!o.silent && !o.noReplyPing);
        CHECK_STR(reg.uploadName("shot.png", 1), "shot.png");
        CHECK(!reg.keepDeletedMessages() && !reg.stickerTab() && !reg.allServersEmojiTab());
        // ids are unique and well formed; the two that break the ToS carry a warning, the others none
        std::set<std::string> ids;
        for (size_t i = 0; i < reg.count(); i++) {
            const std::string id = reg.at(i).id();
            CHECK(ids.insert(id).second);
            CHECK(!id.empty() && id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos);
            CHECK(reg.at(i).name()[0] != 0 && reg.at(i).description()[0] != 0);
            const bool tos = id == "fake_emoji" || id == "fake_stickers";
            CHECK((reg.at(i).warning() != nullptr) == tos);
        }
    }
    // ---- each plugin's hook, once it is switched on
    {
        plugins::OutgoingContext ctx;
        ctx.channelId = "5"; ctx.isReply = true; ctx.usableEmojiIds = {"111"};
        reg.setEnabled("silent_typing", true);
        CHECK(!reg.allowTyping());
        reg.setEnabled("silent_typing", false);
        CHECK(reg.allowTyping());
        reg.setEnabled("silent_messages", true);
        CHECK(reg.sendOptions(ctx).silent && !reg.sendOptions(ctx).noReplyPing);
        reg.setEnabled("no_reply_ping", true);
        CHECK(reg.sendOptions(ctx).noReplyPing);
        ctx.isReply = false;
        CHECK(!reg.sendOptions(ctx).noReplyPing);                       // only replies
        reg.setEnabled("silent_messages", false);
        reg.setEnabled("no_reply_ping", false);
        reg.setEnabled("clean_links", true);
        CHECK_STR(reg.outgoingText(ctx, "hi https://x.com/?utm_a=1"), "hi https://x.com/");
        reg.setEnabled("clean_links", false);
        reg.setEnabled("fake_emoji", true);
        CHECK_STR(reg.outgoingText(ctx, "<:mine:111> <:far:222>"), "<:mine:111> https://cdn.discordapp.com/emojis/222.png?size=48&name=far");
        CHECK(reg.allServersEmojiTab() && !reg.stickerTab());
        reg.setEnabled("fake_emoji", false);
        reg.setEnabled("fake_stickers", true);
        CHECK(reg.stickerTab() && !reg.allServersEmojiTab());
        reg.setEnabled("fake_stickers", false);
        reg.setEnabled("anonymous_uploads", true);
        CHECK_EQ(reg.uploadName("shot.png", 1).size(), (size_t)20);
        reg.setEnabled("anonymous_uploads", false);
        reg.setEnabled("message_logger", true);
        CHECK(reg.keepDeletedMessages());
        reg.setEnabled("message_logger", false);
        reg.setEnabled("no_such_plugin", true);                          // unknown ids are ignored
        CHECK(!reg.enabled("no_such_plugin"));
        // the state map: save and restore
        reg.setEnabled("clean_links", true);
        const std::map<std::string, bool> st = reg.state();
        CHECK_EQ(st.size(), (size_t)9);
        CHECK(st.at("clean_links") && !st.at("silent_typing"));
        reg.restore({{"silent_typing", true}, {"bogus", true}});
        CHECK(reg.enabled("silent_typing") && !reg.enabled("clean_links"));
        CHECK(reg.stickerTab({{"fake_stickers", true}}) && !reg.stickerTab({}) && !reg.stickerTab({{"fake_stickers", false}}));
        reg.restore({});
    }
    // ---- a plugin of your own: a class, one add() (what docs/PLUGINS.md describes)
    {
        struct Shout : plugins::Plugin {
            int calls = 0;
            const char* id() const override { return "shout"; }
            const char* name() const override { return "Shout"; }
            const char* description() const override { return "Makes everything LOUD."; }
            std::string outgoingText(const plugins::OutgoingContext&, const std::string& t) override {
                calls++;
                std::string o = t;
                for (char& c : o) if (c >= 'a' && c <= 'z') c = (char)(c - 32);
                return o;
            }
        };
        struct Exclaim : plugins::Plugin {
            const char* id() const override { return "exclaim"; }
            const char* name() const override { return "Exclaim"; }
            const char* description() const override { return ""; }
            std::string outgoingText(const plugins::OutgoingContext&, const std::string& t) override { return t + "!"; }
        };
        plugins::Registry mine;
        Shout* shout = new Shout();
        mine.add(std::unique_ptr<plugins::Plugin>(shout));
        mine.add(std::unique_ptr<plugins::Plugin>(new Exclaim()));
        mine.add(std::unique_ptr<plugins::Plugin>(new Shout()));         // the same id twice: ignored
        CHECK_EQ(mine.count(), (size_t)2);
        plugins::OutgoingContext ctx;
        CHECK_STR(mine.outgoingText(ctx, "hello"), "hello");             // off: untouched, never called
        CHECK_EQ(shout->calls, 0);
        mine.setEnabled("exclaim", true);
        mine.setEnabled("shout", true);
        CHECK_STR(mine.outgoingText(ctx, "hello"), "HELLO!");            // in registration order
        CHECK_EQ(shout->calls, 1);
        mine.setEnabled("shout", false);
        CHECK_STR(mine.outgoingText(ctx, "hello"), "hello!");
        mine.add(nullptr);                                                // harmless
    }
    // ---- clean links
    {
        CHECK_STR(plugins::clearUrls("look https://x.com/a?utm_source=t&utm_medium=m&id=7 ok"), "look https://x.com/a?id=7 ok");
        CHECK_STR(plugins::clearUrls("https://youtu.be/abc?si=XYZ"), "https://youtu.be/abc");
        CHECK_STR(plugins::clearUrls("https://x.com/p?fbclid=1#top"), "https://x.com/p#top");
        CHECK_STR(plugins::clearUrls("https://x.com/p?q=cats&gclid=1"), "https://x.com/p?q=cats");
        CHECK_STR(plugins::clearUrls("<https://x.com/p?UTM_Source=a>"), "<https://x.com/p>");
        CHECK_STR(plugins::clearUrls("no links, 50% off? yes & no"), "no links, 50% off? yes & no");   // plain text is untouched
        CHECK_STR(plugins::clearUrls("https://x.com/p?id=1&page=2"), "https://x.com/p?id=1&page=2");   // nothing to remove
        CHECK_STR(plugins::clearUrls("a https://x.com/?utm_x=1 b https://y.org/?ref_src=z\nc"), "a https://x.com/ b https://y.org/\nc");
        CHECK_STR(plugins::clearUrls("x.com/p?utm_source=1"), "x.com/p?utm_source=1");               // only http(s) links
        CHECK_STR(plugins::clearUrls(""), "");
    }
    // ---- anonymous file names
    {
        const std::string a = plugins::anonymousFileName("Holiday.PNG", 1), b = plugins::anonymousFileName("Holiday.PNG", 2);
        CHECK_EQ(a.size(), (size_t)20);
        CHECK(a.compare(16, 4, ".png") == 0);
        CHECK(a != b);
        CHECK_STR(plugins::anonymousFileName("Holiday.PNG", 1), a);                                  // the same seed gives the same name
        CHECK(a.find("oliday") == std::string::npos);
        CHECK_EQ(plugins::anonymousFileName("noext", 3).size(), (size_t)16);
        CHECK_EQ(plugins::anonymousFileName("evil.p/ng", 3).size(), (size_t)16);                    // a doubtful extension is dropped
        CHECK_EQ(plugins::anonymousFileName("a.waytoolongext", 3).size(), (size_t)16);
    }
    // ---- fake emoji / stickers
    {
        std::set<std::string> own = {"111"};
        CHECK_STR(plugins::fakeEmoji("hi <:mine:111> and <:far:222> <a:dance:333>!", own),
                  "hi <:mine:111> and https://cdn.discordapp.com/emojis/222.png?size=48&name=far https://cdn.discordapp.com/emojis/333.gif?size=48&name=dance!");
        CHECK_STR(plugins::fakeEmoji("plain <b> text <:bad name:1> <:x:> <:x:12 <@123> <#456>", own), "plain <b> text <:bad name:1> <:x:> <:x:12 <@123> <#456>");
        CHECK_STR(plugins::fakeEmoji("", own), "");
        CHECK_STR(plugins::stickerLink("55", "wave", 1), "https://media.discordapp.net/stickers/55.png?size=160&name=wave");
        CHECK_STR(plugins::stickerLink("56", "a b/c", 4), "https://media.discordapp.net/stickers/56.gif?size=160&name=abc");
        // stickers are parsed from a server; Lottie ones (3) and broken entries are left out
        std::vector<Emoji> out;
        parseStickers(djson::View(tj(R"([{"id":"1","name":"a","format_type":1},{"id":"2","name":"b","format_type":3},{"id":"3","name":"c","format_type":4},{"id":"","name":"d","format_type":1},{"id":"5","format_type":2}])")), out);
        CHECK_EQ(out.size(), (size_t)2);
        if (out.size() == 2) CHECK(out[0].isSticker() && out[0].id == "1" && out[1].stickerFormat == 4 && out[1].animated);
    }
    // ---- sending options in the JSON
    {
        plugins::SendOptions off, silent, noPing, both;
        silent.silent = true;
        noPing.noReplyPing = true;
        both.silent = both.noReplyPing = true;
        djson::Json j0 = tj(buildMessageBody("hi", "55", "1", off).c_str());
        CHECK(!j0.contains("flags") && !j0.contains("allowed_mentions"));
        djson::Json j1 = tj(buildMessageBody("hi", "55", "1", silent).c_str());
        CHECK_EQ(j1.value("flags", 0), 4096);
        CHECK(!j1.contains("allowed_mentions"));
        djson::Json j2 = tj(buildMessageBody("hi", "55", "1", noPing).c_str());
        CHECK(j2.contains("allowed_mentions") && j2["allowed_mentions"].contains("replied_user"));
        CHECK(!j2["allowed_mentions"].value("replied_user", true));
        CHECK(!j2.contains("flags"));
        djson::Json j3 = tj(uploadPayloadJson("c", "9", "2", "a.png", both).c_str());
        CHECK_EQ(j3.value("flags", 0), 4096);
        CHECK(j3.contains("allowed_mentions"));
        djson::Json j4 = tj(buildMessageBody("hi", "", "1").c_str());   // the old call still works
        CHECK(!j4.contains("flags"));
    }
    // ---- the message logger
    {
        State st;
        Message a, b;
        a.id = "1"; a.channelId = "101"; a.content = a.text = "first";
        b.id = "2"; b.channelId = "101"; b.content = b.text = "second";
        st.setMessages("101", {a, b});
        // off: a delete removes, an edit keeps nothing
        djson::Json upd = tj(R"({"id":"2","channel_id":"101","content":"second!","author":{"id":"4","username":"bob"}})");
        CHECK(st.applyDispatch("MESSAGE_UPDATE", upd).kind == Change::MessageEdit);
        {
            std::lock_guard<std::mutex> l(st.mutex());
            CHECK((*st.messages("101"))[1].editedFrom.empty());
        }
        CHECK(st.applyDispatch("MESSAGE_DELETE", tj(R"({"id":"1","channel_id":"101"})")).kind == Change::MessageDelete);
        {
            std::lock_guard<std::mutex> l(st.mutex());
            CHECK_EQ(st.messages("101")->size(), (size_t)1);
        }
        // on
        st.setPlugins(&reg);
        reg.setEnabled("message_logger", true);
        for (int i = 0; i < 5; i++) {
            djson::Json u = tj(("{\"id\":\"2\",\"channel_id\":\"101\",\"content\":\"v" + std::to_string(i) + "\",\"author\":{\"id\":\"4\",\"username\":\"bob\"}}").c_str());
            st.applyDispatch("MESSAGE_UPDATE", u);
        }
        CHECK(st.applyDispatch("MESSAGE_DELETE", tj(R"({"id":"2","channel_id":"101"})")).kind == Change::MessageEdit);
        {
            std::lock_guard<std::mutex> l(st.mutex());
            const auto* v = st.messages("101");
            CHECK(v && v->size() == 1);
            if (v && v->size() == 1) {
                const Message& m = (*v)[0];
                CHECK(m.deleted);
                CHECK_STR(m.text, "v4");
                CHECK_EQ(m.editedFrom.size(), plugins::kMaxEditHistory);   // the newest few: v1 v2 v3
                if (m.editedFrom.size() == plugins::kMaxEditHistory) CHECK_STR(m.editedFrom.back(), "v3");
            }
        }
        // our own deletion still removes at once
        st.removeMessage("101", "2");
        std::lock_guard<std::mutex> l(st.mutex());
        CHECK(st.messages("101")->empty());
    }
    // ---- settings: default off, saved, loaded
    {
        app::Settings s;
        CHECK(s.plugins.empty());
        char tmpl[] = "/tmp/dcu_plugins_XXXXXX";
        const char* dir = mkdtemp(tmpl);
        CHECK(dir != nullptr);
        if (dir) {
            const std::string path = std::string(dir) + "/settings.json";
            s.plugins["silent_typing"] = true;
            s.plugins["clean_links"] = true;
            s.plugins["fake_stickers"] = true;
            s.plugins["fake_emoji"] = false;
            CHECK(app::saveSettings(path, s));
            app::Settings back;
            CHECK(app::loadSettings(path, back));
            CHECK(plugins::Registry::isOn(back.plugins, "silent_typing") && plugins::Registry::isOn(back.plugins, "clean_links") && plugins::Registry::isOn(back.plugins, "fake_stickers"));
            CHECK(!plugins::Registry::isOn(back.plugins, "fake_emoji") && !plugins::Registry::isOn(back.plugins, "message_logger"));
            reg.restore(back.plugins);                                           // what the app does after loading
            CHECK(!reg.allowTyping() && reg.stickerTab() && !reg.allServersEmojiTab());
            reg.restore({});
            unlink(path.c_str());
            rmdir(dir);
        }
    }
    return check::finish("test_plugins");
}
