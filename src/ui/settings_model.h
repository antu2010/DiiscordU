// What the settings page lists, shared by the input code (what does button N do) and the drawing code (what is drawn there), so they
// cannot disagree. Pages are the left column; items are what the right side shows for the open page.
#pragma once
#include <string>
#include <vector>

#include "../plugins/plugin.h"

namespace ui {

struct SettingsPage { const char* label; int icon; };   // icon: a dsn::Icon value, kept as int so this header stays free of ImGui

enum SettingsItemKind { SI_Toggle, SI_Slider, SI_Button };
enum SettingsId {
    SID_ConsoleIcon = 1,
    SID_LogOut = 3, SID_PlaintextToken = 4,
    SID_MicVolume = 10, SID_OutputVolume = 11, SID_EchoCancel = 12, SID_ReceiveVideo = 13, SID_BadNetwork = 14,
    SID_NotifyMessages = 20, SID_SoundNotification = 21, SID_SoundRingtone = 22, SID_SoundVolume = 23, SID_TestDing = 24, SID_TestRing = 25,
    SID_MarkReadDiscord = 26,
    SID_LedMessage = 40, SID_LedMessagePreset = 41, SID_LedCall = 42, SID_LedCallPreset = 43, SID_LedEdit = 44, SID_LedTestMessage = 45, SID_LedTestCall = 46,
    SID_About = 51, SID_CheckUpdates = 52, SID_CheckNow = 53,
    SID_PluginBase = 400,                                       // Plugins: one toggle per registered plugin (SID_PluginBase + index)
    SID_SdLog = 30, SID_Reconnect = 31,
    SID_VoicePlugin = 60, SID_AudioBridge = 61, SID_VoiceOthers = 62, SID_VoiceHelp = 63,   // Voice in Games
    SID_PickH = 200, SID_PickS = 201, SID_PickV = 202,          // the colour picker's sliders
    SID_BgOpacity = 210, SID_PanelOpacity = 211,                // Appearance
    SID_AddAccount = 299, SID_AccountBase = 300,                // My Account: one button per saved account (SID_AccountBase + index), then Add
    SID_MixerUser = 100,   // the mixer's sliders (not a settings page)
};

struct SettingsItem { SettingsItemKind kind; int id; const char* label; const char* hint; };

static const int kSettingsPageCount = 8;
static const int kPluginsPage = 4;      // generated from the plugin registry
static const int kAdvancedPage = 6;    // + an "about" row added by AppUi::settingsItemsNow (version and build time)
static const int kVoicePluginPage = 7; // built by AppUi::settingsItemsNow (it shows what is on the SD card)
static const int kLedPage = 5;         // Home LED: built by AppUi::settingsItemsNow (the labels show the chosen animations)
static const int kAppearancePage = 1;   // drawn by theme_ui.cpp, not from settingsItems()
inline const char* settingsPageLabel(int page) {
    static const char* labels[kSettingsPageCount] = {"My Account", "Appearance", "Voice & Video", "Notifications", "Plugins", "Home LED", "Advanced", "Voice in Games"};
    return labels[page < 0 ? 0 : page >= kSettingsPageCount ? kSettingsPageCount - 1 : page];
}

inline std::vector<SettingsItem> settingsItems(int page) {
    switch (page) {
    case 0: return {{SI_Toggle, SID_ConsoleIcon, "Sign in as an Xbox to show a console icon", "Off: DiiscordU says it is DiiscordU on a Wii U. On may raise the risk of a ban. Reconnects."},
                    {SI_Toggle, SID_PlaintextToken, "Save my login as plain text if needed", "Normally the login is encrypted with this console's key. If that key cannot be read it is kept in memory only. Turn this on to store it unencrypted on the SD card instead."},
                    {SI_Button, SID_LogOut, "Log Out", "Signs this console out of Discord."}};
    case 1: return {};   // Appearance
    case 2: return {{SI_Slider, SID_MicVolume, "Microphone volume", "How loud the GamePad microphone is."},
                    {SI_Slider, SID_OutputVolume, "Output volume", "How loud everybody in the call is."},
                    {SI_Toggle, SID_EchoCancel, "Echo cancellation", "Keeps the speakers out of the microphone. Turn it off with headphones."},
                    {SI_Toggle, SID_ReceiveVideo, "Show video in calls", "Cameras and streams. Applies from the next call; turn it off if calls stutter."},
                    {SI_Toggle, SID_BadNetwork, "Bad connection mode", "For weak Wi-Fi: sound and video play a little later but without stuttering, and your camera and microphone use less data."}};
    case 3: return {{SI_Toggle, SID_NotifyMessages, "Message notifications", "A banner on the GamePad for DMs, mentions and replies."},
                    {SI_Toggle, SID_SoundNotification, "Notification sound", "A short ding with each banner."},
                    {SI_Toggle, SID_SoundRingtone, "Call ringtone", "Rings while somebody is calling you."},
                    {SI_Slider, SID_SoundVolume, "Sound volume", "For the ringtone and the ding."},
                    {SI_Toggle, SID_MarkReadDiscord, "Mark as read on Discord", "Opening a channel, or pressing L, also clears the badges on your other devices."},
                    {SI_Button, SID_TestDing, "Test the notification sound", ""},
                    {SI_Button, SID_TestRing, "Test the ringtone", ""}};
    case 4: return {};   // Plugins: generated from the registry (pluginItems)
    case 5: return {};   // Home LED: built by AppUi (the labels name the chosen animations)
    default: return {{SI_Toggle, SID_SdLog, "Save a log to the SD card", "diiscordu-log.txt, for finding bugs."},
                     {SI_Button, SID_Reconnect, "Reconnect to Discord", "Drops the connection and signs in again."},
                     {SI_Toggle, SID_CheckUpdates, "Check for updates at start", "Asks github.com once when the app starts whether a newer release exists. It only tells you; you update by hand."}};
    }
}

// My Account with the account switcher: a button for each saved account (labels from `accountLabels`, which must outlive the result),
// "Add account", then the page's usual items. Other pages are unchanged.
inline std::vector<SettingsItem> settingsItems(int page, const std::vector<std::string>& accountLabels) {
    std::vector<SettingsItem> items = settingsItems(page);
    if (page != 0) return items;
    std::vector<SettingsItem> out;
    for (size_t i = 0; i < accountLabels.size(); i++)
        out.push_back({SI_Button, SID_AccountBase + (int)i, accountLabels[i].c_str(), ""});
    out.push_back({SI_Button, SID_AddAccount, "Add account", ""});
    out.insert(out.end(), items.begin(), items.end());
    return out;
}
// The Plugins page: one toggle per plugin, named and described by the plugin itself.
inline std::vector<SettingsItem> pluginItems(const plugins::Registry& reg) {
    std::vector<SettingsItem> out;
    for (size_t i = 0; i < reg.count(); i++) out.push_back({SI_Toggle, SID_PluginBase + (int)i, reg.at(i).name(), reg.at(i).description()});
    return out;
}
inline bool isPluginToggle(int id) { return id >= SID_PluginBase && id < SID_PluginBase + 200; }
inline bool isAccountButton(int id) { return id >= SID_AccountBase && id < SID_AccountBase + 64; }

} // namespace ui
