#include "plugin.h"

namespace plugins {

void Registry::add(std::unique_ptr<Plugin> p) {
    if (!p) return;
    for (const auto& e : entries_) if (std::string(e->plugin->id()) == p->id()) return;
    auto e = std::unique_ptr<Entry>(new Entry());
    e->plugin = std::move(p);
    entries_.push_back(std::move(e));
}

bool Registry::enabled(const std::string& id) const {
    for (const auto& e : entries_) if (id == e->plugin->id()) return e->on.load();
    return false;
}

void Registry::setEnabled(const std::string& id, bool on) {
    for (auto& e : entries_) if (id == e->plugin->id()) e->on = on;
}

std::map<std::string, bool> Registry::state() const {
    std::map<std::string, bool> s;
    for (const auto& e : entries_) s[e->plugin->id()] = e->on.load();
    return s;
}

void Registry::restore(const std::map<std::string, bool>& s) {
    for (auto& e : entries_) e->on = isOn(s, e->plugin->id());
}

bool Registry::allowTyping() const {
    for (const auto& e : entries_) if (e->on.load() && !e->plugin->allowTyping()) return false;
    return true;
}

std::string Registry::outgoingText(const OutgoingContext& ctx, std::string text) const {
    for (const auto& e : entries_) if (e->on.load()) text = e->plugin->outgoingText(ctx, text);
    return text;
}

SendOptions Registry::sendOptions(const OutgoingContext& ctx) const {
    SendOptions o;
    for (const auto& e : entries_) if (e->on.load()) e->plugin->sendOptions(ctx, o);
    return o;
}

std::string Registry::uploadName(const std::string& name, uint64_t seed) const {
    std::string n = name;
    for (const auto& e : entries_) if (e->on.load()) n = e->plugin->uploadName(n, seed);
    return n;
}

bool Registry::keepDeletedMessages() const {
    for (const auto& e : entries_) if (e->on.load() && e->plugin->keepDeletedMessages()) return true;
    return false;
}

bool Registry::stickerTab() const {
    for (const auto& e : entries_) if (e->on.load() && e->plugin->stickerTab()) return true;
    return false;
}

bool Registry::allServersEmojiTab() const {
    for (const auto& e : entries_) if (e->on.load() && e->plugin->allServersEmojiTab()) return true;
    return false;
}

bool Registry::stickerTab(const std::map<std::string, bool>& s) const {
    for (const auto& e : entries_) if (isOn(s, e->plugin->id()) && e->plugin->stickerTab()) return true;
    return false;
}

bool Registry::allServersEmojiTab(const std::map<std::string, bool>& s) const {
    for (const auto& e : entries_) if (isOn(s, e->plugin->id()) && e->plugin->allServersEmojiTab()) return true;
    return false;
}

} // namespace plugins
