// DiiscordU's screens and input handling: sign-in, connecting, and the main view.
//
//   GamePad  a desktop-style Discord: server rail, channel list (voice channels with who is in them), the open channel's messages
//            and composer, the voice panel and your own panel at the bottom left. Settings and the volume mixer open over it.
//   TV       three modes: the open channel's messages, the call (who is in it, who is speaking), and a stream stage.
//            Calls and message banners appear on the GamePad.
//
// AppUi talks to the rest of the app only through Host, so the host tests drive it with a fake and render screenshots.
#pragma once
#include "../util/led_pattern.h"
#include <map>
#include <set>
#include <string>

#include "../plugins/plugin.h"
#include <unordered_map>
#include <vector>

#include "../discord/state.h"
#include "../voice/call_info.h"
#include "layout.h"
#include "settings_model.h"
#include "../util/shots.h"
#include "theme.h"
#include "../auth/qr_code.h"
#include "../platform/input.h"

struct ImDrawList; // used by pointer only here; app_ui.cpp includes ImGui itself

namespace ui {

// Where a picture / reaction chip landed on screen in the LAST drawn frame, so touch (one frame later) can hit-test it
// without redoing the embed/attachment layout maths a second time.
struct PicHit { float x0, y0, x1, y1; std::string messageId; int pictureIndex; std::string thumb; };   // thumb: the picture as the chat drew it (shown while the big one loads)
struct ReactHit { float x0, y0, x1, y1; std::string messageId; int reactionIndex; }; // reactionIndex -1 = the "add" chip

static const int kPickAccent = -1, kPickAccent2 = -2;   // what the colour picker edits besides a theme::Role

struct ConnInfo {
    enum Kind { SignedOut, Connecting, Online, Reconnecting, Failed } kind = SignedOut;
    std::string detail; // "Connecting to Discord", "Reconnecting in 4 s", an error...
};

// State of a QR sign-in, for the QR screen.
struct QrInfo {
    enum Kind { Idle, Preparing, Showing, Scanned, Finishing, Failed } kind = Idle;
    std::string url;    // what the QR code encodes (Showing, Scanned)
    std::string user;   // who scanned it (Scanned)
    std::string error;  // Failed
};

// A message worth a banner on the GamePad (a DM, a mention or a reply): who wrote it, where, and what it says.
struct Notice {
    std::string title;      // "Ann" for a DM, "#general  -  Wii U Hub" for a server channel
    std::string body;       // the message, shortened
    std::string channelId;  // opened when the banner is accepted
    discord::User user;     // the author (for the picture)
};

// What Settings changes. All of it is remembered between runs.
struct Prefs {
    bool notifyMessages = true, soundNotification = true, soundRingtone = true;
    int soundVolume = 80;       // 0..100
    int micVolume = 100;        // percent, 0..300
    int outputVolume = 100;     // percent, 0..300
    bool echoCancel = true;
    bool receiveVideo = true;
    bool badNetwork = false;
    std::map<std::string, bool> plugins;   // plugin id -> on
    bool allowPlaintextToken = false;   // keep the login as plain text when the console key cannot be read (default: RAM only)
    bool ledMessage = true;
    int ledMessagePreset = 0;        // led::Preset
    bool ledCall = true;
    int ledCallPreset = 3;
    led::HwConfig ledHw;
    led::Pattern ledCustom;
    bool checkUpdates = true;        // ask GitHub about a newer release at start
    bool markReadOnDiscord = true;   // reading a channel / "mark as read" is also told to Discord
};

// Is there a newer release on GitHub? Only ever told to the user: the app downloads and installs nothing.
struct UpdateInfo {
    enum State { Idle = 0, Checking, UpToDate, Available, Failed };
    int state = Idle;
    std::string latest;    // Available: the release's tag, "v1.0.1"
    std::string url;       // Available: its page on github.com
    std::string error;     // Failed: why
};

// Video that is being watched: the GPU texture to draw (valid until the next call that returns a different one) and how old its picture is.
struct VideoView {
    unsigned long long tex = 0;
    int w = 0, h = 0;
    int ageMs = 0;            // since the last picture arrived
};
struct CameraInfo {           // somebody in the call whose camera is on
    std::string userId;
    bool watching = false;
    std::string status;       // "" or why there is no picture
    int w = 0, h = 0;
};
struct StreamInfo {           // the Go Live stream being watched (only one at a time: the console has one decoder to spare)
    enum State { None, Starting, Watching, Failed } state = None;
    std::string streamerId, error;
    int w = 0, h = 0;
};

enum class PhotoState { Idle, Working, Ready, Failed };
struct PhotoInfo { PhotoState state = PhotoState::Idle; std::string path; std::string error; };   // the camera photo: a JPEG file on the card
struct AccountInfo { std::string name; bool current = false; };
// Your own status as the profile fly-out shows it. status: 0 Online, 1 Invisible, 2 Do Not Disturb (discord::MyStatus).
struct PresenceInfo { int status = 0; std::string text; };

// Settings > Voice in Games: what is on the SD card, and what was done.
struct VoicePluginView {
    bool installed = false, enabled = false, bridgePresent = false, needsRestart = false;
    std::string bridgeTag, othersOn;
};
struct VoiceMessage { std::string title, text; bool error = false; };
enum class VoiceAction { Enable, Disable, UpdateBridge };

class Host {
public:
    virtual ~Host() {}
    virtual discord::State& state() = 0;
    virtual ConnInfo conn() = 0;

    virtual std::string loginStatus() = 0;   // progress or error text for the sign-in screen ("" = none)
    virtual bool loginBusy() = 0;
    virtual bool loginNeedsMfa() = 0;
    virtual void loginWithToken(const std::string& token) = 0;
    virtual void loginWithPassword(const std::string& email, const std::string& password) = 0;
    virtual void submitMfa(const std::string& code) = 0;
    virtual void cancelLogin() = 0;
    virtual QrInfo qr() = 0;
    virtual void startQr() = 0;        // begin a QR sign-in (needs no captcha, unlike email and password)
    virtual void cancelQr() = 0;
    virtual bool logging() = 0;        // is the SD-card log on
    virtual void setLogging(bool on) = 0;
    virtual void logout() = 0;
    // Saved accounts (Settings > My Account). switchAccount(i) signs in with account i without logging anybody out; -1 = the
    // first one (the way back from "Add account"). addAccount() leaves the current session, keeping every saved account, and shows
    // the sign-in screen: a new login is added to the list.
    virtual std::vector<AccountInfo> accounts() { return {}; }
    virtual void switchAccount(int /*index*/) {}
    virtual void addAccount() {}
    // Attaching a picture: a screenshot from the Aroma screenshot plugin's folder, or a photo from the GamePad's camera.
    // screenshots(): newest first, JPEG / PNG up to 8 MB. takePhoto() works in the background (photo() says how far it is: the
    // JPEG is a file whose "file:" url image() can show). sendPicture() sends that file (and, for a photo, deletes it after).
    virtual std::vector<util::ShotInfo> screenshots() { return {}; }
    virtual bool photoAvailable() { return false; }
    virtual void takePhoto() {}
    virtual PhotoInfo photo() { return PhotoInfo(); }
    virtual void discardPhoto() {}
    virtual void sendPicture(const std::string& /*channelId*/, const std::string& /*path*/, const std::string& /*caption*/, const std::string& /*replyToId*/) {}
    // The profile fly-out: your status and the custom line under your name. Quick: saved, then sent to Discord.
    virtual PresenceInfo myPresence() { return PresenceInfo(); }
    virtual void setMyPresence(const PresenceInfo& /*p*/) {}
    virtual void reconnect() = 0;
    virtual VoicePluginView voicePlugin() { return VoicePluginView(); }
    virtual void voicePluginStart(VoiceAction /*a*/) {}                    // may run in the background
    virtual bool voicePluginBusy() { return false; }
    virtual void voicePluginCancel() {}
    virtual bool takeVoiceMessage(VoiceMessage& /*out*/) { return false; } // the outcome, once

    virtual void openChannel(const std::string& channelId) = 0;   // loads its messages if they are not there yet
    virtual bool channelLoading(const std::string& channelId) = 0;
    virtual void loadOlder(const std::string& channelId) = 0;
    virtual void sendMessage(const std::string& channelId, const std::string& text, const std::string& replyToId) = 0;
    virtual std::string takeError() = 0;                          // the last failure worth a toast ("" = none)

    // Reactions, editing, deleting, typing. All quick: the work happens on the REST thread. A reaction is shown at once and
    // taken back (with a message for the user) if the server refuses it.
    virtual void react(const std::string& channelId, const std::string& messageId, const discord::Emoji& e, bool add) = 0;
    virtual void editMessage(const std::string& channelId, const std::string& messageId, const std::string& text) = 0;
    virtual void deleteMessage(const std::string& channelId, const std::string& messageId) = 0;
    virtual void sendTyping(const std::string& channelId) = 0;    // "is typing...": at most once every few seconds per channel
    // "Playing DiiscordU, on Nintendo Wii U" on the user's profile.
    // ---- voice calls (defaults: no calls, so a Host without voice still works)
    virtual voice::CallInfo callInfo() { return voice::CallInfo(); }
    virtual voice::IncomingCall incomingCall() { return voice::IncomingCall(); }
    virtual void startCall(const std::string& /*channelId*/) {}
    virtual void answerCall(bool /*accept*/) {}              // the incoming call: join it, or stop its ringing
    virtual void endCall() {}
    virtual void setCallMuted(bool /*muted*/) {}
    virtual void setCallDeafened(bool /*deafened*/) {}
    // The GamePad's camera, sent into the call (needs a build with the x264 encoder: cameraAvailable() says so).
    virtual bool cameraAvailable() { return false; }
    virtual bool cameraOn() { return false; }
    virtual void setCallCamera(bool /*on*/) {}
    virtual std::string cameraStatus() { return std::string(); }   // "" or why the camera is not sending
    virtual bool selfCameraView(VideoView& /*out*/) { return false; }   // our own tile: what our camera sees (mirrored), while it is on
    // Per-person volume for the mixer (percent 0..200, 100 = as sent) and a local mute; remembered between calls.
    virtual int userVolume(const std::string& /*userId*/) { return 100; }
    virtual bool userMuted(const std::string& /*userId*/) { return false; }
    virtual void setUserVolume(const std::string& /*userId*/, int /*percent*/) {}
    virtual void setUserMuted(const std::string& /*userId*/, bool /*muted*/) {}
    // Going live (screen share). Not possible yet: the UI shows the button and says so.
    virtual bool streaming() { return false; }
    virtual void setStreaming(bool /*on*/) {}
    // Settings, notifications and sounds.
    virtual Prefs prefs() { return Prefs(); }
    // The plugins (Settings > Plugins lists them). Default: none.
    virtual const plugins::Registry& pluginRegistry() { static plugins::Registry none; return none; }
    virtual void setPrefs(const Prefs& /*p*/) {}
    virtual void testSound(bool /*ringtone*/) {}
    virtual UpdateInfo updateInfo() { return UpdateInfo(); }
    virtual void checkForUpdates() {}                                   // starts a check in the background (Settings > Advanced)
    virtual std::string takeUpdateNotice() { return std::string(); }    // "" or the one-time "an update is available" line for a toast
    // Home button LED: the user pressed or touched something (a message light may go out); the editor plays a pattern for a few seconds.
    virtual void userActive() {}
    virtual void ledPreview(const led::Pattern& /*p*/) {}
    virtual void ledPreviewPreset(int /*preset*/) {}
    virtual bool takeNotice(Notice& /*out*/) { return false; }   // the next message banner to show, if any
    // Video in calls. Cameras: any number up to maxCameras() at once. Streams: one.
    virtual std::vector<CameraInfo> cameras() { return {}; }
    virtual void watchCameras(const std::vector<std::string>& /*userIds*/) {}      // the whole set, every time
    virtual bool cameraView(const std::string& /*userId*/, VideoView& /*out*/) { return false; }
    virtual int maxCameras() { return 3; }
    virtual void watchStream(const std::string& /*streamerId*/) {}                 // "" = stop watching
    virtual StreamInfo streamInfo() { return StreamInfo(); }
    virtual bool streamView(VideoView& /*out*/) { return false; }

    // Appearance (Settings > Appearance): the saved look, the pictures that can be a background (file names in
    // sd:/wiiu/apps/DiiscordU/backgrounds/), and the texture of one (0 while it loads; w / h set when it is there).
    virtual theme::Prefs themePrefs() { return theme::Prefs(); }
    virtual void setThemePrefs(const theme::Prefs& /*p*/) {}
    virtual std::vector<std::string> backgroundFiles() { return {}; }
    virtual uint64_t backgroundTexture(const std::string& /*file*/, int& w, int& h) { w = h = 0; return 0; }
    // Unread: "mark as read" for one channel, or for a whole server (guildId "" = all direct messages). Local at once, then Discord.
    virtual void markChannelRead(const std::string& /*channelId*/) {}
    virtual void markGuildRead(const std::string& /*guildId*/) {}

    virtual bool presenceEnabled() = 0;
    virtual void setPresenceEnabled(bool on) = 0;
    // Emoji used lately (most recent first) for the picker's first tab.
    virtual std::vector<std::string> recentEmoji() = 0;
    virtual void useEmoji(const std::string& emoji) = 0;

    // Pictures. A GPU texture handle for the picture at `url`, or 0 while it is still loading (that call also queues the
    // download). `imageFailed`: it could not be loaded (the screen then says so instead of spinning forever).
    virtual uint64_t image(const std::string& url) = 0;
    virtual bool imageFailed(const std::string& url) = 0;
    // Pixel size of a picture that is ready (so it can be drawn without stretching). false = unknown.
    virtual bool imageSize(const std::string& url, int& w, int& h) { (void)url; (void)w; (void)h; return false; }

    // The software keyboard. Blocks (it runs its own frames). false = cancelled.
    virtual bool prompt(const char16_t* hint, const std::string& initial, bool password, std::string& out) = 0;
};

class AppUi {
public:
    explicit AppUi(Host& host);
    ~AppUi();
    AppUi(const AppUi&) = delete;
    AppUi& operator=(const AppUi&) = delete;

    // Once per loop iteration, before drawing. `in` is merged controller input (platform/input.h).
    void update(const input::State& in, float dt);
    // Inside the ImGui frame of each display.
    void drawTv();
    void drawDrc();

    // For tests / screenshots.
    enum class Pane { Rail, Channels, Messages };          // what the GamePad's D-pad is moving through
    enum class TvMode { Messages, Call, Stream };          // what the TV shows
    enum class Overlay { None, ActionSheet, EmojiPicker, ImageViewer, SendPreview };
    Pane pane() const { return pane_; }
    TvMode tvMode() const { return tvMode_; }
    const std::string& openChannel() const { return openChannelId_; }
    int railIndex() const { return rail_; }
    bool settingsOpen() const { return settingsOpen_; }
    int settingsPage() const { return settingsPage_; }
    bool mixerOpen() const { return mixerOpen_; }
    bool profileOpen() const { return profileOpen_; }
    bool attachOpen() const { return attachMode_ != AttachMode::None; }
    int attachModeIndex() const { return (int)attachMode_; }
    int profileSel() const { return profileSel_; }
    bool watchOpen() const { return watchOpen_; }
    bool callViewOpen() const { return callViewOpen_; }
    const std::string& callFocus() const { return callFocus_; }
    bool colorPickerOpen() const { return colorOpen_; }
    bool ledEditorOpen() const { return ledEditOpen_; }
    std::vector<SettingsItem> settingsItemsForTest() { return settingsItemsNow(); }
    void activateButtonForTest(int id) { activateButton(id); }
    const led::Pattern& ledDraft() const { return ledDraft_; }
    const theme::Prefs& themeNow() const { return theme_; }
    bool noticeShown() const { return noticeKind_ != 0; }
    float messageScroll() const { return scroll_; }
    Overlay overlay() const { return overlay_; }
    const std::string& selectedMessageId() const { return selectedMsgId_; }
    const std::string& replyToId() const { return replyToId_; }
    int viewerIndex() const { return viewerIndex_; }
    int viewerCount() const { return (int)viewerUrls_.size(); }

private:
    struct Row { int kind = 0; size_t idx = 0; bool grouped = false; float y = 0, h = 0; std::string label; }; // kind 0 message, 1 date

    // One display's view of the open channel's messages: where the list sits on that screen and the layout measured for that width.
    // The TV and the GamePad have different widths, so each keeps its own cache (one shared cache would be redone twice a frame).
    struct MsgView {
        float x0 = 0, x1 = 0, y0 = 0, y1 = 0;      // the list's box
        float avX = 0, textX = 0, textW = 0;       // avatar centre, text column
        float cy0 = 0, cy1 = 0;                    // the composer (GamePad)
        bool cards = false;                        // TV: every message in its own card
        std::vector<Row> rows;
        std::string channel, lastId;
        float width = 0, total = 0, viewH = 0;
        size_t count = 0;
        unsigned hash = 0;
    };

    // What a touch hits, recorded while the GamePad is drawn (so touch, one frame later, needs no second layout pass).
    enum HitKind { HitNone = 0, HitRail, HitChannel, HitSettings, HitMic, HitDeaf, HitLeave, HitGoLive, HitMixer, HitTvMode, HitCall,
                   HitQuick, HitComposer, HitAttach, HitEmoji, HitSend, HitNoticeYes, HitNoticeNo, HitSettingsPage, HitToggle, HitSlider,
                   HitButton, HitMuteUser, HitClose, HitHome, HitBack, HitNoticeBody, HitWatch, HitWatchCard, HitWatchStream, HitCamera,
                   HitMarkRead, HitJump, HitNewest, HitCallView, HitCallTile, HitCallBack, HitCallMode, HitAppRow, HitPreset, HitSegment, HitSwatch, HitPickDone, HitPickHex, HitPickReset, HitPickAuto, HitProfile, HitProfileRow, HitAttachBack, HitAttachRow, HitAttachShot, HitAttachSend,
                   HitLedRow, HitLedToggle, HitLedAdj, HitLedAdd, HitLedDel, HitLedDone, HitVoiceYes, HitVoiceNo };
    struct Hit { float x0, y0, x1, y1; int kind; int a; std::string s; float sx0, sx1; };
    void hit(float x0, float y0, float x1, float y1, int kind, int a = 0, const std::string& s = std::string(), float sx0 = 0, float sx1 = 0) {
        hits_.push_back({x0, y0, x1, y1, kind, a, s, sx0, sx1});
    }
    const Hit* hitAt(float x, float y) const;
    void onDesktopTap(float x, float y);
    void onHit(const Hit& h);

    // sign-in
    void updateLogin(const input::State& in);
    void drawLogin(bool drc);
    void drawRiskWarning();   // shown before the sign-in screen until X is pressed
    void drawQr(bool drc);
    // main
    void updateMain(const input::State& in, float dt);
    void updateSettings(const input::State& in, float dt);
    // the popup of Settings > Voice in Games
    enum class VoiceCard { None, ConfirmEnable, ConfirmUpdate, Help, Busy, Result };
    bool updateVoiceCard(const input::State& in);   // true while the card is up: it takes all input
    void drawVoiceCard();
    void voiceCardAnswer(bool yes);
    std::vector<SettingsItem> voiceItems();
    VoiceCard voiceCard_ = VoiceCard::None;
    VoiceMessage voiceMessage_;
    std::string voiceLabels_[3], voiceHints_[3];
    void updateMixer(const input::State& in, float dt);
    bool updateNotice(const input::State& in, float dt);   // true: the banner used up this frame's buttons / touch
    void applySlider(int id, const std::string& user, float fraction);
    void updateTouch(const input::State& in, float dt, bool lists);   // press / drag / release against the recorded hits and lists
    bool toggleValue(int id);
    void flipToggle(int id);
    int sliderValue(int id);                    // the setting's own unit: percent
    int sliderMax(int id) const;
    void stepSlider(int id, int dir);           // D-pad left / right
    void activateButton(int id);
    void focusChannel(const std::string& channelId);   // makes the rail / sidebar show where this channel is
    void updateSliderTouch(const input::State& in);
    void drawConnecting(bool drc);
    void drawToast();
    // GamePad (desktop.cpp)
    void drawDesktop();
    void drawRail();
    void drawSidebar();
    void drawChatHeader();
    void drawVoicePanel();
    void drawUserPanel();
    void drawQuickReplies();
    void drawComposer();
    void drawNotice();
    void drawSettings();
    void drawMixer();
    void drawWatch();
    // ---- attaching a picture: screenshot folder or camera (attach_ui.cpp)
    enum class AttachMode { None, Menu, Shots, Camera, Preview };
    void openAttach();
    void closeAttach();
    void drawAttach();
    void updateAttach(const input::State& in, float dt);
    void attachActivateMenu(int row);
    void attachPick(int index);
    void attachStartCamera();
    void attachSend();
    void attachCaptionEdit();
    static std::string pictureUrl(const std::string& path);   // "file:<path>": the picture cache reads it from the SD card
    // ---- the profile fly-out: status + custom line (profile_ui.cpp)
    void openProfile();
    void closeProfile();
    void drawProfile();
    void updateProfile(const input::State& in, float dt);
    void activateProfileRow(int row);           // 0..2 a status, 3 edit the custom line, 4 clear it
    void applyStatus(int status);
    void editStatusText();
    static const char* statusLabel(int status);
    // The settings rows right now, including one button per saved account (acct_ / acctLabels_ are refreshed by this call).
    std::vector<SettingsItem> settingsItemsNow();
    // ---- unread: badges, "NEW" divider, jump to the first unread message, mark as read (desktop_ui.cpp / app_ui.cpp)
    void markReadHere();                       // L: the open server (or the DMs) is read
    void jumpToUnread();                       // R: the first unread message of the open channel (or the first unread channel)
    void updateJump();                         // per frame: finishes a jump once the messages it needs have arrived
    int unreadScopeCount();                    // unread channels in the open server / DMs
    // ---- the call on the GamePad (call_ui.cpp)
    struct CallTile { std::string key; std::string userId; bool stream = false; };
    std::vector<CallTile> callTiles() const;
    void openCallView();
    void closeCallView();
    void focusTile(const std::string& key);    // "" = back to the grid
    void drawCallView();
    void updateCallView(const input::State& in, float dt);
    void drawCallTile(float x0, float y0, float x1, float y1, const CallTile& t, bool big, bool selected);
    // ---- appearance (theme_ui.cpp)
    void applyTheme();                         // per frame: the Host's saved look into dsn, and the background texture
    void saveTheme();                          // theme_ -> the Host, and straight into dsn
    void drawAppearance(float cx0, float cx1, float top, float bottom);
    void updateAppearance(const input::State& in, float dt);
    void activateAppRow(int row, int dir);     // A (dir 0) or left / right (-1 / +1) on a row
    int appearanceRowCount() const;
    void openColorPicker(int target);               // theme::Role, or kPickAccent / kPickAccent2
    void drawColorPicker();
    void updateColorPicker(const input::State& in, float dt);
    void colorApply();
    void updateWatch(const input::State& in, float dt);
    void refreshVideo();                                   // once per frame per display: who has a camera on, who streams, what we watch
    const CameraInfo* cameraOf(const std::string& userId) const;
    bool isStreamer(const std::string& userId) const;
    void toggleCamera(const std::string& userId);
    void toggleStream(const std::string& streamerId);
    // The picture in `view` fitted into the box, black around it; false = nothing to show yet.
    bool drawVideoFit(ImDrawList* d, const VideoView& view, float x0, float y0, float x1, float y1, float rounding);
    // TV (tv_ui.cpp)
    void drawTvMessages();
    void drawTvCall();
    void drawTvStream();
    void drawMessageList(bool interactive);                // the message rows of the current MsgView (both displays)
    void drawParticipantCard(float x0, float y0, float x1, float y1, const voice::Participant& p, const voice::CallInfo& ci, bool live, bool compact);
    void cycleTvMode();
    // overlays
    void drawActionSheet();
    void drawSendPreview();
    void finishCompose(const std::string& text);   // sends, or opens the preview first when the plugin is on and there is formatting
    void drawEmojiPicker();
    void drawImageViewer();
    void openActionSheet(const std::string& messageId);
    void openEmojiPicker(const std::string& reactToMessageId); // "" = picking for the composer, not a reaction
    void pickEmoji(const discord::Emoji& e);
    std::vector<discord::Emoji> pickerTab(int index, const char** label) const; // "Recent" / a category / "This server"
    int pickerTabCount() const;
    std::vector<int> pickerExtraTabs() const;   // 0 This server, 1 All servers (fake emoji), 2 Stickers (fake stickers)
    void openViewerFor(const std::string& messageId, int which); // which = index of the picture within that message
    void collectViewerImages(const std::string& channelId);      // fills viewerUrls_ from every loaded message, newest last
    void startReply(const std::string& messageId);
    void startEdit(const std::string& messageId);
    void confirmDeleteOrAsk(const std::string& messageId);
    void quickReact(const std::string& messageId);               // the double-tap / L shortcut: toggles a heart
    void moveMessageCursor(int dir);                             // -1 older, +1 newer; also used by touch tap-to-select
    void scrollToMessage(const std::string& messageId);          // if it is off-screen
    // Hit-testing a point against the laid-out rows of the GamePad's list (filled by layoutMessages): the message id, or "".
    std::string messageAt(float x, float y, bool* onPicture = nullptr, int* pictureIndex = nullptr, bool* onReaction = nullptr, int* reactionIndex = nullptr) const;
    void updateOverlay(const input::State& in, float dt);  // buttons AND touch, while any overlay is open
    void crumb(const std::string& what);   // a log line for the first few main-screen frames (see app_ui.cpp)
    void crumbName(const char* what, const std::string& s);

    void layoutMessages(float width);
    float reactionsHeight(const discord::Message& m) const;
    // pictures
    void drawUserAvatar(ImDrawList* d, float cx, float cy, float r, const discord::User& u);
    void drawGuildIcon(ImDrawList* d, float cx, float cy, float r, const discord::Guild& g, bool selected);
    // A picture from `url` in a rounded box, or its placeholder (a spinner while loading, a note when it failed).
    void drawPicture(ImDrawList* d, float x, float y, float w, float h, const std::string& url, float rounding, const std::string& label);
    void drawEmbed(ImDrawList* d, const discord::Embed& e, float x, float y, const std::string& messageId, int picIdx, bool recordHit);
    void drawReactions(ImDrawList* d, const discord::Message& m, float x, float y, float width, bool selected);
    void drawReplyBar(ImDrawList* d, float x0, float y0, float x1, float y1);
    // The bottom of the visible message list, pulled up to make room for the reply/edit bar while one is shown.
    float messagesBottom() const;
    void replyBarRect(float& y0, float& y1) const;
    void clampScroll();
    void selectRail(int index);
    void openSelectedChannel();         // text channel: opens it; voice channel: joins it
    void openChannelById(const std::string& id);
    void compose();
    void sendQuick(int index);
    void moveChannelSelection(int dir);
    std::vector<discord::ChannelRow> currentRows() const; // caller holds the state lock
    int nav(const input::State& in, uint32_t bit, float dt, int slot);
    void updateMessagesTouch(const input::State& in, float dt);
    void handleMessagesTap(float x, float y);
    // The action sheet's rows depend on the message (own vs. not, has a picture or not): both the input handler and the
    // drawing code ask this, so they always agree on what row N means.
    int actionSheetRowCount() const;
    struct ActionRow { enum Kind { Reply, React, Edit, Delete, ViewPicture } kind; const char* label; };
    ActionRow actionSheetRow(int index) const;
    int actionSheetRowAt(float y) const;      // -1 = outside every row (closes the sheet)
    void activateActionRow(int index);
    void emojiPickerHitTest(float x, float y, int& tab, int& cell) const; // -1/-1 = neither (closes the picker)

    Host& host_;
    // sign-in
    int loginSel_ = 0;
    bool riskAccepted_ = false;   // not saved: every start that needs a sign-in shows the warning again
    QrInfo::Kind lastQrKind_ = QrInfo::Idle;
    auth::QrCode qrCode_;
    std::string qrCodeUrl_;
    // main
    Pane pane_ = Pane::Rail;
    TvMode tvMode_ = TvMode::Messages;
    bool wasInCall_ = false;
    int rail_ = 0;           // 0 = direct messages, 1.. = servers
    int chan_ = 0;           // selected row index among the selectable (non-category) rows
    float sideScroll_ = 0.0f;
    std::string openChannelId_;
    // ---- voice calls (call_ui.cpp)
    bool updateCall(const input::State& in);     // true: this frame's input was used up by the call (L+R, answering a ringing call)
    std::string callChannelForButton_;           // the DM the header button would call
    // settings, mixer, banner
    bool settingsOpen_ = false;
    int settingsPage_ = 0, settingsSel_ = 0;
    float settingsScroll_ = 0.0f;
    std::vector<AccountInfo> acct_;           // the saved accounts, as of the last settingsItemsNow()
    std::vector<std::string> acctLabels_;
    AttachMode attachMode_ = AttachMode::None;
    int attachSel_ = 0, attachScroll_ = 0;
    std::vector<util::ShotInfo> attachShots_;
    std::string attachPath_, attachCaption_;
    bool attachIsPhoto_ = false;
    bool profileOpen_ = false;
    int profileSel_ = 0;
    bool mixerOpen_ = false;
    int mixerSel_ = 0;
    // theme
    theme::Prefs theme_, themeSeen_;
    bool themeLoaded_ = false;
    std::vector<std::string> bgFiles_;
    int appSel_ = 0;
    float appScroll_ = 0.0f;
    // Home LED: the custom animation editor (led_ui.cpp)
    bool ledEditOpen_ = false;
    led::Pattern ledDraft_;
    int ledSel_ = 0;
    std::vector<std::string> ledLabels_, ledHints_;   // the Home LED page's item texts (SettingsItem holds plain pointers)
    void openLedEditor();
    void drawLedEditor();
    void updateLedEditor(const input::State& in, float dt);
    void ledEdit(int op, int row, int arg);           // op: 0 select, 1 on/off, 2 +/- (arg in steps of kStepMs), 3 add, 4 delete, 5 done
    void ledCommit();                                  // saves the draft as the custom animation and plays it on the LED
    std::vector<SettingsItem> ledPageItems();
    std::string aboutLabel_, aboutHint_;               // the Advanced page's version row
    bool colorOpen_ = false;
    int colorTarget_ = 0, colorSel_ = 0;
    float pickH_ = 0, pickS_ = 0, pickV_ = 1;
    // unread
    std::map<std::string, std::string> unreadAnchor_;   // channel id -> the ack from before we opened it (the "NEW" divider sits after it)
    std::string jumpChannel_;                           // a jump that waits for older messages to load
    int jumpTries_ = 0, jumpWait_ = 0;
    size_t jumpCount_ = 0;
    // the GamePad's call view
    bool callViewOpen_ = false;
    std::string callFocus_;                             // tile key ("u:<id>" / "s:<id>") shown big; "" = the grid
    std::set<std::string> autoCams_;                    // cameras we started watching because the player focused them
    int callSel_ = 0;
    bool watchOpen_ = false;         // the GamePad's copy of the call: choose whose camera / which stream the TV shows
    int watchSel_ = 0;
    std::vector<CameraInfo> cams_;   // refreshVideo(): cameras that are on in the call
    std::vector<std::string> streamers_;   // ... people sharing their screen
    StreamInfo streamNow_;
    std::set<std::string> wantCams_; // the cameras the player chose to watch
    StreamInfo::State lastStreamState_ = StreamInfo::None;
    int noticeKind_ = 0;             // 0 none, 1 a message, 2 an incoming call
    Notice notice_;
    float noticeLeft_ = 0.0f;
    int sliderActive_ = -1;          // the slider a touch is dragging (HitSlider's `a`)
    float sliderX0_ = 0, sliderX1_ = 1;
    bool sideEnsure_ = true;         // scroll the sidebar so the selected channel is visible (after a button moved it)
    float sideDragLastY_ = 0;
    int warnArmId_ = 0;               // a plugin with a warning (Settings > Plugins): its toggle waits for a second press
    float warnArm_ = 0.0f;
    float logoutArm_ = 0.0f;         // Log Out needs a second tap within a few seconds
    std::string sliderUser_;
    std::string toast_;
    std::string infoToast_;           // the text of the neutral (update notice) toast; any other toast is shown as an error
    std::string updateLabel_, updateHint_;   // the Advanced page's update row (kept alive for the frame)
    float toastLeft_ = 0;
    std::vector<Hit> hits_;
    // message views + scroll
    MsgView viewDrc_, viewTv_;
    MsgView* mv_ = &viewDrc_;
    float scroll_ = 0;       // px above the newest message (0 = pinned to the bottom)
    bool olderRequested_ = false;
    std::unordered_map<std::string, std::string> emojiUrls_;   // emoji -> its Twemoji URL (built once, used every frame)
    std::string selectedMsgId_;     // the message cursor, in the Messages pane ("" = none / following the newest)
    // reply / edit
    std::string replyToId_, replyAuthor_, replySnippet_;
    std::string editingMsgId_;
    // overlays
    Overlay overlay_ = Overlay::None;
    std::string actionMsgId_;
    int actionSel_ = 0;
    bool actionConfirmDelete_ = false;
    std::string previewText_;                      // the message waiting in the send preview
    std::string pickerTargetMsgId_;   // "" = for the composer
    int pickerCat_ = 0, pickerSel_ = 0;
    std::vector<std::string> viewerUrls_;
    std::vector<std::pair<std::string, int>> viewerSource_; // (messageId, picture index) matching viewerUrls_, for context
    int viewerIndex_ = 0;
    float viewerZoom_ = 1.0f, viewerPanX_ = 0.0f, viewerPanY_ = 0.0f;
    float viewerTouchX_ = 0.0f, viewerTouchY_ = 0.0f;   // the last touch point while the viewer is open (pan, swipe)
    std::string viewerThumb_;                           // the chat's small copy of the picture that was opened
    int viewerThumbIndex_ = -1;
    bool viewerFitSize(float& w, float& h) const;       // the picture's size on screen at the current zoom
    void viewerClampPan();
    float viewerBoxW() const { return layout::W - 160.0f; }
    float viewerBoxH() const { return layout::H - 220.0f; }
    long long lastTypingSentMs_ = 0;
    bool suppressNextOverlayRelease_ = false; // see updateMessagesTouch's long-press branch
    float runTime_ = 0.0f;   // accumulated dt, for double-tap / long-press timing (no wall clock needed)
    // touch
    bool wasTouched_ = false;
    int touchRegion_ = 0;               // where the touch began: 1 messages, 2 sidebar list, 3 slider, 0 anywhere else
    float touchStartX_ = 0, touchStartY_ = 0, touchLastY_ = 0;
    bool touchDragging_ = false;
    float touchDragDx_ = 0.0f;          // for the swipe-to-reply visual offset
    bool touchSwipeArmed_ = false;
    std::string touchTargetId_;         // the message the touch started on
    float touchHoldTime_ = 0.0f;
    bool touchLongPressed_ = false;
    float lastTapTime_ = -1.0f;
    std::string lastTapMsgId_;          // for double-tap detection
    std::vector<PicHit> picHits_;
    std::vector<ReactHit> reactHits_;
    // d-pad repeat
    float holdTime_[4] = {0, 0, 0, 0};
    uint32_t prevHold_ = 0;
    int mainFrames_ = 0, crumbLines_ = 0;
    bool crumbs_ = false;
};

} // namespace ui
