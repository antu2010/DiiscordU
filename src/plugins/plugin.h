// The plugin framework. A plugin is a small class that overrides the hooks it cares about; the app calls the hooks of every ENABLED
// plugin at fixed points (typing, sending a message, naming an upload, the picker, deleted messages). Every plugin is off until the
// user switches it on in Settings > Plugins, and the page is generated from the registry, so a new plugin needs no UI code.
// How to write one: docs/PLUGINS.md.
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "plugins.h"

namespace plugins {

// What a plugin may know about the message that is about to be sent.
struct OutgoingContext {
    std::string channelId;
    bool isDm = false;                    // a DM or group DM (no server)
    bool isReply = false;
    std::set<std::string> usableEmojiIds; // custom emoji the user may use here without Nitro (this server's own)
};

class Plugin {
public:
    virtual ~Plugin() {}

    // ---- identity (the page shows name + description; the id is the key in settings.json, so never change it)
    virtual const char* id() const = 0;            // lower-case letters, digits and '_'
    virtual const char* name() const = 0;          // "Silent typing"
    virtual const char* description() const = 0;   // one or two sentences
    // Non-null: turning the plugin on needs a second press, with this as the headline ("Breaks Discord's Terms of Service").
    virtual const char* warning() const { return nullptr; }

    // ---- hooks. They may run on any thread (the UI, the REST thread, the gateway thread): keep them quick, and guard your own
    // state with a mutex. A hook of a disabled plugin is never called.
    virtual bool allowTyping() { return true; }                                                  // false: do not tell Discord we are typing
    virtual std::string outgoingText(const OutgoingContext&, const std::string& text) { return text; }   // change the text of a message about to be sent
    virtual void sendOptions(const OutgoingContext&, SendOptions&) {}                              // silent / no reply ping
    virtual std::string uploadName(const std::string& name, uint64_t seed) { (void)seed; return name; }   // the file name of a picture about to be sent
    virtual bool keepDeletedMessages() const { return false; }     // messages others delete stay in the chat, marked
    virtual bool stickerTab() const { return false; }              // the emoji picker gets a "Stickers" tab
    virtual bool allServersEmojiTab() const { return false; }      // the emoji picker gets an "All servers" tab
};

// The plugins of the app and which are on. Thread-safe. Hooks are run in registration order.
class Registry {
public:
    Registry() {}
    Registry(const Registry&) = delete;
    Registry& operator=(const Registry&) = delete;

    void add(std::unique_ptr<Plugin> p);             // registers it (off). Ids must be unique: a repeated one is ignored.
    size_t count() const { return entries_.size(); }  // add() all plugins before sharing the registry between threads
    Plugin& at(size_t i) const { return *entries_[i]->plugin; }
    bool enabled(size_t i) const { return entries_[i]->on.load(); }
    bool enabled(const std::string& id) const;
    void setEnabled(const std::string& id, bool on);

    // The on/off state by id, for settings.json and the settings page (plugins that are off are listed too).
    std::map<std::string, bool> state() const;
    void restore(const std::map<std::string, bool>& s);   // unknown ids are ignored, missing ones are off

    // ---- running the hooks of the enabled plugins
    bool allowTyping() const;
    std::string outgoingText(const OutgoingContext& ctx, std::string text) const;
    SendOptions sendOptions(const OutgoingContext& ctx) const;
    std::string uploadName(const std::string& name, uint64_t seed) const;
    bool keepDeletedMessages() const;
    bool stickerTab() const;
    bool allServersEmojiTab() const;

    // The same questions answered for a given on/off map (the UI asks with its copy of the preferences).
    static bool isOn(const std::map<std::string, bool>& s, const std::string& id) { auto it = s.find(id); return it != s.end() && it->second; }
    bool stickerTab(const std::map<std::string, bool>& s) const;
    bool allServersEmojiTab(const std::map<std::string, bool>& s) const;

private:
    struct Entry { std::unique_ptr<Plugin> plugin; std::atomic<bool> on{false}; };
    std::vector<std::unique_ptr<Entry>> entries_;
};

// Registers the plugins that come with the app (builtin.cpp). A new plugin of yours is added to that list.
void registerBuiltins(Registry& r);

} // namespace plugins
