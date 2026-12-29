// The application core: owns the Discord state, the two network threads, and implements ui::Host so the screens can
// ask for things. No Wii U APIs in here (the keyboard is injected), so the whole thing is driven by the host tests
// against a fake server.
//
//   gateway thread   keeps one websocket session alive (heartbeat, resume, reconnect) and applies events to State
//   REST thread      runs queued jobs one by one: sign in, load messages, send a message
//   UI thread        calls the Host methods (all quick: they queue work or read flags) and reads State under its mutex
#pragma once
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../auth/remote_auth.h"
#include "../auth/rsa_oaep.h"
#include "../auth/token_store.h"
#include "../auth/token_storage.h"
#include "../util/json_safe.h"
#include "../discord/api.h"
#include "../discord/state.h"
#include "../plugins/plugin.h"
#include "image_cache.h"
#include "settings.h"
#include "home_led.h"
#include "../ui/app_ui.h"
#include "../voice/sfx_player.h"
#include "../voice/voice_client.h"
#include "../util/thread.h"
#include "../util/shots.h"
#include "photo_capture.h"

namespace app {

class App : public ui::Host {
public:
    struct Config {
        std::string apiBase = "https://discord.com/api/v10";
        std::string gatewayUrl = "wss://gateway.discord.gg/?v=10&encoding=json&compress=zlib-stream";
        std::string remoteAuthUrl = "wss://remote-auth-gateway.discord.gg/?v=2";
        std::string dataDir = DCU_DATA_DIR;
        // Where the sealed login lives: sd:/diiscordu/ (auth/token_storage.h). Tests point these at a temp dir and a fake OTP.
        std::string tokenSdRoot = DCU_SD_ROOT;
        std::string tokenDir = DCU_TOKEN_DIR_NAME;
        auth::OtpReader otpReader;       // empty: the console's OTP through libmocha
        std::string screenshotDir = DCU_SD_ROOT "/wiiu/screenshots";   // the Aroma screenshot plugin's folder
        std::function<std::unique_ptr<video::ICamera>()> makeCamera;    // empty: the console's camera (tests inject one)
        bool updateCheck = true;     // false: no automatic check at start (tests; the setting can also turn it off)
        int imageStartDelayMs = 0;   // see ImageCache::Config::startDelayMs
    };

    explicit App(const Config& cfg);
    ~App() override;

    // Reads accounts.json (and token.txt), starts the threads, signs in with the saved account if there is one.
    void start();
    void stop();

    // The software keyboard, set by main() (on the console: ui::promptKeyboard).
    std::function<bool(const char16_t*, const std::string&, bool, std::string&)> promptFn;
    // Called when the SD-card log is switched on or off from the menu (the console build points it at DcuLogSetEnabled).
    std::function<void(bool)> onLogging;
    // The Home button LED, on or off (the console build points it at platform::homeLedSet). Called from the UI thread only.
    std::function<void(bool, int)> ledFn;   // on / off, and which hardware animation (0 steady, 1 pulse, 2 fast)
    std::function<void(const led::HwConfig&)> ledHwFn;   // which numbers the LED call gets (platform::homeLedConfigure)
    // The GPU side of pictures (the console build points these at platform/gpu_image's upload / release). Both are only
    // ever called from pumpImages(), i.e. from the thread that owns GX2.
    std::function<uint64_t(const uint8_t*, int, int)> imageUpload;
    std::function<void(uint64_t)> imageRelease;
    std::function<void(uint64_t, const uint8_t*, int, int)> imageUpdate;   // overwrite a texture of the same size (video frames)
    void pumpImages() { images_.pump(); sfxPump(); pumpVideo(); }   // once per frame, before drawing (also: sounds, delayed settings saves)

    // ---- ui::Host ----
    discord::State& state() override { return state_; }
    ui::ConnInfo conn() override;
    std::string loginStatus() override;
    bool loginBusy() override { return loginBusy_; }
    bool loginNeedsMfa() override { return needsMfa_; }
    void loginWithToken(const std::string& token) override;
    void loginWithPassword(const std::string& email, const std::string& password) override;
    void submitMfa(const std::string& code) override;
    void cancelLogin() override;
    void react(const std::string& channelId, const std::string& messageId, const discord::Emoji& e, bool add) override;
    void editMessage(const std::string& channelId, const std::string& messageId, const std::string& text) override;
    void deleteMessage(const std::string& channelId, const std::string& messageId) override;
    void sendTyping(const std::string& channelId) override;
    const plugins::Registry& pluginRegistry() override { return plugins_; }

    // ---- voice calls (see voice/voice_client.h). The control calls run on the REST thread, one after the other.
    voice::CallInfo callInfo() override;
    voice::IncomingCall incomingCall() override;
    void startCall(const std::string& channelId) override;
    void answerCall(bool accept) override;
    void endCall() override;
    void setCallMuted(bool muted) override;
    void setCallDeafened(bool deafened) override;
    bool cameraAvailable() override;
    bool cameraOn() override;
    void setCallCamera(bool on) override;
    std::string cameraStatus() override;
    int userVolume(const std::string& userId) override;
    bool userMuted(const std::string& userId) override;
    void setUserVolume(const std::string& userId, int percent) override;
    void setUserMuted(const std::string& userId, bool muted) override;
    bool streaming() override { return false; }
    void setStreaming(bool on) override;
    ui::Prefs prefs() override;
    void setPrefs(const ui::Prefs& p) override;
    void testSound(bool ringtone) override;
    void userActive() override;
    void ledPreview(const led::Pattern& p) override;
    void ledPreviewPreset(int preset) override;
    void ledShutdown();                                   // the LED off (call before exit)
    bool takeNotice(ui::Notice& out) override;
    std::vector<ui::CameraInfo> cameras() override;
    void watchCameras(const std::vector<std::string>& userIds) override;
    bool cameraView(const std::string& userId, ui::VideoView& out) override;
    bool selfCameraView(ui::VideoView& out) override;
    void watchStream(const std::string& streamerId) override;
    ui::StreamInfo streamInfo() override;
    bool streamView(ui::VideoView& out) override;
    ui::theme::Prefs themePrefs() override;
    void setThemePrefs(const ui::theme::Prefs& p) override;
    std::vector<std::string> backgroundFiles() override;
    uint64_t backgroundTexture(const std::string& file, int& w, int& h) override;
    void markChannelRead(const std::string& channelId) override;
    void markGuildRead(const std::string& guildId) override;
    bool presenceEnabled() override;
    void setPresenceEnabled(bool on) override;
    std::vector<std::string> recentEmoji() override;
    void useEmoji(const std::string& emoji) override;
    uint64_t image(const std::string& url) override { return images_.get(url); }
    bool imageFailed(const std::string& url) override { return images_.failed(url); }
    bool imageSize(const std::string& url, int& w, int& h) override { w = h = 0; return images_.get(url, &w, &h) != 0 && w > 0 && h > 0; }
    ui::QrInfo qr() override;
    void startQr() override;
    void cancelQr() override;
    bool logging() override { return logging_; }
    void setLogging(bool on) override;
    void logout() override;
    std::vector<ui::AccountInfo> accounts() override;
    std::vector<util::ShotInfo> screenshots() override;
    bool photoAvailable() override;
    void takePhoto() override;
    ui::PhotoInfo photo() override;
    void discardPhoto() override;
    void sendPicture(const std::string& channelId, const std::string& path, const std::string& caption, const std::string& replyToId) override;
    void switchAccount(int index) override;
    void addAccount() override;
    ui::PresenceInfo myPresence() override;
    void setMyPresence(const ui::PresenceInfo& p) override;
    void reconnect() override;
    void openChannel(const std::string& channelId) override;
    bool channelLoading(const std::string& channelId) override;
    void loadOlder(const std::string& channelId) override;
    void sendMessage(const std::string& channelId, const std::string& text, const std::string& replyToId) override;
    std::string takeError() override;
    ui::UpdateInfo updateInfo() override;
    ui::VoicePluginView voicePlugin() override;
    void voicePluginStart(ui::VoiceAction a) override;
    bool voicePluginBusy() override { return voiceBusy_; }
    void voicePluginCancel() override { voiceCancel_ = true; }
    bool takeVoiceMessage(ui::VoiceMessage& out) override;
    void checkForUpdates() override;
    std::string takeUpdateNotice() override;
    bool prompt(const char16_t* hint, const std::string& initial, bool password, std::string& out) override;

private:
    static void gatewayMain(void* self);
    static void restMain(void* self);
    void gatewayLoop();
    void restLoop();

    void post(std::function<void()> job);
    void beginSession(const std::string& token);
    void finishLogin(const std::string& token, const std::string& name);
    void handleFatalClose(int code);
    void setConn(ui::ConnInfo::Kind kind, const std::string& detail);
    void setLoginStatus(const std::string& s);
    void pushError(const std::string& s);
    static void updateMain(void* self);
    void updateLoop();
    void startUpdateCheck(bool atStart);   // no-op while one is running
    void saveAccounts();
    void saveSettings();
    void validateAndFinish(const std::string& token);
    void prepareQrKey();
    void logQrKeySelfTest();
    void exchangeQrTicket(const std::string& ticket);
    void setQr(ui::QrInfo::Kind kind, const std::string& error = "");

    Config cfg_;
    plugins::Registry plugins_;    // Settings > Plugins (declared first: state_ and api_ point at it)
    discord::State state_;
    ImageCache images_;
    discord::Api api_;             // REST thread only
    auth::Accounts accounts_;      // guarded by accMu_
    std::unique_ptr<auth::TokenStorage> storage_;   // guarded by accMu_
    bool sessionOnlyShown_ = false;                 // guarded by accMu_: the "not saved" notice appears once per run
    void saveAccountsLocked();
    bool allowPlaintextNow();
    std::mutex accMu_;

    util::Thread gatewayThread_, restThread_;
    // the camera photo
    util::Thread photoThread_;
    // the update check (GitHub's releases list; only tells the user, never downloads)
    util::Thread updateThread_;
    // Settings > Voice in Games (util/voice_plugin.h)
    static void voiceMain(void* self);
    void voiceRun();
    void voiceRefresh();                 // reads the SD card (and keeps the result for the UI)
    void voiceStartupCheck();
    util::Thread voiceThread_;
    std::atomic<bool> voiceBusy_{false}, voiceCancel_{false};
    ui::VoiceAction voiceAction_ = ui::VoiceAction::Disable;
    ui::VoicePluginView voiceView_;      // uiMu_
    ui::VoiceMessage voiceMessage_;      // uiMu_
    bool voiceHasMessage_ = false;       // uiMu_
    std::atomic<bool> updateBusy_{false};
    bool updateAtStart_ = false;          // the running check is the automatic one (it may raise the one-time notice)
    ui::UpdateInfo updateInfo_;           // uiMu_
    std::string updateNotice_;            // uiMu_: waiting to be shown once
    std::mutex photoMu_;
    ui::PhotoInfo photo_;
    std::atomic<bool> photoCancel_{false};
    int photoSeq_ = 0;
    static void photoMain(void* self);
    bool pictureAllowed(const std::string& path);
    std::atomic<bool> stop_{false};
    std::atomic<bool> cancel_{false};

    // REST job queue
    std::mutex jobMu_;
    std::deque<std::function<void()>> jobs_;

    // session handed to the gateway thread
    std::mutex sessionMu_;
    std::string sessionToken_;
    std::atomic<int> sessionGen_{0};

    // voice
    void initVoice();                                     // REST thread (and the first call): builds the client once
    plugins::OutgoingContext outgoingContext(const std::string& channelId, bool isReply);
    void applyPlugins();                                  // Settings > Plugins: tell the API and the chat state
    void applyVoicePrefs();                               // mic / output volume, echo cancel, everybody's volume: after a join and whenever they change
    void maybeNotify(const discord::Change& c);           // gateway thread: a banner and a sound for a message that is for us
    void sfxPump();                                       // UI thread, once per frame
    void pumpVideo();                                     // UI thread, once per frame: new pictures into their textures, stream bookkeeping
    void initStream();                                    // REST thread: builds the stream connection once
    void uploadVideo(const std::string& key, const video::Picture& p);
    void tryStartStream();                                // gateway thread: STREAM_CREATE and STREAM_SERVER_UPDATE are both in
    bool videoPref();
    void markSettingsDirty() { settingsDirtyFrames_ = 90; }   // saved a moment later, so dragging a slider does not write the card every frame
    void handleVoiceDispatch(const std::string& ev, djson::View d);
    std::mutex gwOutMu_;
    std::vector<std::string> gwOut_;                      // frames for the main gateway from other threads (op 4); the gateway thread sends them
    std::mutex callMu_;
    voice::IncomingCall incoming_;
    std::string voiceSelfId_;
    std::unique_ptr<voice::AudioDevice> audio_;
    std::unique_ptr<voice::VoiceClient> voice_;
    std::unique_ptr<voice::VoiceClient> stream_;          // the Go Live connection (receive only), REST thread creates it
    struct StreamWatch {
        ui::StreamInfo::State state = ui::StreamInfo::None;
        std::string key, streamerId, rtcServerId, rtcChannelId, token, endpoint, error;
        int64_t startedMs = 0;
        bool connectStarted = false;
    };
    StreamWatch sw_;                                      // swMu_
    std::mutex swMu_;
    struct VideoTex { unsigned long long tex = 0; int w = 0, h = 0; int64_t lastMs = 0; };
    std::map<std::string, VideoTex> videoTex_;            // UI thread only: "cam:<user id>" and "stream"
    std::vector<std::string> watchedCams_;                // UI thread only
    std::unique_ptr<sfx::Player> sfx_;                    // UI thread only (see sfxPump)
    HomeLed homeLed_;                                     // UI thread only (see sfxPump)
    bool ledSinkSet_ = false;
    std::atomic<int> ledNotifies_{0};                     // gateway thread -> UI thread: message lights waiting
    std::atomic<int> dingRequests_{0};                    // gateway thread -> UI thread: notification sounds waiting to play
    int callGuardFrames_ = 0;                             // UI thread: after starting / answering a call the speakers belong to the call
    std::atomic<int> settingsDirtyFrames_{0};
    void sendAcks(const std::vector<discord::State::AckItem>& items);   // tells Discord (REST thread), when the setting allows
    void ackSoon(const std::string& channelId);                         // a message arrived in the channel being read: ack it in a moment
    std::mutex ackMu_;
    std::map<std::string, long long> ackDue_;                           // channel id -> when (ms)

    // what the UI shows
    std::mutex uiMu_;
    ui::ConnInfo conn_;
    std::string loginStatus_;
    std::string error_;
    std::set<std::string> loading_;
    std::deque<ui::Notice> notices_;     // uiMu_
    std::string mfaTicket_;
    ui::QrInfo qr_;
    auth::RsaKey qrKey_;                 // written by the REST thread, then qrKeyReady_ is set; read by the gateway thread
    std::atomic<bool> qrWanted_{false};
    std::atomic<int> qrExpired_{0};   // codes that ran out unscanned since the user last asked for one
    std::atomic<bool> qrKeyReady_{false};
    std::atomic<bool> qrTicketBusy_{false};   // a ticket is being exchanged for the token: no second QR session meanwhile
    std::atomic<bool> logging_{true};
    std::mutex setMu_;                  // settings_
    Settings settings_;
    std::map<std::string, long long> lastTypingSent_;   // UI thread only
    std::atomic<bool> loginBusy_{false};
    std::atomic<bool> needsMfa_{false};
    bool started_ = false;
};

} // namespace app
