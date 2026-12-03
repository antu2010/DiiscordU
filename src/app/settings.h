// Small settings kept in sd:/wiiu/apps/DiiscordU/settings.json.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "../ui/theme.h"

namespace app {

struct Settings {
    int statusMode = 0;                     // 0 online, 1 invisible, 2 do not disturb (discord::MyStatus)
    std::string statusText;                 // the custom status line ("" = none)
    bool showPresence = true;               // the console icon next to your status (see discord/presence.h)
    std::string console = "xbox";           // which console icon: "xbox" or "playstation"
    // Notifications and sounds (Settings > Notifications).
    bool notifyMessages = true;             // a banner on the GamePad for DMs, mentions and replies
    bool soundNotification = true;          // the "ding" that goes with it
    bool soundRingtone = true;              // the ringtone of an incoming call
    int soundVolume = 80;                   // 0..100, for both sounds
    // Voice (Settings > Voice & Video).
    int micVolume = 100;                    // percent of the microphone signal, 0..300
    int outputVolume = 100;                 // percent of everybody's voice, 0..300
    bool echoCancel = true;
    bool receiveVideo = true;               // cameras and streams in calls (the console decodes H.264 in hardware)
    // Account storage (Settings > Account). Off: when the console OTP cannot be read, the token lives in RAM for this session only.
    // On: it is written to sd:/diiscordu/auth.json as PLAIN TEXT instead (see auth/token_storage.h).
    bool allowPlaintextToken = false;
    bool markReadOnDiscord = true;          // opening a channel / "mark as read" also tells Discord (so other devices clear their badges)
    ui::theme::Prefs theme;                 // Settings > Appearance
    std::map<std::string, int> userVolume;  // user id -> percent (0..200) for people whose volume is not 100
    std::vector<std::string> userMuted;     // user ids muted for us
    std::vector<std::string> recentEmoji;   // most recent first, at most kMaxRecentEmoji
    static const size_t kMaxRecentEmoji = 16;

    void useEmoji(const std::string& emoji);   // moves/puts it first
    int volumeOf(const std::string& userId) const;           // 100 when never changed
    bool mutedFor(const std::string& userId) const;
    void setVolumeOf(const std::string& userId, int percent);   // 100 forgets the entry
    void setMutedFor(const std::string& userId, bool muted);
};

bool loadSettings(const std::string& path, Settings& out);   // false = no usable file (out keeps its defaults)
bool saveSettings(const std::string& path, const Settings& s);

} // namespace app
