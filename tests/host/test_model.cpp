// Parsing, state, token store and the pure API helpers. No network.
#include "check.h"
#include "auth/token_store.h"
#include "discord/api.h"
#include "app/settings.h"
#include "discord/cdn.h"
#include "discord/emoji_data.h"
#include "discord/presence.h"
#include "discord/parse.h"
#include "discord/state.h"

#include "tjson.h"

#include <cstdio>
#include <set>

using namespace discord;
static std::string api_urlEncode(const std::string& s) { return discord::urlEncode(s); }

static djson::Json J(const char* s) {
    djson::Json j = tj(s);
    if (j.is_null()) { fprintf(stderr, "bad test JSON: %s\n", s); exit(2); }
    return j;
}

int main() {
    // ---- readable content ----
    {
        NameLookup n;
        n.users = {{"111", "Ana"}};
        n.channels = {{"222", "general"}};
        CHECK_STR(readableContent("hi <@111> and <@!111> in <#222>", n), "hi @Ana and @Ana in #general");
        CHECK_STR(readableContent("<:wave:333> <a:party:444> ok", n), ":wave: :party: ok");
        CHECK_STR(readableContent("<@999> <#888> <@&777>", n), "@user #channel @role");
        CHECK_STR(readableContent("1 < 2 > 0 <not a tag", n), "1 < 2 > 0 <not a tag");
    }
    // ---- message ----
    {
        djson::Json j = tj(R"({"id":"1002","channel_id":"9","content":"yo <@5> look","timestamp":"2026-11-06T18:04:05.123000+00:00",
            "edited_timestamp":"2026-11-06T18:05:00+00:00","type":19,
            "author":{"id":"4","username":"bob","global_name":"Bob"},
            "mentions":[{"id":"5","username":"cat","global_name":"Cat"}],
            "message_reference":{"message_id":"1001"},
            "referenced_message":{"id":"1001","content":"first\nline","author":{"id":"5","username":"cat"}},
            "attachments":[{"id":"a","filename":"pic.PNG","url":"https://cdn/x","width":10,"height":20}],
            "embeds":[{},{}]})");
        const Message m = parseMessage(j);
        CHECK_STR(m.author.display(), "Bob");
        CHECK_STR(m.text, "yo @Cat look");
        CHECK(m.edited && m.type == 19 && !m.isSystem());
        CHECK_STR(m.replyToId, "1001");
        CHECK_STR(m.replyAuthor, "cat");
        CHECK_STR(m.replySnippet, "first line");
        CHECK(m.attachments.size() == 1 && m.attachments[0].isImage() && m.attachments[0].width == 10);
        CHECK_EQ(m.embeds.size(), (size_t)2);
        CHECK_STR(clockOf(m.timestamp), "18:04");
        CHECK_STR(dateOf(m.timestamp), "2026-11-06");
        // minutes: 18:04 -> 18:10 is 6 minutes; next day is +1440
        CHECK_EQ(minutesOf("2026-11-06T18:10:00Z") - minutesOf("2026-11-06T18:04:59Z"), 6);
        CHECK_EQ(minutesOf("2026-11-07T18:04:00Z") - minutesOf("2026-11-06T18:04:00Z"), 1440);
        CHECK_EQ(minutesOf("junk"), 0);
        CHECK(Message().isSystem() == false);
    }
    // ---- embeds ----
    {
        djson::Json j = tj(R"({"id":"7","channel_id":"9","content":"look","author":{"id":"4","username":"bob"},
          "attachments":[{"id":"a","filename":"p.png","url":"https://cdn.discordapp.com/attachments/1/2/p.png?ex=1&is=2&hm=3","proxy_url":"https://media.discordapp.net/attachments/1/2/p.png?ex=1&is=2&hm=3","width":800,"height":600}],
          "embeds":[
            {"type":"rich","title":"Release 1.2","description":"See [the notes](https://x.test/n) and <https://y.test>","url":"https://x.test","color":5793266,
             "author":{"name":"Bot"},"footer":{"text":"v1.2"},"provider":{"name":"GitHub"},
             "thumbnail":{"url":"https://t/u.png","proxy_url":"https://images-ext-1.discordapp.net/external/a/t.png","width":64,"height":64},
             "fields":[{"name":"Size","value":"2 MB","inline":true},{"name":"","value":""},{"name":"Platform","value":"Wii U"}]},
            {"type":"gifv","url":"https://tenor.test/v","thumbnail":{"url":"https://m/t.png","proxy_url":"https://media.tenor.test/t.png","width":498,"height":280},"video":{"url":"https://m/v.mp4","width":498,"height":280}},
            {"type":"image","url":"https://i.test/p.jpg","thumbnail":{"url":"https://i.test/p.jpg","width":300,"height":200}}]})");
        const Message m = parseMessage(j);
        CHECK_EQ(m.embeds.size(), (size_t)3);
        const Embed& a = m.embeds[0];
        CHECK_STR(a.title, "Release 1.2");
        CHECK_STR(a.description, "See the notes and https://y.test");
        CHECK(a.color == 5793266 && a.authorName == "Bot" && a.footerText == "v1.2" && a.providerName == "GitHub");
        CHECK(a.thumbnail.valid() && a.thumbnail.width == 64 && !a.image.valid());
        CHECK_STR(a.picture().source(), "https://images-ext-1.discordapp.net/external/a/t.png");   // the proxy copy wins
        CHECK_EQ(a.fields.size(), (size_t)2);                                                         // the empty field is dropped
        CHECK(a.fields[0].inlineField && !a.fields[1].inlineField);
        CHECK(!a.isBareMedia());
        CHECK(m.embeds[1].isBareMedia() && m.embeds[1].type == "gifv");
        CHECK(!m.embeds[1].video.valid());                    // an .mp4 is not something to draw as a picture
        CHECK_STR(m.embeds[1].picture().source(), "https://media.tenor.test/t.png");
        CHECK(m.embeds[2].isBareMedia());
        CHECK(m.attachments[0].proxyUrl.find("media.discordapp.net") != std::string::npos);
        CHECK_STR(m.attachments[0].source(), m.attachments[0].proxyUrl);
        CHECK_STR(stripMarkdownLinks("[a](b) [c] (d) [e](f"), "a [c] (d) [e](f");
        CHECK_STR(stripMarkdownLinks("no links <3 here"), "no links <3 here");
    }
    // ---- CDN urls ----
    {
        User u; u.id = "80351110224678912"; u.avatar = "8342729096ea3675442027381ff50dfe";
        CHECK_STR(cdn::avatarUrl(u, 64), "https://cdn.discordapp.com/avatars/80351110224678912/8342729096ea3675442027381ff50dfe.png?size=64");
        u.avatar = "";
        CHECK_STR(cdn::avatarUrl(u, 64), "https://cdn.discordapp.com/embed/avatars/" + std::to_string((80351110224678912ull >> 22) % 6) + ".png");
        CHECK_STR(cdn::defaultAvatarUrl("0"), "https://cdn.discordapp.com/embed/avatars/0.png");
        Guild g; g.id = "5"; g.icon = "abc";
        CHECK_STR(cdn::guildIconUrl(g, 128), "https://cdn.discordapp.com/icons/5/abc.png?size=128");
        g.icon = "";
        CHECK_STR(cdn::guildIconUrl(g, 128), "");
        CHECK_STR(cdn::resized("https://cdn.discordapp.com/attachments/1/2/p.png?ex=1&is=2&hm=3", 400, 300),
                  "https://media.discordapp.net/attachments/1/2/p.png?ex=1&is=2&hm=3&format=png&width=400&height=300");
        CHECK_STR(cdn::resized("https://images-ext-1.discordapp.net/external/a/t.png", 96, 96),
                  "https://images-ext-1.discordapp.net/external/a/t.png?format=png&width=96&height=96");
        CHECK_STR(cdn::resized("https://example.com/a.png", 96, 96), "https://example.com/a.png");   // not ours to resize
        {   // the viewer's copy keeps the picture's shape: both sides come from its own proportions, never a square
            const std::string u = "https://cdn.discordapp.com/attachments/1/2/p.png?ex=1";
            CHECK_STR(cdn::resizedToFit(u, 4000, 3000, 1024), "https://media.discordapp.net/attachments/1/2/p.png?ex=1&format=png&width=1024&height=768");
            CHECK_STR(cdn::resizedToFit(u, 600, 400, 1024), "https://media.discordapp.net/attachments/1/2/p.png?ex=1&format=png&width=600&height=400");
            CHECK_STR(cdn::resizedToFit(u, 1000, 5000, 1024), "https://media.discordapp.net/attachments/1/2/p.png?ex=1&format=png&width=205&height=1024");
            CHECK_STR(cdn::resizedToFit(u, 0, 0, 1024), "https://media.discordapp.net/attachments/1/2/p.png?ex=1&format=png&width=1024");
        }
        CHECK_STR(cdn::resized("http://example.com/a.png", 96, 96), "");                             // https only
    }
    // ---- snowflakes ----
    CHECK(snowflakeLess("999", "1000"));
    CHECK(snowflakeLess("1000", "1001"));
    CHECK(!snowflakeLess("1001", "1001"));

    // ---- READY (classic and "properties" guilds) and the channel list ----
    State st;
    {
        djson::Json j = tj(R"({"session_id":"s","resume_gateway_url":"wss://r","user":{"id":"42","username":"me"},
          "user_settings":{"guild_positions":["20","10"]},
          "guilds":[
            {"id":"10","name":"Old Style","channels":[
               {"id":"101","type":0,"name":"general","position":1},
               {"id":"102","type":4,"name":"Talk","position":0},
               {"id":"103","type":0,"name":"chat","position":0,"parent_id":"102"},
               {"id":"104","type":2,"name":"voice","position":1,"parent_id":"102"},
               {"id":"105","type":4,"name":"Empty","position":2},
               {"id":"106","type":0,"name":"news","position":0}]},
            {"id":"20","properties":{"name":"New Style","icon":"abc"},"channels":[{"id":"201","type":0,"name":"hello"}]}],
          "private_channels":[
            {"id":"301","type":1,"last_message_id":"500","recipients":[{"id":"7","username":"ann","global_name":"Ann"}]},
            {"id":"302","type":3,"last_message_id":"900","name":"","recipients":[{"id":"8","username":"x"},{"id":"9","username":"y"}]}]})");
        Ready r = parseReady(j);
        CHECK_STR(r.me.id, "42");
        CHECK_EQ(r.guilds.size(), (size_t)2);
        CHECK_STR(r.guilds[1].name, "New Style");
        CHECK_STR(r.guilds[1].icon, "abc");
        CHECK_STR(r.dms[0].id, "302"); // newest first
        CHECK_STR(r.dms[0].displayName(), "x, y");
        CHECK_STR(r.dms[1].displayName(), "Ann");
        st.applyReady(std::move(r));
        std::lock_guard<std::mutex> l(st.mutex());
        CHECK(st.ready());
        CHECK_STR(st.guilds()[0].id, "20"); // the user's own server order
        const Guild* g = st.guild("10");
        CHECK(g != nullptr);
        const auto rows = State::channelRows(*g);
        // uncategorised first (news 0, general 1), then "Talk" with its one text channel; voice and the empty category hidden
        CHECK_EQ(rows.size(), (size_t)4);
        CHECK(!rows[0].isCategory && rows[0].channel->name == "news");
        CHECK(!rows[1].isCategory && rows[1].channel->name == "general");
        CHECK(rows[2].isCategory && rows[2].channel->name == "Talk");
        CHECK(!rows[3].isCategory && rows[3].channel->name == "chat");
        CHECK(st.channel("301") != nullptr && st.channel("201") != nullptr && st.channel("nope") == nullptr);
    }
    // ---- channel links resolve against the channels we know ----
    {
        djson::Json j = tj(R"({"id":"1500","channel_id":"101","content":"read <#103> and <#999>","author":{"id":"4","username":"bob"}})");
        Message m = parseMessage(j);
        CHECK_STR(m.text, "read #channel and #channel"); // names are not known at parse time
        st.setMessages("101", {m});
        std::lock_guard<std::mutex> l(st.mutex());
        CHECK_STR((*st.messages("101"))[0].text, "read #chat and #channel"); // 103 is "chat" in guild 10, 999 is unknown
    }
    // ---- message events ----
    {
        Message a;
        a.id = "1001"; a.channelId = "101"; a.content = a.text = "one";
        st.setMessages("101", {a});
        djson::Json c = tj(R"({"id":"1002","channel_id":"101","content":"two","timestamp":"2026-11-06T10:00:00Z","author":{"id":"4","username":"bob"}})");
        Change ch = st.applyDispatch("MESSAGE_CREATE", c);
        CHECK(ch.kind == Change::MessageNew && ch.channelId == "101");
        CHECK(st.applyDispatch("MESSAGE_CREATE", c).kind == Change::None); // duplicate (our own send echoed back)
        djson::Json u = tj(R"({"id":"1002","channel_id":"101","content":"two!","author":{"id":"4","username":"bob"}})");
        CHECK(st.applyDispatch("MESSAGE_UPDATE", u).kind == Change::MessageEdit);
        djson::Json embedOnly = tj(R"({"id":"1002","channel_id":"101","embeds":[{}]})");
        CHECK(st.applyDispatch("MESSAGE_UPDATE", embedOnly).kind == Change::MessageEdit);
        {
            std::lock_guard<std::mutex> l(st.mutex());
            const auto* v = st.messages("101");
            CHECK(v && v->size() == 2);
            CHECK_STR((*v)[1].text, "two!");
            CHECK((*v)[1].edited && (*v)[1].embeds.size() == 1);
            CHECK_STR(st.channel("101")->lastMessageId, "1002");
        }
        // a message in a channel we have not loaded changes nothing in the lists but is still reported
        djson::Json other = tj(R"({"id":"7000","channel_id":"201","content":"x","author":{"id":"4","username":"bob"}})");
        CHECK(st.applyDispatch("MESSAGE_CREATE", other).kind == Change::MessageNew);
        djson::Json del = tj(R"({"id":"1001","channel_id":"101"})");
        CHECK(st.applyDispatch("MESSAGE_DELETE", del).kind == Change::MessageDelete);
        CHECK(st.applyDispatch("MESSAGE_DELETE", del).kind == Change::None);
        // older pages go in front, overlapping ones are not doubled
        Message o1, o2;
        o1.id = "900"; o1.channelId = "101";
        o2.id = "1002"; o2.channelId = "101";
        st.prependMessages("101", {o1, o2});
        std::lock_guard<std::mutex> l(st.mutex());
        const auto* v = st.messages("101");
        CHECK(v && v->size() == 2 && (*v)[0].id == "900" && (*v)[1].id == "1002");
    }
    // ---- guild / channel events, and the cap ----
    {
        djson::Json g = tj(R"({"id":"30","name":"Fresh","channels":[]})");
        CHECK(st.applyDispatch("GUILD_CREATE", g).kind == Change::ChannelsChanged);
        djson::Json c = tj(R"({"id":"310","guild_id":"30","type":0,"name":"new"})");
        st.applyDispatch("CHANNEL_CREATE", c);
        djson::Json d = tj(R"({"id":"30"})");
        {
            std::lock_guard<std::mutex> l(st.mutex());
            CHECK(st.guild("30") && st.guild("30")->channels.size() == 1);
        }
        st.applyDispatch("GUILD_DELETE", d);
        std::vector<Message> many;
        for (int i = 0; i < 300; i++) { Message m; m.id = std::to_string(1000 + i); m.channelId = "cap"; many.push_back(m); }
        st.setMessages("cap", many);
        std::lock_guard<std::mutex> l(st.mutex());
        CHECK_EQ(st.messages("cap")->size(), State::kMaxMessagesPerChannel);
        CHECK_STR(st.messages("cap")->back().id, "1299"); // the newest are kept
    }

    // ---- API helpers ----
    {
        LoginResult r = parseLoginResponse(200, R"({"token":"abc.def.ghi","user_id":"1"})");
        CHECK(r.ok && r.token == "abc.def.ghi");
        r = parseLoginResponse(200, R"({"mfa":true,"ticket":"tk","totp":true,"sms":true})");
        CHECK(r.mfaRequired && r.ticket == "tk" && r.totp && r.sms && !r.ok);
        r = parseLoginResponse(400, R"({"captcha_key":["captcha-required"],"captcha_service":"hcaptcha"})");
        CHECK(r.captcha && !r.ok && !r.error.empty());
        r = parseLoginResponse(400, R"({"errors":{"login":{"_errors":[{"code":"INVALID_LOGIN","message":"Login or password is invalid."}]}}})");
        CHECK(!r.ok && r.error == "Login or password is invalid.");
        CHECK_STR(apiErrorDetail(R"({"code":50035,"message":"Invalid Form Body","errors":{"login":{"_errors":[{"code":"INVALID_LOGIN","message":"Login or password is invalid."}]}}})", 400),
                  "HTTP 400, code 50035, Invalid Form Body; login: Login or password is invalid.");
        CHECK_STR(apiErrorDetail("<html>bad gateway</html>", 502), "HTTP 502");
        r = parseLoginResponse(502, "<html>bad gateway</html>");
        CHECK(!r.ok && r.error.find("502") != std::string::npos);
        CHECK_STR(apiErrorText(R"({"message":"Missing Access","code":50001})", 403), "Missing Access");
        CHECK_STR(apiErrorText("", 401), "Not signed in (the token was refused)");

        const std::string body = buildMessageBody("say \"hi\"\nnew line", "55", "123");
        djson::Json j = tj(body.c_str());
        const djson::View jv(j);
        CHECK_STR(jv.str("content"), "say \"hi\"\nnew line");
        CHECK_STR(jv["message_reference"].str("message_id"), "55");
        CHECK(jv["tts"].isFalse());
        djson::Json k = tj(buildMessageBody("plain", "", "").c_str());
        CHECK(!djson::View(k)["message_reference"].valid());
    }


    // ---- reactions, emoji, typing, unread, edit/delete ----
    {
        // parsing
        djson::Json j = tj(R"({"id":"31","channel_id":"401","content":"hi","author":{"id":"4","username":"bob"},
            "reactions":[{"emoji":{"id":null,"name":"👍"},"count":3,"me":true},{"emoji":{"id":"555","name":"wut","animated":true},"count":1,"me":false},{"emoji":{"name":"🎉"},"count":0}]})");
        const Message pm = parseMessage(j);
        CHECK_EQ(pm.reactions.size(), (size_t)2);                       // the zero-count one is dropped
        CHECK(pm.reactions[0].emoji.name == "👍" && pm.reactions[0].count == 3 && pm.reactions[0].me && !pm.reactions[0].emoji.isCustom());
        CHECK(pm.reactions[1].emoji.isCustom() && pm.reactions[1].emoji.animated && pm.reactions[1].emoji.apiKey() == "wut:555");
        CHECK_STR(pm.reactions[0].emoji.apiKey(), "👍");
        Emoji heart1; heart1.name = "❤";
        Emoji heart2; heart2.name = "❤️";                              // with U+FE0F: the same emoji
        CHECK(heart1.sameAs(heart2));
        Emoji other; other.name = "💔";
        CHECK(!heart1.sameAs(other));
        Emoji c1; c1.id = "5"; c1.name = "a";
        Emoji c2; c2.id = "5"; c2.name = "renamed";
        CHECK(c1.sameAs(c2) && !c1.sameAs(heart1));

        State rs;
        djson::Json ready = tj(R"({"session_id":"s","user":{"id":"42","username":"me"},"guilds":[
            {"id":"90","name":"G","emojis":[{"id":"7","name":"party","animated":false,"available":true},{"id":"8","name":"gone","available":false}],
             "channels":[{"id":"401","type":0,"name":"chat"},{"id":"402","type":0,"name":"other"}]}],
            "private_channels":[{"id":"501","type":1,"recipients":[{"id":"7","username":"ann","global_name":"Ann"}]}]})");
        rs.applyReady(parseReady(ready));
        {
            std::lock_guard<std::mutex> l(rs.mutex());
            CHECK(rs.guild("90") && rs.guild("90")->emojis.size() == 1 && rs.guild("90")->emojis[0].name == "party"); // unavailable ones are hidden
        }
        Message base;
        base.id = "31"; base.channelId = "401"; base.author.id = "4"; base.author.username = "bob"; base.text = base.content = "hi";
        rs.setMessages("401", {base});
        auto reactionsOf = [&](const char* mid) { std::lock_guard<std::mutex> l(rs.mutex()); for (const Message& m : *rs.messages("401")) if (m.id == mid) return m.reactions; return std::vector<Reaction>(); };

        djson::Json a1 = tj(R"({"user_id":"4","channel_id":"401","message_id":"31","emoji":{"id":null,"name":"👍"}})");
        CHECK(rs.applyDispatch("MESSAGE_REACTION_ADD", a1).kind == Change::MessageEdit);          // someone else
        CHECK(reactionsOf("31").size() == 1 && reactionsOf("31")[0].count == 1 && !reactionsOf("31")[0].me);
        // our own reaction: shown at once, and its echo from the gateway must not count twice
        Emoji up; up.name = "👍";
        CHECK(rs.applyReactionLocal("401", "31", up, true));
        CHECK(reactionsOf("31")[0].count == 2 && reactionsOf("31")[0].me);
        CHECK(!rs.applyReactionLocal("401", "31", up, true));                                       // already ours
        djson::Json a2 = tj(R"({"user_id":"42","channel_id":"401","message_id":"31","emoji":{"name":"👍"}})");
        CHECK(rs.applyDispatch("MESSAGE_REACTION_ADD", a2).kind == Change::None);                  // the echo
        CHECK_EQ(reactionsOf("31")[0].count, 2);
        // a new emoji from us (not there yet), then removing it
        Emoji party; party.id = "7"; party.name = "party";
        CHECK(rs.applyReactionLocal("401", "31", party, true));
        CHECK_EQ(reactionsOf("31").size(), (size_t)2);
        CHECK(rs.applyReactionLocal("401", "31", party, false));
        CHECK_EQ(reactionsOf("31").size(), (size_t)1);
        djson::Json rm = tj(R"({"user_id":"42","channel_id":"401","message_id":"31","emoji":{"name":"👍"}})");
        CHECK(rs.applyDispatch("MESSAGE_REACTION_REMOVE", rm).kind == Change::MessageEdit);
        CHECK(reactionsOf("31")[0].count == 1 && !reactionsOf("31")[0].me);
        djson::Json rm2 = tj(R"({"user_id":"4","channel_id":"401","message_id":"31","emoji":{"name":"👍"}})");
        rs.applyDispatch("MESSAGE_REACTION_REMOVE", rm2);
        CHECK(reactionsOf("31").empty());                                                           // last one gone: the chip goes
        djson::Json nomsg = tj(R"({"user_id":"4","channel_id":"401","message_id":"999","emoji":{"name":"👍"}})");
        CHECK(rs.applyDispatch("MESSAGE_REACTION_ADD", nomsg).kind == Change::None);                // a message we do not have
        CHECK(!rs.applyReactionLocal("401", "999", up, true));
        rs.applyDispatch("MESSAGE_REACTION_ADD", a1);
        djson::Json rme = tj(R"({"channel_id":"401","message_id":"31","emoji":{"name":"👍"}})");
        CHECK(rs.applyDispatch("MESSAGE_REACTION_REMOVE_EMOJI", rme).kind == Change::MessageEdit);
        CHECK(reactionsOf("31").empty());
        rs.applyDispatch("MESSAGE_REACTION_ADD", a1);
        djson::Json rma = tj(R"({"channel_id":"401","message_id":"31"})");
        rs.applyDispatch("MESSAGE_REACTION_REMOVE_ALL", rma);
        CHECK(reactionsOf("31").empty());

        // typing, with a clock we control
        long long now = 1000000;
        rs.setClock([&] { return now; });
        djson::Json ty1 = tj(R"({"channel_id":"401","user_id":"4"})");
        djson::Json ty2 = tj(R"({"channel_id":"401","user_id":"9","member":{"nick":"Nicky","user":{"id":"9","username":"nine"}}})");
        djson::Json ty3 = tj(R"({"channel_id":"501","user_id":"7"})");
        djson::Json ty4 = tj(R"({"channel_id":"401","user_id":"123"})");
        djson::Json tyme = tj(R"({"channel_id":"401","user_id":"42"})");
        rs.applyDispatch("TYPING_START", ty1);
        rs.applyDispatch("TYPING_START", ty2);
        rs.applyDispatch("TYPING_START", ty3);
        rs.applyDispatch("TYPING_START", ty4);
        rs.applyDispatch("TYPING_START", tyme);                                                     // ourselves: not shown
        {
            std::lock_guard<std::mutex> l(rs.mutex());
            const auto names = rs.typingNames("401");
            CHECK_EQ(names.size(), (size_t)3);
            CHECK_STR(names[0], "Someone");                                                         // unknown user, newest first
            CHECK_STR(names[1], "Nicky");                                                           // from the member's nick
            CHECK_STR(names[2], "bob");                                                             // from an earlier message of theirs
            CHECK_STR(rs.typingNames("501")[0], "Ann");                                             // from the DM's recipient
        }
        now += 9000;
        { std::lock_guard<std::mutex> l(rs.mutex()); CHECK_EQ(rs.typingNames("401").size(), (size_t)3); }
        now += 2000;                                                                                // ten seconds are over
        { std::lock_guard<std::mutex> l(rs.mutex()); CHECK(rs.typingNames("401").empty()); }
        rs.applyDispatch("TYPING_START", ty1);
        djson::Json sent = tj(R"({"id":"32","channel_id":"401","content":"done typing","timestamp":"2026-11-06T10:00:00Z","author":{"id":"4","username":"bob"}})");
        rs.applyDispatch("MESSAGE_CREATE", sent);                                                   // a message ends their typing
        { std::lock_guard<std::mutex> l(rs.mutex()); CHECK(rs.typingNames("401").empty()); }

        // unread: only messages from others, in a channel that is not the one open
        rs.setActiveChannel("401");
        djson::Json in402 = tj(R"({"id":"40","channel_id":"402","content":"x","author":{"id":"4","username":"bob"}})");
        djson::Json in401 = tj(R"({"id":"41","channel_id":"401","content":"x","author":{"id":"4","username":"bob"}})");
        djson::Json mine402 = tj(R"({"id":"42","channel_id":"402","content":"x","author":{"id":"42","username":"me"}})");
        rs.applyDispatch("MESSAGE_CREATE", in401);
        rs.applyDispatch("MESSAGE_CREATE", mine402);
        {
            std::lock_guard<std::mutex> l(rs.mutex());
            CHECK(!rs.isUnread("401") && !rs.isUnread("402") && !rs.guildUnread(*rs.guild("90")));
        }
        rs.applyDispatch("MESSAGE_CREATE", in402);
        {
            std::lock_guard<std::mutex> l(rs.mutex());
            CHECK(rs.isUnread("402") && !rs.isUnread("401") && rs.guildUnread(*rs.guild("90")));
        }
        rs.setActiveChannel("402");                                                                 // opening it reads it
        { std::lock_guard<std::mutex> l(rs.mutex()); CHECK(!rs.isUnread("402") && !rs.guildUnread(*rs.guild("90"))); }

        // unread badges, mention counters, mutes: READY's read_state + user_guild_settings, live messages, MESSAGE_ACK, mark as read
        {
            State ur;
            djson::Json rj = tj(R"({"session_id":"s","user":{"id":"42","username":"me"},
              "guilds":[{"id":"5","name":"G","channels":[
                 {"id":"504","type":4,"name":"QUIET","position":0},
                 {"id":"501","type":0,"name":"a","position":0,"last_message_id":"500"},
                 {"id":"502","type":0,"name":"b","position":1,"last_message_id":"600"},
                 {"id":"503","type":0,"name":"c","position":2,"parent_id":"504","last_message_id":"700"}]}],
              "private_channels":[{"id":"901","type":1,"last_message_id":"900","recipients":[{"id":"7","username":"ann"}]}],
              "read_state":{"entries":[{"id":"501","last_message_id":"500","mention_count":0},{"id":"502","last_message_id":"590","mention_count":2},
                                       {"id":"503","last_message_id":"100","mention_count":0},{"id":"901","last_message_id":"800","mention_count":0}],"version":1},
              "user_guild_settings":{"entries":[{"guild_id":"5","muted":false,"channel_overrides":[{"channel_id":"504","muted":true}]}]}})");
            ur.applyReady(parseReady(rj));
            std::lock_guard<std::mutex> l(ur.mutex());
            CHECK(!ur.isUnread("501") && ur.isUnread("502") && !ur.isUnread("503"));              // 503 is behind, but its category is muted
            CHECK(ur.isMuted("503") && !ur.isMuted("502"));
            CHECK_EQ(ur.mentionCount("502"), 2);
            CHECK_EQ(ur.guildMentions(*ur.guild("5")), 2);
            CHECK(ur.guildUnread(*ur.guild("5")));
            CHECK_EQ(ur.unreadChannelIds("5").size(), (size_t)1);
            CHECK_EQ(ur.unreadChannelIds("5", true).size(), (size_t)2);
            CHECK(ur.unreadChannelIds("5", true)[0] == "502");                                     // the sidebar's order
            CHECK(ur.isUnread("901") && ur.dmMentions() == 1 && ur.unreadDmCount() == 1);         // DMs arrive in READY here, with their read state
            std::string was;
            CHECK(ur.hasUnreadSince("502", was) && was == "590");
            CHECK(!ur.hasUnreadSince("501", was));
        }
        {
            State ur;
            djson::Json rj = tj(R"({"session_id":"s","user":{"id":"42","username":"me"},
              "guilds":[{"id":"5","name":"G","channels":[{"id":"502","type":0,"name":"b","last_message_id":"600"},{"id":"503","type":0,"name":"c","last_message_id":"700"}]}],
              "private_channels":[{"id":"901","type":1,"last_message_id":"900","recipients":[{"id":"7","username":"ann"}]}],
              "read_state":[{"id":"502","last_message_id":"590","mention_count":2},{"id":"503","last_message_id":"100"},{"id":"901","last_message_id":"800"}]})");
            ur.applyReady(parseReady(rj));                                                           // (the older shape: a plain array)
            auto items = ur.markRead("502");
            CHECK(items.size() == 1 && items[0].channelId == "502" && items[0].messageId == "600");
            { std::lock_guard<std::mutex> l(ur.mutex()); CHECK(!ur.isUnread("502") && ur.mentionCount("502") == 0 && ur.lastAck("502") == "600"); }
            CHECK(ur.markRead("502").empty());                                                       // already read: nothing to tell Discord
            djson::Json ack = tj(R"({"channel_id":"503","message_id":"700","mention_count":0})");
            ur.applyDispatch("MESSAGE_ACK", ack);                                                    // read on another device
            { std::lock_guard<std::mutex> l(ur.mutex()); CHECK(!ur.isUnread("503")); }
            djson::Json ping = tj(R"({"id":"710","channel_id":"503","content":"hey <@42>","author":{"id":"4","username":"bob"},"mentions":[{"id":"42","username":"me"}]})");
            djson::Json plain = tj(R"({"id":"711","channel_id":"502","content":"hello","author":{"id":"4","username":"bob"}})");
            djson::Json dm = tj(R"({"id":"910","channel_id":"901","content":"psst","author":{"id":"7","username":"ann"}})");
            djson::Json everyone = tj(R"({"id":"712","channel_id":"502","content":"@everyone","mention_everyone":true,"author":{"id":"4","username":"bob"}})");
            for (const djson::Json* m : {&ping, &plain, &dm, &everyone}) ur.applyDispatch("MESSAGE_CREATE", *m);
            {
                std::lock_guard<std::mutex> l(ur.mutex());
                CHECK_EQ(ur.mentionCount("503"), 1);                                                 // a mention counts
                CHECK_EQ(ur.mentionCount("502"), 1);                                                 // @everyone counts, a plain message does not
                CHECK(ur.isUnread("502") && ur.mentionCount("901") == 1);                            // every DM message is a ping
                CHECK_EQ(ur.dmMentions(), 1);                                                        // one conversation, one badge: its count (or 1 if unread)
            }
            auto all = ur.markGuildRead("5");
            CHECK_EQ(all.size(), (size_t)2);                                                         // both channels had something
            { std::lock_guard<std::mutex> l(ur.mutex()); CHECK(!ur.guildUnread(*ur.guild("5")) && ur.guildMentions(*ur.guild("5")) == 0); }
            CHECK(ur.markGuildRead("5").empty());                                                    // nothing left: no requests
            CHECK_EQ(ur.markGuildRead("").size(), (size_t)1);                                        // the DMs
        }

        // edit / delete helpers and server emoji updates
        Message edited = base;
        edited.text = edited.content = "hi (edited by REST)";
        edited.edited = true;
        rs.replaceMessage(edited);
        { std::lock_guard<std::mutex> l(rs.mutex()); CHECK_STR((*rs.messages("401"))[0].text, "hi (edited by REST)"); }
        rs.removeMessage("401", "31");
        { std::lock_guard<std::mutex> l(rs.mutex()); bool still = false; for (const Message& m : *rs.messages("401")) still = still || m.id == "31"; CHECK(!still); }
        djson::Json ge = tj(R"({"guild_id":"90","emojis":[{"id":"70","name":"new1"},{"id":"71","name":"new2","animated":true}]})");
        rs.applyDispatch("GUILD_EMOJIS_UPDATE", ge);
        { std::lock_guard<std::mutex> l(rs.mutex()); CHECK(rs.guild("90")->emojis.size() == 2 && rs.guild("90")->emojis[1].animated); }
    }
    // ---- emoji files, the picker's data, URL encoding ----
    {
        CHECK_STR(cdn::twemojiName("👍"), "1f44d");
        CHECK_STR(cdn::twemojiName("❤️"), "2764");                                    // FE0F dropped
        CHECK_STR(cdn::twemojiName("🏳️‍🌈"), "1f3f3-fe0f-200d-1f308");                 // kept inside a joined sequence
        CHECK_STR(cdn::twemojiName("👨‍👩‍👧"), "1f468-200d-1f469-200d-1f467");
        CHECK_STR(cdn::twemojiName("#️⃣"), "23-20e3");
        CHECK_STR(cdn::twemojiName(""), "");
        Emoji up; up.name = "👍";
        Emoji custom; custom.id = "123"; custom.name = "wut"; custom.animated = true;
        CHECK_STR(cdn::emojiUrl(custom, 48), "https://cdn.discordapp.com/emojis/123.png?size=48");
        CHECK_STR(cdn::emojiUrl(up, 48), "https://cdn.jsdelivr.net/gh/jdecked/twemoji@15.1.0/assets/72x72/1f44d.png");
        cdn::setUnicodeEmojiBase("https://mirror.test/emoji");
        CHECK_STR(cdn::emojiUrl(up, 48), "https://mirror.test/emoji/1f44d.png");
        cdn::setUnicodeEmojiBase("https://cdn.jsdelivr.net/gh/jdecked/twemoji@15.1.0/assets/72x72/");
        CHECK_STR(cdn::emojiUrl(Emoji(), 48), "");

        CHECK(discord::emojiCategories().size() >= 5);
        CHECK_EQ(discord::quickReactions().size(), (size_t)6);
        size_t total = 0;
        for (const auto& cat : discord::emojiCategories()) {
            CHECK(std::string(cat.name).size() > 0 && cat.emoji.size() >= 20);
            std::set<std::string> seen;
            for (const std::string& e : cat.emoji) {
                total++;
                CHECK(!e.empty() && (unsigned char)e[0] >= 0x80);                    // a real emoji, not ASCII noise
                CHECK(!cdn::twemojiName(e).empty());
                CHECK(seen.insert(e).second);                                         // no duplicates inside a group
            }
        }
        CHECK(total > 250);
        CHECK_STR(api_urlEncode("❤️"), "%E2%9D%A4%EF%B8%8F");
        CHECK_STR(api_urlEncode("wut:123"), "wut%3A123");
        CHECK_STR(api_urlEncode("a-b_c.d~E9"), "a-b_c.d~E9");
        CHECK_STR(api_urlEncode(" /?"), "%20%2F%3F");
    }
    // ---- presence: a console icon, never a "Playing ..." activity (more in test_emoji.cpp) ----
    {
        djson::Json on = tj(identifyExtra(true, "xbox").c_str());
        const djson::View onv(on), pres = onv["presence"];
        CHECK_EQ(onv.integer("capabilities"), 13);
        CHECK_STR(pres.str("status"), "online");
        CHECK(pres["afk"].isFalse());
        CHECK_EQ(pres["activities"].size(), (size_t)0);
        CHECK_STR(onv["properties"].str("browser"), "Discord Embedded");
        djson::Json off = tj(identifyExtra(false, "xbox").c_str());
        CHECK(!djson::View(off)["properties"].valid());
        CHECK_EQ(djson::View(off)["presence"]["activities"].size(), (size_t)0);
    }
    // ---- settings ----
    {
        const std::string dir = "/tmp/dcu_test_settings";
        system(("rm -rf " + dir + " && mkdir -p " + dir).c_str());
        app::Settings s;
        CHECK(!s.showPresence && s.recentEmoji.empty());
        CHECK(!app::loadSettings(dir + "/settings.json", s));                         // nothing saved yet: defaults stay
        s.showPresence = true;
        s.console = "playstation";
        s.useEmoji("👍"); s.useEmoji("🔥"); s.useEmoji("👍");
        CHECK(s.recentEmoji.size() == 2 && s.recentEmoji[0] == "👍" && s.recentEmoji[1] == "🔥");   // most recent first, no repeats
        for (int i = 0; i < 30; i++) s.useEmoji("e" + std::to_string(i));
        CHECK_EQ(s.recentEmoji.size(), app::Settings::kMaxRecentEmoji);
        CHECK(app::saveSettings(dir + "/settings.json", s));
        app::Settings back;
        CHECK(app::loadSettings(dir + "/settings.json", back));
        CHECK(back.showPresence && back.console == "playstation" && back.recentEmoji == s.recentEmoji);
        FILE* old = fopen((dir + "/settings.json").c_str(), "wb");             // the old default-on key is not honoured
        fputs("{\"show_presence\":true}", old);
        fclose(old);
        app::Settings upgraded;
        CHECK(app::loadSettings(dir + "/settings.json", upgraded) && !upgraded.showPresence);
        FILE* f = fopen((dir + "/settings.json").c_str(), "wb");
        fputs("{broken", f);
        fclose(f);
        app::Settings dflt;
        CHECK(!app::loadSettings(dir + "/settings.json", dflt) && !dflt.showPresence);   // damaged file: defaults, no crash
    }
    // ---- theme settings: saved, restored, and bad values are brought into range ----
    {
        const std::string dir = "/tmp/dcu_test_theme";
        system(("rm -rf " + dir + " && mkdir -p " + dir).c_str());
        app::Settings s;
        CHECK(s.theme.mode == ui::theme::Dark && s.theme.preset == 0 && s.markReadOnDiscord);   // the defaults are today's look
        s.theme.mode = ui::theme::Oled;
        s.theme.applyPreset(4);
        s.theme.glass = true;
        s.theme.background = "city.jpg";
        s.theme.bgOpacity = 35;
        s.theme.panelOpacity = 70;
        s.theme.setAccent({0x12, 0x34, 0x56}, false);
        s.theme.custom[ui::theme::R_Chat] = true;
        s.theme.color[ui::theme::R_Chat] = {0x20, 0x21, 0x22};
        s.markReadOnDiscord = false;
        CHECK(app::saveSettings(dir + "/settings.json", s));
        app::Settings back;
        CHECK(app::loadSettings(dir + "/settings.json", back));
        CHECK(back.theme == s.theme && !back.markReadOnDiscord);
        CHECK(back.theme.preset == -1 && back.theme.accent.r == 0x12 && back.theme.accent2.r == ui::theme::preset(4).b.r);   // the custom accent kept, the preset's gradient end too
        CHECK(!back.theme.custom[ui::theme::R_Rail] && back.theme.custom[ui::theme::R_Chat] && back.theme.color[ui::theme::R_Chat].b == 0x22);
        FILE* f = fopen((dir + "/settings.json").c_str(), "wb");
        fputs("{\"theme\":{\"mode\":9,\"preset\":77,\"background\":\"../../etc/passwd\",\"background_opacity\":500,\"panel_opacity\":-4,\"accent\":\"nonsense\",\"colors\":{\"text\":\"#FFFFFF\",\"rail\":\"zzz\"}}}", f);
        fclose(f);
        app::Settings wild;
        CHECK(app::loadSettings(dir + "/settings.json", wild));
        CHECK(wild.theme.mode == ui::theme::Light && wild.theme.preset == ui::theme::kPresetCount - 1);   // clamped, not trusted
        CHECK(wild.theme.background.empty() && wild.theme.bgOpacity == 100 && wild.theme.panelOpacity == 20);   // a path is never a background
        CHECK(wild.theme.custom[ui::theme::R_Text] && !wild.theme.custom[ui::theme::R_Rail]);
        CHECK(ui::theme::isPictureName("Sky.JPG") && ui::theme::isPictureName("a.png") && !ui::theme::isPictureName("notes.txt") && !ui::theme::isPictureName(".hidden.png"));
    }
    // ---- token store ----
    {
        using namespace auth;
        CHECK_STR(cleanToken("  \"MTIzNDU2Nzg5MDEyMzQ1Njc4.abcdef.ghijklmnopqrstuvwxyz\"\r\n"), "MTIzNDU2Nzg5MDEyMzQ1Njc4.abcdef.ghijklmnopqrstuvwxyz");
        CHECK_STR(cleanToken("short"), "");
        CHECK_STR(cleanToken("two words that are long enough to pass"), "");
        CHECK_STR(cleanToken("Bot abc"), "Bot abc");

        const std::string dir = "/tmp/dcu_test_store";
        system(("rm -rf " + dir + " && mkdir -p " + dir).c_str());
        Accounts a;
        CHECK(!load(accountsPath(dir), a));
        addAccount(a, "one", "token-one-aaaaaaaaaaaaaaaa");
        addAccount(a, "two", "token-two-bbbbbbbbbbbbbbbb");
        CHECK_EQ(addAccount(a, "uno", "token-one-aaaaaaaaaaaaaaaa"), 0); // same token: updated, not doubled
        CHECK_EQ(a.list.size(), (size_t)2);
        CHECK_STR(a.list[0].name, "uno");
        CHECK(save(accountsPath(dir), a));
        Accounts b;
        CHECK(load(accountsPath(dir), b));
        CHECK(b.list.size() == 2 && b.last == 0 && b.current() && b.current()->token == "token-one-aaaaaaaaaaaaaaaa");
        removeAccount(b, 0);
        CHECK(b.list.size() == 1 && b.last == 0 && b.current()->name == "two");
        removeAccount(b, 0);
        CHECK(b.list.empty() && b.current() == nullptr);

        FILE* f = fopen(tokenFilePath(dir).c_str(), "wb");
        fputs("  MTIzNDU2Nzg5MDEyMzQ1Njc4.abcdef.ghijklmnopqrstuvwxyz \n", f);
        fclose(f);
        Accounts c;
        CHECK(importTokenFile(tokenFilePath(dir), c, "from token.txt"));
        CHECK(c.list.size() == 1 && c.list[0].name == "from token.txt");
        CHECK(!importTokenFile(tokenFilePath(dir), c, "again")); // the file is gone
        // garbage in accounts.json is not fatal
        f = fopen(accountsPath(dir).c_str(), "wb");
        fputs("{not json", f);
        fclose(f);
        Accounts d;
        CHECK(!load(accountsPath(dir), d) && d.list.empty());
    }
    return check::finish("test_model");
}
