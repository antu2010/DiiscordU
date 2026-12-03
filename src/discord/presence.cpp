#include "presence.h"

#include <nlohmann/json.hpp>

#include "../util/json_safe.h"

namespace discord {

std::string normalizeConsole(const std::string& s) {
    std::string low;
    for (char c : s) low += (char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
    if (low == "playstation" || low == "ps5" || low == "ps" || low == "playstation 5") return "playstation";
    return "xbox";
}

MyStatus normalizeStatus(int v) { return v == 1 ? MyStatus::Invisible : v == 2 ? MyStatus::DoNotDisturb : MyStatus::Online; }
const char* gatewayStatus(MyStatus s) { return s == MyStatus::Online ? "online" : s == MyStatus::DoNotDisturb ? "dnd" : "invisible"; }

std::string cleanCustomStatus(const std::string& in) {
    std::string t;
    for (unsigned char c : in) if (c >= 0x20 && c != 0x7f) t.push_back((char)c);
    size_t b = 0, e = t.size();
    while (b < e && t[b] == ' ') b++;
    while (e > b && t[e - 1] == ' ') e--;
    t = t.substr(b, e - b);
    if (t.size() > kMaxCustomStatus) {
        size_t n = kMaxCustomStatus;
        while (n > 0 && ((unsigned char)t[n] & 0xC0) == 0x80) n--;   // do not cut a UTF-8 sequence in half
        t.resize(n);
    }
    return t;
}

static djson::Json presenceObject(MyStatus s, const std::string& textIn) {
    using djson::Json;
    const std::string text = cleanCustomStatus(textIn);
    Json p = Json::object();
    p["status"] = gatewayStatus(s);
    p["since"] = 0;
    Json acts = Json::array();
    if (!text.empty()) {
        Json a = Json::object();
        a["type"] = 4;                 // custom status
        a["name"] = "Custom Status";
        a["state"] = text;
        acts.push_back(std::move(a));
    }
    p["activities"] = std::move(acts);
    p["afk"] = false;
    return p;
}

std::string presenceUpdateFrame(MyStatus s, const std::string& text) {
    using djson::Json;
    Json o = Json::object();
    o["op"] = 3;
    o["d"] = presenceObject(s, text);
    return djson::dump(o);
}

std::string identifyExtra(bool consoleIcon, const std::string& console, MyStatus status, const std::string& customText) {
    using djson::Json;
    Json o = Json::object();
    o["capabilities"] = 13;
    o["compress"] = false;
    o["large_threshold"] = 50;
    if (consoleIcon) {
        const char* name = normalizeConsole(console) == "playstation" ? "PlayStation 5" : "Xbox";
        Json props = Json::object();
        props["os"] = name;
        props["browser"] = "Discord Embedded";
        props["device"] = name;
        o["properties"] = std::move(props);
    }
    o["presence"] = presenceObject(status, customText);
    return djson::dump(o);
}

} // namespace discord
