#include "settings.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include <nlohmann/json.hpp>

#include "../discord/presence.h"
#include "../util/json_safe.h"

namespace app {

void Settings::useEmoji(const std::string& emoji) {
    if (emoji.empty()) return;
    recentEmoji.erase(std::remove(recentEmoji.begin(), recentEmoji.end(), emoji), recentEmoji.end());
    recentEmoji.insert(recentEmoji.begin(), emoji);
    if (recentEmoji.size() > kMaxRecentEmoji) recentEmoji.resize(kMaxRecentEmoji);
}

int Settings::volumeOf(const std::string& userId) const {
    const auto it = userVolume.find(userId);
    return it == userVolume.end() ? 100 : it->second;
}

bool Settings::mutedFor(const std::string& userId) const {
    return std::find(userMuted.begin(), userMuted.end(), userId) != userMuted.end();
}

void Settings::setVolumeOf(const std::string& userId, int percent) {
    if (userId.empty()) return;
    percent = std::max(0, std::min(200, percent));
    if (percent == 100) userVolume.erase(userId);
    else if (userVolume.size() < 256 || userVolume.count(userId)) userVolume[userId] = percent;
}

void Settings::setMutedFor(const std::string& userId, bool muted) {
    if (userId.empty()) return;
    userMuted.erase(std::remove(userMuted.begin(), userMuted.end(), userId), userMuted.end());
    if (muted && userMuted.size() < 256) userMuted.push_back(userId);
}

namespace {
const char* const kRoleKeys[ui::theme::kRoleCount] = {"background", "rail", "sidebar", "chat", "raised", "text", "muted", "online", "danger"};

void loadTheme(djson::View t, ui::theme::Prefs& p) {
    using namespace ui::theme;
    auto num = [&](const char* k, int& dst) { if (t[k].isNumber()) dst = t.integer(k); };
    auto flagOf = [&](const char* k, bool& dst) { if (t[k].isBool()) dst = t[k].isTrue(); };
    auto colour = [&](djson::View o, const char* k, Rgb8& dst) {
        Rgb8 c;
        if (o[k].isString() && parseHex(o.str(k, 16).c_str(), c)) { dst = c; return true; }
        return false;
    };
    num("mode", p.mode);
    num("preset", p.preset);
    num("background_opacity", p.bgOpacity);
    num("panel_opacity", p.panelOpacity);
    flagOf("gradient", p.gradient);
    flagOf("glass", p.glass);
    if (t["background"].isString()) p.background = t.str("background", djson::kMaxUrl);
    if (p.preset >= 0) p.applyPreset(p.preset);   // a preset is defined by the table (a newer version may retune it)
    colour(t, "accent", p.accent);                // ... unless the file also carries colours of its own (custom, or a preset changed by hand)
    colour(t, "accent2", p.accent2);
    if (t["colors"].isObject())
        for (int i = 0; i < kRoleCount; i++) p.custom[i] = colour(t["colors"], kRoleKeys[i], p.color[i]);
    p.sanitize();
}

djson::Json themeJson(const ui::theme::Prefs& p) {
    using namespace ui::theme;
    djson::Json t = djson::Json::object();
    t["mode"] = p.mode;
    t["preset"] = p.preset;
    t["accent"] = toHex(p.accent);
    t["accent2"] = toHex(p.accent2);
    t["gradient"] = p.gradient;
    t["glass"] = p.glass;
    t["background"] = p.background;
    t["background_opacity"] = p.bgOpacity;
    t["panel_opacity"] = p.panelOpacity;
    djson::Json c = djson::Json::object();
    for (int i = 0; i < kRoleCount; i++) if (p.custom[i]) c[kRoleKeys[i]] = toHex(p.color[i]);
    t["colors"] = std::move(c);
    return t;
}
} // namespace

bool loadSettings(const std::string& path, Settings& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::string text;
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < djson::kMaxSmallPayload) text.append(buf, n);
    fclose(f);
    djson::Json doc;
    if (!djson::parse(text, doc, djson::kMaxSmallPayload) || !doc.is_object()) return false;
    const djson::View j(doc);
    // A new key on purpose: the old "show_presence" was on by default, so it is ignored and everybody starts as DiiscordU.
    out.showPresence = j["console_identity"].isTrue();
    if (j["console"].isString())   // an old "presence_app_id" is ignored: there is no game any more
        out.console = discord::normalizeConsole(j.str("console", 64));
    auto boolOf = [&](const char* k, bool& dst) { if (j[k].isBool()) dst = j[k].isTrue(); };
    auto intOf = [&](const char* k, int& dst, int lo, int hi) { if (j[k].isNumber()) dst = std::max(lo, std::min(hi, j.integer(k))); };
    intOf("status_mode", out.statusMode, 0, 2);
    if (j["status_text"].isString()) out.statusText = discord::cleanCustomStatus(j.str("status_text", 512));
    boolOf("notify_messages", out.notifyMessages);
    boolOf("sound_notification", out.soundNotification);
    boolOf("sound_ringtone", out.soundRingtone);
    boolOf("echo_cancel", out.echoCancel);
    boolOf("bad_network", out.badNetwork);
    boolOf("receive_video", out.receiveVideo);
    boolOf("allow_plaintext_token", out.allowPlaintextToken);
    boolOf("mark_read_on_discord", out.markReadOnDiscord);
    boolOf("check_updates", out.checkUpdates);
    boolOf("led_message", out.ledMessage);
    boolOf("led_call", out.ledCall);
    intOf("led_message_preset", out.ledMessagePreset, 0, led::kPresetCount - 1);
    intOf("led_call_preset", out.ledCallPreset, 0, led::kPresetCount - 1);
    intOf("led_hw_arg", out.ledHw.arg, 0, 1);
    intOf("led_hw_steady", out.ledHw.pattern[0], 0, led::kHwPatternMax);
    intOf("led_hw_pulse", out.ledHw.pattern[1], 0, led::kHwPatternMax);
    intOf("led_hw_fast", out.ledHw.pattern[2], 0, led::kHwPatternMax);
    if (j["led_custom"].isString()) { led::Pattern lp; if (led::parse(j.str("led_custom", 512), lp)) out.ledCustom = lp; }
    if (j["theme"].isObject()) loadTheme(j["theme"], out.theme);
    intOf("sound_volume", out.soundVolume, 0, 100);
    intOf("mic_volume", out.micVolume, 0, 300);
    intOf("output_volume", out.outputVolume, 0, 300);
    if (doc.contains("user_volume") && doc["user_volume"].is_object()) {
        size_t seen = 0;
        for (auto it = doc["user_volume"].begin(); it != doc["user_volume"].end() && seen < 512; ++it, ++seen)
            if (it.value().is_number() && djson::isSafeId(it.key())) out.setVolumeOf(it.key(), djson::View(it.value()).asInt());
    }
    if (doc.contains("plugins") && doc["plugins"].is_object()) {   // Settings > Plugins: id -> on
        size_t seen = 0;
        for (auto it = doc["plugins"].begin(); it != doc["plugins"].end() && seen < 256; ++it, ++seen)
            if (it.value().is_boolean() && !it.key().empty() && it.key().size() <= 48 && it.key().find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos) out.plugins[it.key()] = it.value().get<bool>();
    }
    for (const djson::View& it : j["user_muted"].items(512))
        if (it.isString() && djson::isSafeId(it.asString(djson::kMaxId))) out.setMutedFor(it.asString(djson::kMaxId), true);
    for (const djson::View& it : j["recent_emoji"].items(Settings::kMaxRecentEmoji)) {
        const std::string e = it.asString(64);
        if (!e.empty() && out.recentEmoji.size() < Settings::kMaxRecentEmoji) out.recentEmoji.push_back(e);
    }
    return true;
}

bool saveSettings(const std::string& path, const Settings& s) {
    using djson::Json;
    Json j = Json::object();
    j["console_identity"] = s.showPresence;
    j["console"] = s.console;
    j["status_mode"] = s.statusMode;
    j["status_text"] = s.statusText;
    j["notify_messages"] = s.notifyMessages;
    j["sound_notification"] = s.soundNotification;
    j["sound_ringtone"] = s.soundRingtone;
    j["echo_cancel"] = s.echoCancel;
    j["bad_network"] = s.badNetwork;
    j["receive_video"] = s.receiveVideo;
    j["allow_plaintext_token"] = s.allowPlaintextToken;
    j["mark_read_on_discord"] = s.markReadOnDiscord;
    j["check_updates"] = s.checkUpdates;
    j["led_message"] = s.ledMessage;
    j["led_call"] = s.ledCall;
    j["led_message_preset"] = s.ledMessagePreset;
    j["led_call_preset"] = s.ledCallPreset;
    j["led_hw_arg"] = s.ledHw.arg;
    j["led_hw_steady"] = s.ledHw.pattern[0];
    j["led_hw_pulse"] = s.ledHw.pattern[1];
    j["led_hw_fast"] = s.ledHw.pattern[2];
    j["led_custom"] = led::serialize(s.ledCustom);
    j["theme"] = themeJson(s.theme);
    j["sound_volume"] = s.soundVolume;
    j["mic_volume"] = s.micVolume;
    j["output_volume"] = s.outputVolume;
    Json uv = Json::object();
    {
        djson::Json pl = djson::Json::object();
        for (const auto& kv : s.plugins) pl[kv.first] = kv.second;
        j["plugins"] = std::move(pl);
    }
    for (const auto& kv : s.userVolume) uv[kv.first] = kv.second;
    j["user_volume"] = std::move(uv);
    Json um = Json::array();
    for (const std::string& u : s.userMuted) um.push_back(u);
    j["user_muted"] = std::move(um);
    Json r = Json::array();
    for (const std::string& e : s.recentEmoji) r.push_back(e);
    j["recent_emoji"] = std::move(r);
    const std::string text = j.dump(2, ' ', false, Json::error_handler_t::replace);
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    bool ok = false;
    if (f) {
        ok = fputs(text.c_str(), f) >= 0;
        ok = (fclose(f) == 0) && ok;
    }
    if (!ok) { remove(tmp.c_str()); return false; }
    remove(path.c_str());
    return rename(tmp.c_str(), path.c_str()) == 0;
}

} // namespace app
