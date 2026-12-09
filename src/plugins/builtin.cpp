// The plugins that come with the app, each a few lines. To add yours: write a class like these, then add one line to registerBuiltins().
#include "plugin.h"

namespace plugins {
namespace {

class SilentTyping : public Plugin {
public:
    const char* id() const override { return "silent_typing"; }
    const char* name() const override { return "Silent typing"; }
    const char* description() const override { return "Others never see \"is typing...\" while you write."; }
    bool allowTyping() override { return false; }
};

class MessageLogger : public Plugin {
public:
    const char* id() const override { return "message_logger"; }
    const char* name() const override { return "Message logger"; }
    const char* description() const override { return "Messages deleted by others stay in the chat, marked, and edited ones remember what they said before. Kept until you leave the channel or restart."; }
    bool keepDeletedMessages() const override { return true; }
};

class NoReplyPing : public Plugin {
public:
    const char* id() const override { return "no_reply_ping"; }
    const char* name() const override { return "No reply ping"; }
    const char* description() const override { return "Replying does not @ping the person you reply to."; }
    void sendOptions(const OutgoingContext& ctx, SendOptions& o) override { if (ctx.isReply) o.noReplyPing = true; }
};

class SilentMessages : public Plugin {
public:
    const char* id() const override { return "silent_messages"; }
    const char* name() const override { return "Silent messages"; }
    const char* description() const override { return "Everything you send is silent: no notification for the others."; }
    void sendOptions(const OutgoingContext&, SendOptions& o) override { o.silent = true; }
};

// The UI looks this one up by id (Registry::isOn): when on, a message with formatting is shown rendered before it is sent.
class MarkdownPreview : public Plugin {
public:
    const char* id() const override { return "markdown_preview"; }
    const char* name() const override { return "Markdown preview"; }
    const char* description() const override { return "Messages with formatting are shown rendered first: A sends, X edits, B cancels."; }
};

class AnonymousUploads : public Plugin {
public:
    const char* id() const override { return "anonymous_uploads"; }
    const char* name() const override { return "Anonymous file names"; }
    const char* description() const override { return "Pictures are sent under a random file name instead of the screenshot's own."; }
    std::string uploadName(const std::string& name, uint64_t seed) override { return anonymousFileName(name, seed); }
};

class CleanLinks : public Plugin {
public:
    const char* id() const override { return "clean_links"; }
    const char* name() const override { return "Clean links"; }
    const char* description() const override { return "Cuts tracking parts (utm_..., fbclid, ...) out of links you send."; }
    std::string outgoingText(const OutgoingContext&, const std::string& text) override { return clearUrls(text); }
};

class FakeEmoji : public Plugin {
public:
    const char* id() const override { return "fake_emoji"; }
    const char* name() const override { return "Fake emoji"; }
    const char* description() const override { return "Emoji from other servers are sent as pictures (a link to the emoji), so they show up even without Nitro. The emoji picker gets an \"All servers\" tab."; }
    const char* warning() const override { return "Breaks Discord's Terms of Service"; }
    std::string outgoingText(const OutgoingContext& ctx, const std::string& text) override {
        return text.find('<') == std::string::npos ? text : plugins::fakeEmoji(text, ctx.usableEmojiIds);
    }
    bool allServersEmojiTab() const override { return true; }
};

class FakeStickers : public Plugin {
public:
    const char* id() const override { return "fake_stickers"; }
    const char* name() const override { return "Fake stickers"; }
    const char* description() const override { return "The emoji picker gets a Stickers tab. A sticker is sent as a picture (a link), so it shows without Nitro."; }
    const char* warning() const override { return "Breaks Discord's Terms of Service"; }
    bool stickerTab() const override { return true; }
};

} // namespace

void registerBuiltins(Registry& r) {
    r.add(std::unique_ptr<Plugin>(new SilentTyping()));
    r.add(std::unique_ptr<Plugin>(new MessageLogger()));
    r.add(std::unique_ptr<Plugin>(new NoReplyPing()));
    r.add(std::unique_ptr<Plugin>(new SilentMessages()));
    r.add(std::unique_ptr<Plugin>(new MarkdownPreview()));
    r.add(std::unique_ptr<Plugin>(new AnonymousUploads()));
    r.add(std::unique_ptr<Plugin>(new CleanLinks()));
    r.add(std::unique_ptr<Plugin>(new FakeEmoji()));
    r.add(std::unique_ptr<Plugin>(new FakeStickers()));
}

} // namespace plugins
