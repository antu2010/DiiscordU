// voice_plugin.h -- what Settings > Voice in Games does: switch the DiiscordU Voice plugin, and get the AudioBridge
// module it needs from its GitHub releases. No UI and an injected network, so it is host-tested
// (tests/host/test_voice_plugin.cpp).
#pragma once
#include <functional>
#include <string>

#include "plugin_toggle.h"

namespace dcu {
namespace voiceplugin {

constexpr const char* kApiUrl = "https://api.github.com/repos/antu2010/WiiU-AudioBridge/releases/latest";

struct Paths { std::string plugins, modules, work; };   // work: temporary file, backup and version note

// GET url (redirects followed). True only for a complete "200" answer.
using Fetch = std::function<bool(const std::string& url, std::string& body, std::string& error)>;

struct Asset {
    std::string tag, url;
    std::string sha256;   // hex, empty if GitHub gave none
    bool zip = false;     // else the .wms itself
};
bool parseRelease(const std::string& json, Asset& out);
bool unzipModule(const std::string& zip, std::string& module, std::string& error);
std::string sha256Hex(const std::string& data);
bool download(const Fetch& fetch, std::string& module, std::string& tag, std::string& error);
bool install(const std::string& module, const std::string& tag, const Paths& p, std::string& error);

struct State {
    bool installed = false, enabled = false, bridgePresent = false;
    std::string bridgeTag;   // the release DiiscordU installed ("" = not by DiiscordU)
    std::string othersOn;    // other AudioBridge plugins that are switched on
};
State read(const Paths& p);

enum class Action { Enable, Disable, UpdateBridge };

struct Message {
    std::string title, text;   // empty title = nothing to say (cancelled)
    bool error = false;
    bool changed = false;      // something on the card changed: a restart is needed
};
// Enable downloads AudioBridge only when there is none; UpdateBridge always gets the latest.
Message run(Action action, const Paths& p, const Fetch& fetch, const std::function<bool()>& cancelled);

} // namespace voiceplugin
} // namespace dcu
