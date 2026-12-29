#include "../util/version.h"
#include "../util/update_check.h"
#include "../util/voice_plugin.h"
#include "app.h"

#include <set>
#include <cstdio>

#include <algorithm>

#include <sys/stat.h>
#include <dirent.h>
#include <memory>

#include "../discord/gateway.h"
#include "../discord/presence.h"
#include "../util/log.h"
#include "../voice/voice_proto.h"
#include <ctime>
#include "../net/http.h"
#include "../net/net_time.h"
#include "../net/resolver.h"
#include "../net/udp.h"
#include "../net/ws_client.h"
#include <nlohmann/json.hpp>

#include "../util/json_safe.h"

namespace app {

namespace {

void makeDirs(const std::string& path) {
    for (size_t i = 1; i <= path.size(); i++) {
        if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0777);
    }
}

std::string fatalCloseText(int code) {
    switch (code) {
    case 4004: return "Discord refused the saved sign-in. Please sign in again.";
    case 4013: case 4014: return "Discord refused the connection (intents). Restart DiiscordU to try again.";
    default: return "Discord closed the connection (code " + std::to_string(code) + ")";
    }
}

} // namespace

static ImageCache::Config imageConfig(int startDelayMs) {
    ImageCache::Config c;
    c.startDelayMs = startDelayMs;
    return c;
}

App::App(const Config& cfg) : cfg_(cfg), images_(imageConfig(cfg.imageStartDelayMs)) {
    plugins::registerBuiltins(plugins_);
    api_.setPlugins(&plugins_);
    state_.setPlugins(&plugins_);
}

App::~App() { stop(); }

// ------------------------------------------------------------------------------------------------ ui state

void App::setConn(ui::ConnInfo::Kind kind, const std::string& detail) {
    static const char* names[] = {"signed out", "connecting", "online", "reconnecting", "failed"};
    dcu::logf("connection: %s %s", names[(int)kind], detail.c_str());
    std::lock_guard<std::mutex> l(uiMu_);
    conn_.kind = kind;
    conn_.detail = detail;
}

ui::ConnInfo App::conn() {
    std::lock_guard<std::mutex> l(uiMu_);
    return conn_;
}

void App::setLoginStatus(const std::string& s) {
    if (!s.empty()) dcu::logf("sign-in status: %s", s.c_str());
    std::lock_guard<std::mutex> l(uiMu_);
    loginStatus_ = s;
}

std::string App::loginStatus() {
    std::lock_guard<std::mutex> l(uiMu_);
    return loginStatus_;
}

void App::pushError(const std::string& s) {
    dcu::logf("error shown to the user: %s", s.c_str());
    std::lock_guard<std::mutex> l(uiMu_);
    error_ = s;
}

std::string App::takeError() {
    std::lock_guard<std::mutex> l(uiMu_);
    std::string e;
    e.swap(error_);
    return e;
}

// ------------------------------------------------------------------------------------------------ voice in games

static dcu::voiceplugin::Paths voicePaths() {
    return {"/vol/external01/wiiu/environments/aroma/plugins", "/vol/external01/wiiu/environments/aroma/modules",
            "/vol/external01/wiiu/apps/DiiscordU"};
}

void App::voiceRefresh() {
    const dcu::voiceplugin::State s = dcu::voiceplugin::read(voicePaths());
    std::lock_guard<std::mutex> l(uiMu_);
    voiceView_.installed = s.installed;
    voiceView_.enabled = s.enabled;
    voiceView_.bridgePresent = s.bridgePresent;
    voiceView_.bridgeTag = s.bridgeTag;
    voiceView_.othersOn = s.othersOn;
}

// Another AudioBridge plugin switched on since (by its own app) wins; an updated voice plugin is put in.
void App::voiceStartupCheck() {
    using dcu::voiceplugin::Startup;
    const Startup s = dcu::voiceplugin::checkAtStartup(voicePaths().plugins);
    voiceRefresh();
    if (s == Startup::Nothing) return;
    std::lock_guard<std::mutex> l(uiMu_);
    voiceView_.needsRestart = true;
    voiceMessage_.title = s == Startup::SwitchedOff ? "Voice in games turned off" : "Voice plugin updated";
    voiceMessage_.text = s == Startup::SwitchedOff ? "Another AudioBridge plugin is switched on. Turn the console off and on."
                                                   : "Turn the console off and on to use it.";
    voiceMessage_.error = false;
    voiceHasMessage_ = true;
}

ui::VoicePluginView App::voicePlugin() {
    std::lock_guard<std::mutex> l(uiMu_);
    return voiceView_;
}

bool App::takeVoiceMessage(ui::VoiceMessage& out) {
    std::lock_guard<std::mutex> l(uiMu_);
    if (!voiceHasMessage_) return false;
    out = voiceMessage_;
    voiceHasMessage_ = false;
    return true;
}

void App::voicePluginStart(ui::VoiceAction a) {
    if (voiceBusy_.exchange(true)) return;   // a cancelled download may still be stopping
    voiceThread_.join();
    voiceAction_ = a;
    voiceCancel_ = false;
    if (!voiceThread_.start(&App::voiceMain, this, 384 * 1024)) {
        std::lock_guard<std::mutex> l(uiMu_);
        voiceMessage_ = {"Nothing changed", "Could not start. Try again.", true};
        voiceHasMessage_ = true;
        voiceBusy_ = false;
    }
}

void App::voiceMain(void* self) { static_cast<App*>(self)->voiceRun(); }

void App::voiceRun() {
    namespace vp = dcu::voiceplugin;
    const vp::Fetch fetch = [this](const std::string& url, std::string& body, std::string& error) {
        net::HttpRequest req;
        req.url = url;
        req.timeoutSeconds = 30;
        req.maxBytes = 3u * 1024u * 1024u;
        req.headers = {{"User-Agent", dcu::userAgent()}};
        req.cancelled = [this] { return voiceCancel_.load() || stop_.load(); };
        const net::HttpResponse r = net::httpRequest(req);
        if (!r.ok || r.status != 200) {
            error = !r.ok ? r.error : "GitHub answered HTTP " + std::to_string(r.status);
            return false;
        }
        body = r.body;
        return true;
    };
    const vp::Action action = voiceAction_ == ui::VoiceAction::Enable    ? vp::Action::Enable
                              : voiceAction_ == ui::VoiceAction::Disable ? vp::Action::Disable
                                                                         : vp::Action::UpdateBridge;
    const vp::Message m = vp::run(action, voicePaths(), fetch, [this] { return voiceCancel_.load() || stop_.load(); });
    dcu::logf("voice plugin: %s %s", m.title.c_str(), m.text.c_str());
    voiceRefresh();
    {
        std::lock_guard<std::mutex> l(uiMu_);
        if (m.changed) voiceView_.needsRestart = true;
        if (!m.title.empty()) {
            voiceMessage_ = {m.title, m.text, m.error};
            voiceHasMessage_ = true;
        }
    }
    voiceBusy_ = false;
}

// ------------------------------------------------------------------------------------------------ update check

ui::UpdateInfo App::updateInfo() {
    std::lock_guard<std::mutex> l(uiMu_);
    return updateInfo_;
}

std::string App::takeUpdateNotice() {
    std::lock_guard<std::mutex> l(uiMu_);
    std::string n;
    n.swap(updateNotice_);
    return n;
}

void App::checkForUpdates() { startUpdateCheck(false); }

void App::startUpdateCheck(bool atStart) {
    if (updateBusy_.exchange(true)) return;   // one at a time
    updateThread_.join();                      // the previous one has finished (it cleared updateBusy_ as its last act)
    updateAtStart_ = atStart;
    {
        std::lock_guard<std::mutex> l(uiMu_);
        updateInfo_ = ui::UpdateInfo();
        updateInfo_.state = ui::UpdateInfo::Checking;
    }
    if (!updateThread_.start(&App::updateMain, this, 384 * 1024)) {   // Mbed TLS handshake: a roomy stack
        std::lock_guard<std::mutex> l(uiMu_);
        updateInfo_.state = ui::UpdateInfo::Failed;
        updateInfo_.error = "could not start the check";
        updateBusy_ = false;
    }
}

void App::updateMain(void* self) { static_cast<App*>(self)->updateLoop(); }

void App::updateLoop() {
    // At start, let the sign-in go first: it needs the same slow TLS handshakes and the same CPU.
    if (updateAtStart_) {
        for (int i = 0; i < 100 && !stop_; i++) nettime::sleepMs(100);
    }
    ui::UpdateInfo result;
    std::string notice;
    if (stop_) {
        result.state = ui::UpdateInfo::Idle;
    } else {
        net::HttpRequest req;
        req.url = dcu::update::kReleasesApi;
        req.timeoutSeconds = 20;
        req.maxBytes = 1024u * 1024u;
        req.headers = {{"User-Agent", dcu::userAgent()}, {"Accept", "application/vnd.github+json"}};
        req.cancelled = [this] { return stop_.load(); };
        dcu::logf("update check: asking GitHub (this is %s)", dcu::version());
        const net::HttpResponse r = net::httpRequest(req);
        std::string err;
        dcu::update::Release rel;
        if (!r.ok) {
            result.state = ui::UpdateInfo::Failed;
            result.error = r.error.empty() ? "no answer" : r.error;
        } else if (r.status == 403 || r.status == 429) {
            result.state = ui::UpdateInfo::Failed;
            result.error = "GitHub is limiting requests, try later";
        } else if (r.status != 200) {
            result.state = ui::UpdateInfo::Failed;
            result.error = "GitHub answered HTTP " + std::to_string(r.status);
        } else if (dcu::update::newestUpdate(r.body, dcu::version(), rel, err)) {
            result.state = ui::UpdateInfo::Available;
            result.latest = rel.tag;
            result.url = rel.url;
            if (updateAtStart_)
                notice = "Update available: " + rel.tag + ". Download it from GitHub and install it manually.";
        } else if (!err.empty()) {
            result.state = ui::UpdateInfo::Failed;
            result.error = err;
        } else {
            result.state = ui::UpdateInfo::UpToDate;
        }
        if (result.state == ui::UpdateInfo::Available) dcu::logf("update check: %s is available", result.latest.c_str());
        else if (result.state == ui::UpdateInfo::UpToDate) dcu::logf("update check: up to date");
        else dcu::logf("update check: failed: %s", result.error.c_str());
    }
    {
        std::lock_guard<std::mutex> l(uiMu_);
        updateInfo_ = result;
        if (!notice.empty()) updateNotice_ = notice;
    }
    updateBusy_ = false;
}

bool App::channelLoading(const std::string& id) {
    std::lock_guard<std::mutex> l(uiMu_);
    return loading_.count(id) > 0;
}

bool App::prompt(const char16_t* hint, const std::string& initial, bool password, std::string& out) {
    return promptFn ? promptFn(hint, initial, password, out) : false;
}

// ------------------------------------------------------------------------------------------------ life cycle

void App::saveAccounts() {
    std::lock_guard<std::mutex> l(accMu_);
    saveAccountsLocked();
}

// accMu_ held. Seals the accounts with the console key (auth/token_storage.h). Without a key and without the user's opt-in
// to plain text they stay in RAM for this session, and the user is told once.
void App::saveAccountsLocked() {
    if (!storage_) return;
    storage_->setAllowPlaintext(allowPlaintextNow());
    switch (storage_->save(accounts_)) {
    case auth::SaveStatus::Saved: break;
    case auth::SaveStatus::SessionOnly:
        if (!sessionOnlyShown_) {
            sessionOnlyShown_ = true;
            pushError("The console key could not be read, so your login is NOT saved: it stays in memory until you quit. "
                      "(Settings > My Account can save it as plain text instead.)");
        }
        break;
    case auth::SaveStatus::Failed: pushError("Could not save the account to the SD card"); break;
    }
}

bool App::allowPlaintextNow() {
    std::lock_guard<std::mutex> sl(setMu_);
    return settings_.allowPlaintextToken;
}

void App::start() {
    if (started_) return;
    started_ = true;
    stop_ = false;
    makeDirs(cfg_.dataDir);
    {
        const time_t t = time(nullptr);
        const struct tm* g = gmtime(&t);
        // A wrong console clock is the classic reason a TLS handshake fails, so the log always starts with it.
        dcu::logf("DiiscordU starting. System clock: %04d-%02d-%02d %02d:%02d UTC. Data dir: %s", g ? g->tm_year + 1900 : 0,
                  g ? g->tm_mon + 1 : 0, g ? g->tm_mday : 0, g ? g->tm_hour : 0, g ? g->tm_min : 0, cfg_.dataDir.c_str());
        struct stat st;
        logging_ = stat((cfg_.dataDir + "/nolog").c_str(), &st) != 0;
    }
    {   // Settings first: the plain-text opt-in decides how the login is stored.
        std::lock_guard<std::mutex> sl(setMu_);
        loadSettings(cfg_.dataDir + "/settings.json", settings_);
        dcu::logf("settings: console icon on the profile is %s", settings_.showPresence ? "on" : "off");
    }
    applyPlugins();
    std::string token;
    {
        std::lock_guard<std::mutex> l(accMu_);
        auth::StorageConfig sc;
        sc.sdRoot = cfg_.tokenSdRoot;
        sc.dir = cfg_.tokenDir;
        sc.legacyAccountsPath = auth::accountsPath(cfg_.dataDir);   // sd:/wiiu/apps/DiiscordU/accounts.json of earlier versions
        sc.readOtp = cfg_.otpReader;                                 // empty: libmocha on the console
        sc.allowPlaintext = allowPlaintextNow();
        storage_.reset(new auth::TokenStorage(sc));
        std::string notice;
        struct stat lst;
        for (const std::string& w : storage_->bootWarnings()) notice += (notice.empty() ? "" : " ") + w;
        switch (storage_->load(accounts_)) {
        case auth::LoadStatus::KeyUnavailable:
            notice += std::string(notice.empty() ? "" : " ") + "Your saved login is encrypted with the console key, which could not be read now. Sign in again.";
            break;
        case auth::LoadStatus::Corrupt:
            notice += std::string(notice.empty() ? "" : " ") + "Your saved login could not be decrypted (damaged, or from another console). Sign in again.";
            break;
        default: break;
        }
        if (auth::importTokenFile(auth::tokenFilePath(cfg_.dataDir), accounts_, "token.txt")) saveAccountsLocked();
        if (storage_->mode() == auth::Mode::SessionOnly && !accounts_.list.empty() && stat(sc.legacyAccountsPath.c_str(), &lst) == 0)
            notice += std::string(notice.empty() ? "" : " ") + "Your login is still stored in plain text in the wiiu folder: the console key could not be read to protect it.";
        if (!notice.empty()) pushError(notice);
        if (const auth::Account* a = accounts_.current()) token = a->token;
        dcu::logf("%d saved account(s)%s", (int)accounts_.list.size(), token.empty() ? "" : ", signing in with the last one");
    }
    {   // Which way of resolving host names works on this network (see net/resolver.h), remembered between runs.
        const std::string hint = cfg_.dataDir + "/dns_system";
        struct stat st;
        net::defaultResolver().setPreferSystem(stat(hint.c_str(), &st) == 0);
        net::defaultResolver().onPreferenceChanged = [hint](bool preferSystem) {
            if (preferSystem) { if (FILE* f = fopen(hint.c_str(), "wb")) fclose(f); }
            else remove(hint.c_str());
        };
    }
    sfx_.reset(new sfx::Player(sfx::makePlatformDevice()));
    dcu::logf("sounds: %s", sfx_->load(cfg_.dataDir).c_str());
    sfx_->start();   // take the console's audio at boot, silently: otherwise the Wii U menu music keeps playing until the first sound
    {
        std::lock_guard<std::mutex> sl(setMu_);
        sfx_->setVolume(settings_.soundVolume);
    }
    api_.setBase(cfg_.apiBase);
    api_.setCancel([this] { return stop_.load() || cancel_.load(); });
    images_.upload = imageUpload;
    images_.release = imageRelease;
    images_.start();
    voiceStartupCheck();
    restThread_.start(&App::restMain, this);
    gatewayThread_.start(&App::gatewayMain, this, 384 * 1024);
    {
        bool check;
        {
            std::lock_guard<std::mutex> sl(setMu_);
            check = settings_.checkUpdates;
        }
        if (check && cfg_.updateCheck) startUpdateCheck(true);
        else dcu::logf("update check: off in the settings");
    }
    if (!token.empty()) beginSession(token);
    else setConn(ui::ConnInfo::SignedOut, "");
}

void App::stop() {
    if (!started_) return;
    stop_ = true;
    photoCancel_ = true;
    photoThread_.join();
    updateThread_.join();
    voiceThread_.join();
    gatewayThread_.join();
    restThread_.join();
    images_.stop(); // hands every texture back to the GPU hook, so call this before the display shuts down
    if (settingsDirtyFrames_.exchange(0) > 0) saveSettings();
    started_ = false;
}

void App::post(std::function<void()> job) {
    std::lock_guard<std::mutex> l(jobMu_);
    jobs_.push_back(std::move(job));
}

void App::restMain(void* self) { static_cast<App*>(self)->restLoop(); }
void App::gatewayMain(void* self) { static_cast<App*>(self)->gatewayLoop(); }

void App::restLoop() {
    while (!stop_) {
        std::function<void()> job;
        {
            std::lock_guard<std::mutex> l(jobMu_);
            if (!jobs_.empty()) {
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
        }
        if (job) job();
        else nettime::sleepMs(15);
    }
}

// ------------------------------------------------------------------------------------------------ sessions

void App::beginSession(const std::string& token) {
    {
        std::lock_guard<std::mutex> l(sessionMu_);
        sessionToken_ = token;
    }
    // The REST client belongs to the REST thread: hand it the token there. (Forgetting this is what made a saved
    // account sign in to the gateway fine and then get 401 on every REST call.)
    post([this, token] { api_.setToken(token); });
    sessionGen_++;
    dcu::logf("starting a session");
    setConn(ui::ConnInfo::Connecting, "Connecting to Discord");
}

void App::handleFatalClose(int code) {
    dcu::logf("gateway closed for good with code %d", code);
    // Only 4004 (authentication failed) means the token is no good: then forget it, so the next start does not loop on it.
    // Any other fatal code says nothing about the token, so the saved sign-in stays.
    if (code == 4004) {
        std::lock_guard<std::mutex> l(accMu_);
        if (accounts_.current()) auth::removeAccount(accounts_, accounts_.last);
        saveAccountsLocked();
    }
    {
        std::lock_guard<std::mutex> l(sessionMu_);
        sessionToken_.clear();
    }
    state_.clear();
    setLoginStatus(fatalCloseText(code) + " [gateway code " + std::to_string(code) + "]");
    setConn(ui::ConnInfo::SignedOut, "");
}

void App::gatewayLoop() {
    net::WsClient ws;
    ws.setExtraHeaders("User-Agent: " + dcu::userAgent() + "\r\n");
    discord::GatewayCallbacks cb;
    cb.on_dispatch = [this](const std::string& ev, djson::View d) {
        if (ev == "READY") {
            // The big one: parsed here, off every lock, then swapped in.
            const int64_t t0 = nettime::nowMs();
            dcu::logMemory("before parsing READY");
            discord::Ready r = discord::parseReady(d);
            const bool noDms = r.dms.empty();
            dcu::logf("READY parsed in %lld ms: %d servers, %d DMs", (long long)(nettime::nowMs() - t0), (int)r.guilds.size(), (int)r.dms.size());
            state_.applyReady(std::move(r));
            dcu::logMemory("after applying READY");
            setConn(ui::ConnInfo::Online, "");
            // Newer user-account READY payloads do not carry the DM list: ask for it.
            if (noDms) {
                post([this] {
                    std::vector<discord::Channel> dms;
                    std::string err;
                    if (api_.fetchDms(dms, err)) state_.setDms(std::move(dms));
                });
            }
        } else {
            handleVoiceDispatch(ev, d);
            const discord::Change change = state_.applyDispatch(ev, d);
            if (change.kind == discord::Change::MessageNew) {
                maybeNotify(change);
                std::string active;
                { std::lock_guard<std::mutex> sl(state_.mutex()); active = state_.activeChannel(); }
                if (!active.empty() && active == change.channelId) ackSoon(active);   // being read: Discord should know
            }
        }
    };
    cb.on_state = [this](discord::GatewayState s) {
        using GS = discord::GatewayState;
        if (s == GS::Connecting || s == GS::WaitHello || s == GS::Identifying || s == GS::Resuming) {
            bool ready;
            {
                std::lock_guard<std::mutex> l(state_.mutex());
                ready = state_.ready();
            }
            if (!ready) setConn(ui::ConnInfo::Connecting, s == GS::Identifying ? "Signing in" : "Connecting to Discord");
        }
    };
    cb.on_closed = [this, &ws](int code, bool willReconnect) {
        if (!willReconnect) {
            handleFatalClose(code);
            return;
        }
        bool ready;
        {
            std::lock_guard<std::mutex> l(state_.mutex());
            ready = state_.ready();
        }
        const std::string why = ws.lastError();
        setConn(ready ? ui::ConnInfo::Reconnecting : ui::ConnInfo::Connecting,
                why.empty() ? "Reconnecting to Discord" : "Trying again (" + why + ")");
    };
    cb.on_log = [](const std::string& s) { dcu::logf("gateway: %s", s.c_str()); };
    discord::Gateway gw(ws, cb);

    // QR sign-in runs on this thread too (it is idle while nobody is signed in): its own websocket, its own state machine.
    std::unique_ptr<net::WsClient> raWs;
    std::unique_ptr<auth::RemoteAuth> ra;
    uint64_t raFinishedAt = 0;

    int handled = 0;
    int failures = 0;
    int64_t nextAlive = nettime::nowMs() + 5000;
    while (!stop_) {
        // "Still here" lines (every 5 s for a minute, then every 30 s): when a log stops, whether this thread was still
        // alive tells a freeze of the whole app from the death of one part.
        if (nettime::nowMs() >= nextAlive) {
            static int alives = 0;
            dcu::logf("alive: gateway thread, state %d", (int)gw.state());
            nextAlive = nettime::nowMs() + (++alives < 12 ? 5000 : 30000);
        }
        if (qrWanted_ && qrKeyReady_ && !ra && !qrTicketBusy_ && (uint64_t)nettime::nowMs() >= raFinishedAt) {
            raWs.reset(new net::WsClient);
            raWs->setExtraHeaders("Origin: https://discord.com\r\nUser-Agent: " + dcu::userAgent() + "\r\n");
            auth::RemoteAuth::Callbacks rcb;
            rcb.onLog = [](const std::string& s) { dcu::logf("%s", s.c_str()); };
            rcb.onTicket = [this](const std::string& ticket) { qrTicketBusy_ = true; post([this, ticket] { exchangeQrTicket(ticket); }); };
            ra.reset(new auth::RemoteAuth(*raWs, qrKey_, rcb));
            ra->start(cfg_.remoteAuthUrl);
        }
        if (ra) {
            if (!qrWanted_) ra->cancel();
            ra->tick((uint64_t)nettime::nowMs());
            switch (ra->state()) {
            case auth::RemoteAuth::State::ShowingQr: {
                std::lock_guard<std::mutex> l(uiMu_);
                qr_.kind = ui::QrInfo::Showing;
                qr_.url = ra->qrUrl();
                break;
            }
            case auth::RemoteAuth::State::Scanned: {
                std::lock_guard<std::mutex> l(uiMu_);
                qr_.kind = ui::QrInfo::Scanned;
                qr_.url = ra->qrUrl();
                qr_.user = ra->scannedUser();
                break;
            }
            case auth::RemoteAuth::State::GotTicket: setQr(ui::QrInfo::Finishing); break;
            default: break;
            }
            if (ra->finished()) {
                const bool expired = ra->state() == auth::RemoteAuth::State::Failed && ra->error() == "the QR code expired";
                const bool failed = ra->state() == auth::RemoteAuth::State::Failed;
                std::string why = ra->error().empty() ? raWs->lastError() : ra->error();
                // "could not reach Discord's QR login service" hides the real reason (e.g. "the server refused the websocket upgrade (HTTP 400)")
                if (failed && !ra->error().empty() && !raWs->lastError().empty() && ra->error() != "the QR code expired") why += " - " + raWs->lastError();
                if (failed) dcu::logf("QR sign-in failed: %s", why.c_str());
                const bool gotTicket = ra->state() == auth::RemoteAuth::State::GotTicket;
                ra.reset();
                raWs.reset();
                if (qrWanted_ && expired && ++qrExpired_ >= 2) {
                    // Nobody is scanning: stop asking Discord for codes until the user wants another one (A).
                    dcu::logf("the second QR code expired, waiting for the user");
                    setQr(ui::QrInfo::Failed, "The QR code expired. Press A for a new one.");
                    qrWanted_ = false;
                } else if (qrWanted_ && expired) {
                    dcu::logf("the QR code expired, making a fresh one");
                    raFinishedAt = (uint64_t)nettime::nowMs() + 300;
                } else if (qrWanted_ && failed) {
                    setQr(ui::QrInfo::Failed, why.empty() ? "QR sign-in failed" : why);
                    qrWanted_ = false;
                } else if (qrWanted_ && !gotTicket) { // cancelled on the phone
                    setQr(ui::QrInfo::Failed, why.empty() ? "Cancelled on the phone" : why);
                    qrWanted_ = false;
                }
            }
        }
        const int gen = sessionGen_.load();
        if (gen != handled) {
            handled = gen;
            std::string token;
            {
                std::lock_guard<std::mutex> l(sessionMu_);
                token = sessionToken_;
            }
            gw.disconnect();
            if (!token.empty()) {
                discord::GatewayConfig gc;
                gc.token = token;
                gc.url = cfg_.gatewayUrl;
                {
                    std::lock_guard<std::mutex> sl(setMu_);
                    gc.identify_extra_json = discord::identifyExtra(settings_.showPresence, settings_.console,
                                                                    discord::normalizeStatus(settings_.statusMode), settings_.statusText);
                }
                gw.connect(gc);
                failures = 0;
            }
        }
        {   // frames other threads want sent on this gateway (voice state), only while it is connected and identified
            std::vector<std::string> out;
            {
                std::lock_guard<std::mutex> l(gwOutMu_);
                if (gw.state() == discord::GatewayState::Ready) out.swap(gwOut_);
            }
            for (const std::string& f : out) gw.send_json(f);
        }
        gw.tick((uint64_t)nettime::nowMs());
        // A transport that cannot even open (offline, DNS) never reaches READY: say so after a few tries.
        if (gw.state() == discord::GatewayState::Connecting && !ws.lastError().empty() && ++failures > 200) {
            setConn(ui::ConnInfo::Failed, ws.lastError());
            failures = 0;
        }
        nettime::sleepMs(8);
    }
    gw.disconnect();
}

void App::finishLogin(const std::string& token, const std::string& name) {
    {
        std::lock_guard<std::mutex> l(accMu_);
        auth::addAccount(accounts_, name, token);
    }
    saveAccounts();
    needsMfa_ = false;
    {
        std::lock_guard<std::mutex> l(uiMu_);
        mfaTicket_.clear();
    }
    setLoginStatus("");
    state_.clear();
    beginSession(token);
    loginBusy_ = false;
}

// Checks a token with GET /users/@me (REST thread), then starts the session.
void App::validateAndFinish(const std::string& token) {
    api_.setToken(token);
    const discord::ApiResult me = api_.request("GET", "/users/@me");
    dcu::logf("GET /users/@me -> %d %s", me.status, me.ok ? "ok" : me.error.c_str());
    if (!me.ok) {
        // The shape only, never the token itself: tells a mistyped or cut-off token apart from one Discord has revoked.
        if (me.status == 401) dcu::logf("token refused: %d characters, %d dots", (int)token.size(), (int)std::count(token.begin(), token.end(), '.'));
        api_.setToken("");
        std::string why = me.status == 401 ? "Discord refused that token" : me.error;
        if (me.status) why += " [" + discord::apiErrorDetail(me.body, me.status) + "]"; // status 0 = no answer: me.error says why
        dcu::logf("sign-in failed: %s", why.c_str());
        setLoginStatus(why);
        loginBusy_ = false;
        return;
    }
    std::string name = "Account";
    {
        djson::Json j;
        if (djson::parse(me.body, j)) {
            const discord::User u = discord::parseUser(djson::View(j));
            if (!u.display().empty()) name = u.display();
        }
    }
    finishLogin(token, name);
}

void App::loginWithToken(const std::string& raw) {
    const std::string token = auth::cleanToken(raw);
    if (token.empty()) {
        setLoginStatus("That does not look like a token");
        return;
    }
    cancel_ = false;
    loginBusy_ = true;
    setLoginStatus("Checking the token");
    post([this, token] { validateAndFinish(token); });
}

void App::loginWithPassword(const std::string& email, const std::string& password) {
    if (email.empty() || password.empty()) {
        setLoginStatus("Enter both your email and password");
        return;
    }
    cancel_ = false;
    loginBusy_ = true;
    setLoginStatus("Signing in");
    post([this, email, password] {
        const discord::LoginResult r = api_.login(email, password);
        dcu::logf("password login: ok=%d mfa=%d captcha=%d %s", (int)r.ok, (int)r.mfaRequired, (int)r.captcha, r.error.c_str());
        if (cancel_) { loginBusy_ = false; return; }
        if (r.ok) { validateAndFinish(r.token); return; }
        if (r.mfaRequired) {
            {
                std::lock_guard<std::mutex> l(uiMu_);
                mfaTicket_ = r.ticket;
            }
            needsMfa_ = true;
            setLoginStatus(r.totp ? "Two-factor code required" : "This account needs a way of two-factor sign-in that DiiscordU cannot do yet (SMS). Use a token.");
            if (!r.totp) needsMfa_ = false;
        } else {
            const std::string why = (r.error.empty() ? "Could not sign in" : r.error) + (r.detail.empty() ? "" : " [" + r.detail + "]");
            dcu::logf("sign-in failed: %s", why.c_str());
            setLoginStatus(why);
        }
        loginBusy_ = false;
    });
}

void App::submitMfa(const std::string& code) {
    std::string ticket;
    {
        std::lock_guard<std::mutex> l(uiMu_);
        ticket = mfaTicket_;
    }
    if (ticket.empty() || code.empty()) return;
    cancel_ = false;
    loginBusy_ = true;
    setLoginStatus("Checking the code");
    post([this, ticket, code] {
        const discord::LoginResult r = api_.mfaTotp(ticket, code);
        if (cancel_) { loginBusy_ = false; return; }
        if (r.ok) { validateAndFinish(r.token); return; }
        const std::string why = (r.error.empty() ? "That code did not work" : r.error) + (r.detail.empty() ? "" : " [" + r.detail + "]");
        dcu::logf("two-factor sign-in failed: %s", why.c_str());
        setLoginStatus(why);
        loginBusy_ = false;
    });
}

void App::cancelLogin() {
    cancel_ = true;
    needsMfa_ = false;
    {
        std::lock_guard<std::mutex> l(uiMu_);
        mfaTicket_.clear();
    }
    setLoginStatus("");
}

void App::logout() {
    {
        std::lock_guard<std::mutex> l(accMu_);
        if (accounts_.current()) auth::removeAccount(accounts_, accounts_.last);
    }
    saveAccounts();
    {
        std::lock_guard<std::mutex> l(sessionMu_);
        sessionToken_.clear();
    }
    sessionGen_++;
    endCall();   // a call does not outlive the account it belongs to
    state_.clear();
    post([this] { api_.setToken(""); });
    needsMfa_ = false;
    setLoginStatus("");
    setConn(ui::ConnInfo::SignedOut, "");
}

// ------------------------------------------------------------------------------------------------ accounts and status

std::vector<ui::AccountInfo> App::accounts() {
    std::lock_guard<std::mutex> l(accMu_);
    std::vector<ui::AccountInfo> out;
    for (size_t i = 0; i < accounts_.list.size(); i++) {
        ui::AccountInfo a;
        a.name = accounts_.list[i].name.empty() ? "Account" : accounts_.list[i].name;
        a.current = (int)i == accounts_.last;
        out.push_back(a);
    }
    return out;
}

void App::switchAccount(int index) {
    std::string token;
    {
        std::lock_guard<std::mutex> l(accMu_);
        if (accounts_.list.empty()) return;
        if (index < 0) index = accounts_.last >= 0 && accounts_.last < (int)accounts_.list.size() ? accounts_.last : 0;
        if (index >= (int)accounts_.list.size()) return;
        accounts_.last = index;
        token = accounts_.list[(size_t)index].token;
    }
    saveAccounts();
    dcu::logf("switching to saved account %d", index);
    endCall();   // a call belongs to the account that joined it
    needsMfa_ = false;
    setLoginStatus("");
    state_.clear();
    post([this, token] { api_.setToken(token); });
    beginSession(token);
}

void App::addAccount() {
    // Leave the session but keep every saved account: the sign-in screen shows, and a successful login is added to the list.
    {
        std::lock_guard<std::mutex> l(sessionMu_);
        sessionToken_.clear();
    }
    sessionGen_++;
    endCall();
    state_.clear();
    post([this] { api_.setToken(""); });
    needsMfa_ = false;
    setLoginStatus("");
    setConn(ui::ConnInfo::SignedOut, "");
}

ui::PresenceInfo App::myPresence() {
    std::lock_guard<std::mutex> sl(setMu_);
    ui::PresenceInfo p;
    p.status = (int)discord::normalizeStatus(settings_.statusMode);
    p.text = settings_.statusText;
    return p;
}

void App::setMyPresence(const ui::PresenceInfo& in) {
    const discord::MyStatus st = discord::normalizeStatus(in.status);
    const std::string text = discord::cleanCustomStatus(in.text);
    {
        std::lock_guard<std::mutex> sl(setMu_);
        settings_.statusMode = (int)st;
        settings_.statusText = text;
    }
    saveSettings();
    dcu::logf("status set to %s%s", discord::gatewayStatus(st), text.empty() ? "" : " with a custom line");
    std::lock_guard<std::mutex> l(gwOutMu_);   // sent on the next gateway tick, if connected (IDENTIFY carries it otherwise)
    if (gwOut_.size() < 32) gwOut_.push_back(discord::presenceUpdateFrame(st, text));
}

void App::reconnect() {
    std::string token;
    {
        std::lock_guard<std::mutex> l(sessionMu_);
        token = sessionToken_;
    }
    if (token.empty()) return;
    beginSession(token);
}

// ------------------------------------------------------------------------------------------------ QR sign-in

ui::QrInfo App::qr() {
    std::lock_guard<std::mutex> l(uiMu_);
    return qr_;
}

void App::setQr(ui::QrInfo::Kind kind, const std::string& error) {
    std::lock_guard<std::mutex> l(uiMu_);
    qr_.kind = kind;
    qr_.error = error;
    if (kind == ui::QrInfo::Idle || kind == ui::QrInfo::Preparing) { qr_.url.clear(); qr_.user.clear(); }
}

void App::startQr() {
    cancel_ = false;
    qrExpired_ = 0;
    setQr(ui::QrInfo::Preparing);
    qrWanted_ = true;
    if (qrKeyReady_) return;
    post([this] { prepareQrKey(); });
}

void App::cancelQr() {
    qrWanted_ = false;
    setQr(ui::QrInfo::Idle);
    loginBusy_ = false;
}

// REST thread. The key for QR sign-in is NOT generated on the console (that is slow and was the step that crashed it): a
// key of the user's own on the SD card wins if there is one, otherwise the one shipped with the app (see
// tools/make_qr_key.py for why a shared key is fine: it only protects exchanges inside Discord's own TLS connection).
void App::prepareQrKey() {
    const std::string path = cfg_.dataDir + "/qr_key.der";
    std::string err;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        std::string der;
        char buf[1024];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && der.size() < 8192) der.append(buf, n);
        fclose(f);
        if (qrKey_.loadPrivateDer((const unsigned char*)der.data(), der.size(), err)) {
            dcu::logf("QR key: the one from the SD card (qr_key.der)");
            qrKeyReady_ = true;
            logQrKeySelfTest();
            return;
        }
        dcu::logf("QR key: qr_key.der is unusable (%s), using the built-in key", err.c_str());
    }
    if (!auth::loadDefaultQrKey(qrKey_, err)) {
        dcu::logf("QR key: the built-in key failed to load: %s", err.c_str());
        setQr(ui::QrInfo::Failed, err);
        qrWanted_ = false;
        return;
    }
    dcu::logf("QR key: the built-in key");
    qrKeyReady_ = true;
    logQrKeySelfTest();
}

// REST thread: the ticket from the phone becomes the account token.
void App::logQrKeySelfTest() {
    std::string info;
    const bool ok = qrKey_.selfTest(info);
    dcu::logf("QR key self-test: %s (%s)", ok ? "ok" : "FAILED", info.c_str());
}

void App::exchangeQrTicket(const std::string& ticket) {
    struct Done { std::atomic<bool>& f; ~Done() { f = false; } } done{qrTicketBusy_};   // a new QR session may start again once this is over
    loginBusy_ = true;
    djson::Json o = djson::Json::object();
    o["ticket"] = ticket;
    const std::string saved = api_.token();
    api_.setToken("");
    const discord::ApiResult r = api_.request("POST", "/users/@me/remote-auth/login", djson::dump(o));
    api_.setToken(saved);
    std::string token, err;
    if (r.ok) {
        djson::Json j;
        if (djson::parse(r.body, j, djson::kMaxSmallPayload)) {
            const std::string enc = djson::View(j).str("encrypted_token", 8 * 1024);
            if (enc.empty()) err = "Discord's answer held no token";
            else if (!qrKey_.decryptBase64(enc, token, err)) { token.clear(); err = "final step, " + err; }
        }
    } else {
        err = r.error;
        // A bare "HTTP 400" tells nobody anything: say what Discord sent (an error answer carries no token) and name the usual causes.
        std::string snippet = r.body.substr(0, 300);
        for (char& c : snippet) if (c == '\n' || c == '\r') c = ' ';
        dcu::logf("QR ticket exchange: HTTP %d, answer: %s", r.status, snippet.c_str());
        const std::string detail = r.status ? " [" + discord::apiErrorDetail(r.body, r.status) + "]" : "";
        djson::Json ej;
        if (djson::parse(r.body, ej, djson::kMaxSmallPayload) && djson::View(ej)["captcha_key"].valid()) {
            err = "Discord wants a captcha for this sign-in, which a Wii U cannot show. Try again in a few minutes, or sign in with a token.";
        } else if (r.status == 400 && (err.empty() || err.compare(0, 5, "HTTP ") == 0)) {
            err = "Discord refused the QR ticket (HTTP 400). Scan the code again and approve it right away; if it keeps happening, sign in with a token.";
        }
        err += detail;
    }
    if (token.empty() || cancel_ || !qrWanted_) {
        dcu::logf("QR ticket exchange failed: %s", err.empty() ? "no token in the answer" : err.c_str());
        if (qrWanted_) setQr(ui::QrInfo::Failed, err.empty() ? "Discord did not hand over the token" : err);
        qrWanted_ = false;
        loginBusy_ = false;
        return;
    }
    dcu::logf("QR sign-in: got the token, checking it");
    qrWanted_ = false;
    validateAndFinish(token); // sets loginBusy_ = false when done
    setQr(ui::QrInfo::Idle);
}

void App::setLogging(bool on) {
    logging_ = on;
    const std::string marker = cfg_.dataDir + "/nolog";
    if (on) remove(marker.c_str());
    else if (FILE* f = fopen(marker.c_str(), "wb")) fclose(f);
    if (onLogging) onLogging(on);
    dcu::logf("SD log switched %s", on ? "on" : "off");
}

// ------------------------------------------------------------------------------------------------ messages

void App::sendAcks(const std::vector<discord::State::AckItem>& items) {
    if (items.empty()) return;
    {
        std::lock_guard<std::mutex> sl(setMu_);
        if (!settings_.markReadOnDiscord) return;
    }
    std::vector<discord::State::AckItem> list(items.begin(), items.begin() + (long)std::min<size_t>(items.size(), 60));
    post([this, list] { for (const auto& a : list) api_.ackMessage(a.channelId, a.messageId); });
}

void App::ackSoon(const std::string& channelId) {
    std::lock_guard<std::mutex> l(ackMu_);
    if (!ackDue_.count(channelId)) ackDue_[channelId] = nettime::nowMs() + 1500;   // one ack for a burst of messages
}

void App::markChannelRead(const std::string& channelId) { sendAcks(state_.markRead(channelId)); }
void App::markGuildRead(const std::string& guildId) { sendAcks(state_.markGuildRead(guildId)); }

ui::theme::Prefs App::themePrefs() {
    std::lock_guard<std::mutex> sl(setMu_);
    return settings_.theme;
}

void App::setThemePrefs(const ui::theme::Prefs& p) {
    {
        std::lock_guard<std::mutex> sl(setMu_);
        settings_.theme = p;
        settings_.theme.sanitize();
    }
    markSettingsDirty();
}

std::vector<std::string> App::backgroundFiles() {
    std::vector<std::string> out;
    if (DIR* d = opendir((cfg_.dataDir + "/backgrounds").c_str())) {
        while (const dirent* e = readdir(d)) {
            const std::string n = e->d_name;
            if (ui::theme::isPictureName(n) && out.size() < 64) out.push_back(n);
        }
        closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}

uint64_t App::backgroundTexture(const std::string& file, int& w, int& h) {
    w = h = 0;
    if (file.empty() || !ui::theme::isPictureName(file)) return 0;
    return images_.get("file:" + cfg_.dataDir + "/backgrounds/" + file, &w, &h);
}

void App::openChannel(const std::string& id) {
    state_.setActiveChannel(id);   // reading it: no "unread" dot, and new messages here are not unread
    sendAcks(state_.markRead(id)); // ... and Discord is told how far we have read
    {
        std::lock_guard<std::mutex> l(state_.mutex());
        const auto* m = state_.messages(id);
        if (m && !m->empty()) return; // already loaded; the gateway keeps it current
    }
    {
        std::lock_guard<std::mutex> l(uiMu_);
        if (!loading_.insert(id).second) return; // already on its way
    }
    post([this, id] {
        std::vector<discord::Message> msgs;
        std::string err;
        if (api_.fetchMessages(id, 50, "", msgs, err)) state_.setMessages(id, std::move(msgs));
        else pushError("Could not load messages: " + err);
        std::lock_guard<std::mutex> l(uiMu_);
        loading_.erase(id);
    });
}

void App::loadOlder(const std::string& id) {
    std::string before;
    {
        std::lock_guard<std::mutex> l(state_.mutex());
        const auto* m = state_.messages(id);
        if (!m || m->empty()) return;
        before = m->front().id;
    }
    post([this, id, before] {
        std::vector<discord::Message> msgs;
        std::string err;
        if (api_.fetchMessages(id, 50, before, msgs, err)) state_.prependMessages(id, std::move(msgs));
        else pushError("Could not load older messages: " + err);
    });
}

plugins::OutgoingContext App::outgoingContext(const std::string& channelId, bool isReply) {
    plugins::OutgoingContext ctx;
    ctx.channelId = channelId;
    ctx.isReply = isReply;
    std::lock_guard<std::mutex> l(state_.mutex());
    const discord::Channel* c = state_.channel(channelId);
    ctx.isDm = c ? c->isDm() : true;
    if (c && !c->isDm())
        if (const discord::Guild* g = state_.guild(c->guildId)) for (const discord::Emoji& e : g->emojis) ctx.usableEmojiIds.insert(e.id);
    return ctx;
}

void App::sendMessage(const std::string& id, const std::string& textIn, const std::string& replyTo) {
    const std::string text = plugins_.outgoingText(outgoingContext(id, !replyTo.empty()), textIn);   // plugins may rewrite the text
    post([this, id, text, replyTo] {
        discord::Message created;
        std::string err;
        if (!api_.sendMessage(id, text, replyTo, &created, err)) {
            pushError("Could not send: " + err);
            return;
        }
        if (!created.id.empty()) state_.addLocalMessage(created); // the gateway's echo of it is then ignored
    });
}

// ------------------------------------------------------------------------------------------------ pictures

std::vector<util::ShotInfo> App::screenshots() { return util::listScreenshots(cfg_.screenshotDir, 60); }

bool App::photoAvailable() {
    if (cfg_.makeCamera) return true;
    static const bool yes = video::makePlatformCamera() != nullptr;
    return yes;
}

// Only two places are ever read for an upload: the screenshot folder and our own photo file. The UI never builds another path, but a
// path is data: keep the check where the file is opened.
bool App::pictureAllowed(const std::string& path) {
    if (path.empty() || path.find("..") != std::string::npos) return false;
    if (!util::hasPictureExtension(path)) return false;
    auto under = [&](const std::string& dir) { return path.size() > dir.size() + 1 && path.compare(0, dir.size(), dir) == 0 && path[dir.size()] == '/'; };
    return under(cfg_.screenshotDir) || under(cfg_.dataDir);
}

void App::photoMain(void* self) {
    App* a = static_cast<App*>(self);
    PhotoConfig pc;
    pc.makeCamera = a->cfg_.makeCamera;
    pc.cancelled = [a] { return a->photoCancel_.load(); };
    std::vector<uint8_t> jpeg;
    int w = 0, h = 0;
    std::string err;
    bool ok = capturePhoto(pc, jpeg, w, h, err);
    std::string path;
    if (ok) {
        int n;
        { std::lock_guard<std::mutex> l(a->photoMu_); n = ++a->photoSeq_; }
        path = a->cfg_.dataDir + "/photo_" + std::to_string(n) + ".jpg";   // a new name each time: the picture cache keys by path
        FILE* f = fopen(path.c_str(), "wb");
        if (!f || fwrite(jpeg.data(), 1, jpeg.size(), f) != jpeg.size()) { ok = false; err = "Could not save the photo on the SD card"; }
        if (f) fclose(f);
        if (!ok) remove(path.c_str());
    }
    std::lock_guard<std::mutex> l(a->photoMu_);
    if (a->photoCancel_) { if (ok) remove(path.c_str()); a->photo_ = ui::PhotoInfo(); return; }
    a->photo_.state = ok ? ui::PhotoState::Ready : ui::PhotoState::Failed;
    a->photo_.path = ok ? path : std::string();
    a->photo_.error = ok ? std::string() : err;
}

void App::takePhoto() {
    if (voice_ && voice_->cameraOn()) {
        std::lock_guard<std::mutex> l(photoMu_);
        photo_ = ui::PhotoInfo();
        photo_.state = ui::PhotoState::Failed;
        photo_.error = "Turn your call camera off first";
        return;
    }
    {
        std::lock_guard<std::mutex> l(photoMu_);
        if (photo_.state == ui::PhotoState::Working) return;
        if (!photo_.path.empty()) remove(photo_.path.c_str());   // a retake replaces the last photo
        photo_ = ui::PhotoInfo();
        photo_.state = ui::PhotoState::Working;
    }
    photoThread_.join();      // the previous capture (long finished) 
    photoCancel_ = false;
    if (!photoThread_.start(&App::photoMain, this)) {
        std::lock_guard<std::mutex> l(photoMu_);
        photo_.state = ui::PhotoState::Failed;
        photo_.error = "Could not start the camera";
    }
}

ui::PhotoInfo App::photo() {
    std::lock_guard<std::mutex> l(photoMu_);
    return photo_;
}

void App::discardPhoto() {
    photoCancel_ = true;      // a capture still running throws its result away
    std::lock_guard<std::mutex> l(photoMu_);
    if (!photo_.path.empty()) remove(photo_.path.c_str());
    if (photo_.state != ui::PhotoState::Working) photo_ = ui::PhotoInfo();
}

void App::sendPicture(const std::string& channelId, const std::string& path, const std::string& captionIn, const std::string& replyTo) {
    const std::string caption = captionIn.empty() ? captionIn : plugins_.outgoingText(outgoingContext(channelId, !replyTo.empty()), captionIn);
    if (!pictureAllowed(path)) { pushError("That picture cannot be sent"); return; }
    const bool ownPhoto = path.compare(0, cfg_.dataDir.size() + 7, cfg_.dataDir + "/photo_") == 0;   // only the file we made is ever deleted
    post([this, channelId, path, caption, replyTo, ownPhoto] {
        std::string bytes;
        FILE* f = fopen(path.c_str(), "rb");
        if (f) {
            char buf[16384];
            size_t n;
            while (bytes.size() <= (size_t)util::kMaxUploadBytes && (n = fread(buf, 1, sizeof(buf), f)) > 0) bytes.append(buf, n);
            fclose(f);
        }
        std::string err;
        discord::Message created;
        if (bytes.empty()) err = "The picture could not be read";
        else if (api_.sendMessageWithFile(channelId, caption, replyTo, path, bytes, &created, err)) {
            if (!created.id.empty()) state_.addLocalMessage(created);
            if (ownPhoto) {
                remove(path.c_str());
                std::lock_guard<std::mutex> l(photoMu_);
                if (photo_.path == path) photo_ = ui::PhotoInfo();
            }
            return;
        }
        pushError("Could not send the picture: " + err);   // the photo stays: the user can try again
    });
}

// ------------------------------------------------------------------------------------------------ reactions, edit, delete, typing

void App::react(const std::string& channelId, const std::string& messageId, const discord::Emoji& e, bool add) {
    if (!state_.applyReactionLocal(channelId, messageId, e, add)) return;   // it already is the way the user wants it
    post([this, channelId, messageId, e, add] {
        std::string err;
        const bool ok = add ? api_.addReaction(channelId, messageId, e, err) : api_.removeReaction(channelId, messageId, e, err);
        if (ok) return;
        state_.applyReactionLocal(channelId, messageId, e, !add);            // the server said no: take it back
        pushError(std::string(add ? "Could not react: " : "Could not remove the reaction: ") + err);
    });
}

void App::editMessage(const std::string& channelId, const std::string& messageId, const std::string& text) {
    post([this, channelId, messageId, text] {
        discord::Message edited;
        std::string err;
        if (!api_.editMessage(channelId, messageId, text, &edited, err)) { pushError("Could not edit: " + err); return; }
        if (!edited.id.empty()) state_.replaceMessage(edited);
    });
}

void App::deleteMessage(const std::string& channelId, const std::string& messageId) {
    post([this, channelId, messageId] {
        std::string err;
        if (!api_.deleteMessage(channelId, messageId, err)) { pushError("Could not delete: " + err); return; }
        state_.removeMessage(channelId, messageId);
    });
}

void App::sendTyping(const std::string& channelId) {
    if (!plugins_.allowTyping()) return;   // a plugin (silent typing) keeps it to ourselves
    const long long now = nettime::nowMs();
    long long& last = lastTypingSent_[channelId];
    if (last != 0 && now - last < 8000) return;   // Discord keeps "typing" for ~10 s: no need to repeat sooner
    last = now;
    post([this, channelId] { api_.sendTyping(channelId); });
}

// ---------------------------------------------------------------------------------------------------- voice calls

void App::initVoice() {
    if (voice_) return;
    voice::VoiceHooks h;
    h.sendGateway = [this](const std::string& s) {
        std::lock_guard<std::mutex> l(gwOutMu_);
        if (gwOut_.size() < 32) gwOut_.push_back(s);
    };
    h.selfUserId = [this] {
        std::lock_guard<std::mutex> l(callMu_);
        return voiceSelfId_;
    };
    h.makeTransport = [] {
        auto ws = std::make_unique<net::WsClient>();
        ws->setExtraHeaders("User-Agent: " + dcu::userAgent() + "\r\n");
        return std::unique_ptr<net::ITransport>(std::move(ws));
    };
    h.makeUdp = [] { return std::unique_ptr<net::IUdp>(new net::UdpSocket()); };
    h.nowMs = [] { return (int64_t)nettime::nowMs(); };
    h.log = [](const std::string& s) { dcu::logf("%s", s.c_str()); };
    audio_ = voice::makePlatformAudioDevice();
    voice_.reset(new voice::VoiceClient(h));
    voice_->setDevice(audio_.get());
}

void App::handleVoiceDispatch(const std::string& ev, djson::View d) {
    // Voice tokens / endpoints are long-ish strings, the rest are ids: id() refuses anything that is not id-shaped.
    auto str = [d](const char* k) {
        const std::string key = k;
        if (key == "token") return d.str(k, djson::kMaxToken);
        if (key == "endpoint") return d.str(k, djson::kMaxUrl);
        if (key == "stream_key") return d.str(k, 256);   // "guild:<id>:<id>:<id>": colons, so not id-shaped
        return d.id(k);
    };
    auto flag = [d](const char* k) { return d.flag(k); };
    if (ev == "VOICE_STATE_UPDATE") {
        if (voice_) voice_->onVoiceState(str("user_id"), str("session_id"), str("channel_id"), flag("mute"), flag("deaf"));
    } else if (ev == "VOICE_SERVER_UPDATE") {
        const std::string id = str("guild_id").empty() ? str("channel_id") : str("guild_id");
        if (voice_) voice_->onVoiceServer(str("token"), str("endpoint"), id);
    } else if (ev == "CALL_CREATE" || ev == "CALL_UPDATE") {
        // A DM / group call: if we are on its ringing list, somebody is calling us.
        std::string me;
        {
            std::lock_guard<std::mutex> l(state_.mutex());
            me = state_.me().id;
        }
        bool ringing = false;
        for (const djson::View& it : d["ringing"].items(256))
            if (it.isString() && !me.empty() && me == it.asString(djson::kMaxId)) ringing = true;
        const std::string ch = str("channel_id");
        std::string name = "Someone", callerId;
        bool group = false;
        {
            std::lock_guard<std::mutex> l(state_.mutex());
            if (const discord::Channel* c = state_.channel(ch)) {
                name = c->displayName();
                group = c->type == discord::CT_GroupDM;
                if (!c->recipients.empty()) callerId = c->recipients[0].id;
            }
        }
        std::lock_guard<std::mutex> l(callMu_);
        if (ringing && (!voice_ || voice_->info().channelId != ch)) { incoming_.channelId = ch; incoming_.callerName = name; incoming_.callerId = callerId; incoming_.group = group; }
        else if (incoming_.channelId == ch) incoming_ = voice::IncomingCall();
    } else if (ev == "CALL_DELETE") {
        std::lock_guard<std::mutex> l(callMu_);
        if (incoming_.channelId == str("channel_id")) incoming_ = voice::IncomingCall();
    } else if (ev == "STREAM_CREATE" || ev == "STREAM_SERVER_UPDATE") {
        // The answers to "watch this stream": its rtc server id first, then the token and endpoint of its voice server.
        {
            std::lock_guard<std::mutex> l(swMu_);
            if (sw_.key.empty() || str("stream_key") != sw_.key) return;
            if (ev == "STREAM_CREATE") {
                sw_.rtcServerId = str("rtc_server_id");
                sw_.rtcChannelId = str("rtc_channel_id");
            } else {
                sw_.token = str("token");
                sw_.endpoint = str("endpoint");
            }
            dcu::logf("[Stream] %s for %s", ev.c_str(), sw_.key.c_str());
        }
        tryStartStream();
    } else if (ev == "STREAM_DELETE") {
        std::lock_guard<std::mutex> l(swMu_);
        if (!sw_.key.empty() && str("stream_key") == sw_.key) {
            sw_.state = ui::StreamInfo::Failed;
            sw_.error = "The stream ended";
            sw_.key.clear();
            dcu::logf("[Stream] the stream was deleted by the server");
        }
    }
}

voice::CallInfo App::callInfo() { return voice_ ? voice_->info() : voice::CallInfo(); }

voice::IncomingCall App::incomingCall() {
    std::lock_guard<std::mutex> l(callMu_);
    return incoming_;
}

void App::startCall(const std::string& channelId) {
    std::string guildId, me;
    bool dm = false;
    {
        std::lock_guard<std::mutex> l(state_.mutex());
        me = state_.me().id;
        if (const discord::Channel* c = state_.channel(channelId)) { guildId = c->guildId; dm = c->isDm(); }
    }
    { std::lock_guard<std::mutex> l(callMu_); voiceSelfId_ = me; incoming_ = voice::IncomingCall(); }
    if (sfx_) sfx_->releaseDevice();   // the call opens the speakers itself: let go of them first (UI thread)
    callGuardFrames_ = 240;
    post([this, guildId, channelId, dm] {
        initVoice();
        voice_->setVideoEnabled(videoPref());
        voice_->join(guildId, channelId);
        applyVoicePrefs();
        if (dm) api_.ringCall(channelId);   // a DM call only rings the others once we are in it
    });
}

void App::answerCall(bool accept) {
    voice::IncomingCall in;
    std::string me;
    {
        std::lock_guard<std::mutex> l(state_.mutex());
        me = state_.me().id;
    }
    {
        std::lock_guard<std::mutex> l(callMu_);
        in = incoming_;
        incoming_ = voice::IncomingCall();
        voiceSelfId_ = me;
    }
    if (!in.ringing()) return;
    if (sfx_) { sfx_->stopRingtone(); if (accept) sfx_->releaseDevice(); }
    if (accept) callGuardFrames_ = 240;
    post([this, accept, in] {
        if (accept) { initVoice(); voice_->setVideoEnabled(videoPref()); voice_->join("", in.channelId); applyVoicePrefs(); }
        else api_.stopRinging(in.channelId);
    });
}

void App::endCall() {
    post([this] { if (voice_) voice_->leave(); });
}

void App::setCallMuted(bool muted) { if (voice_) voice_->setMuted(muted); }
void App::setCallDeafened(bool deafened) { if (voice_) voice_->setDeafened(deafened); }

// The GamePad's camera, sent into the call. The button only exists when the build has the x264 encoder (see CMakeLists.txt).
bool App::cameraAvailable() { return voice::VoiceClient::cameraAvailable(); }
bool App::cameraOn() { return voice_ && voice_->cameraOn(); }
void App::setCallCamera(bool on) { if (voice_) voice_->setCameraOn(on); }
std::string App::cameraStatus() { return voice_ ? voice_->cameraStatus() : std::string(); }

// Mic and output volume, echo cancelling and everybody's own volume. Called right after a join (the settings have to be in place for
// the first packet) and whenever one of them changes during a call.
void App::applyPlugins() {
    std::map<std::string, bool> on;
    {
        std::lock_guard<std::mutex> sl(setMu_);
        on = settings_.plugins;
    }
    plugins_.restore(on);
}

void App::applyVoicePrefs() {
    if (!voice_) return;
    Settings snap;
    {
        std::lock_guard<std::mutex> sl(setMu_);
        snap = settings_;
    }
    voice::Engine& e = voice_->engine();
    e.setMicGainPercent(snap.micVolume);
    e.setMasterVolumePercent(snap.outputVolume);
    e.setEchoCancel(snap.echoCancel);
    voice_->setBadNetwork(snap.badNetwork);
    if (stream_) stream_->setBadNetwork(snap.badNetwork);
    for (const auto& kv : snap.userVolume) voice_->setUserGain(kv.first, kv.second, snap.mutedFor(kv.first));
    for (const std::string& u : snap.userMuted) voice_->setUserGain(u, snap.volumeOf(u), true);
}

int App::userVolume(const std::string& userId) {
    std::lock_guard<std::mutex> sl(setMu_);
    return settings_.volumeOf(userId);
}

bool App::userMuted(const std::string& userId) {
    std::lock_guard<std::mutex> sl(setMu_);
    return settings_.mutedFor(userId);
}

void App::setUserVolume(const std::string& userId, int percent) {
    bool muted;
    int vol;
    {
        std::lock_guard<std::mutex> sl(setMu_);
        settings_.setVolumeOf(userId, percent);
        vol = settings_.volumeOf(userId);
        muted = settings_.mutedFor(userId);
    }
    markSettingsDirty();
    if (voice_) voice_->setUserGain(userId, vol, muted);
}

void App::setUserMuted(const std::string& userId, bool muted) {
    int vol;
    {
        std::lock_guard<std::mutex> sl(setMu_);
        settings_.setMutedFor(userId, muted);
        vol = settings_.volumeOf(userId);
    }
    markSettingsDirty();
    if (voice_) voice_->setUserGain(userId, vol, muted);
}

void App::setStreaming(bool on) {
    (void)on;   // there is no screen capture / video encoder yet: the UI says so, nothing to do here
    dcu::logf("ui: going live was asked for, not available yet");
}

ui::Prefs App::prefs() {
    std::lock_guard<std::mutex> sl(setMu_);
    ui::Prefs p;
    p.notifyMessages = settings_.notifyMessages;
    p.soundNotification = settings_.soundNotification;
    p.soundRingtone = settings_.soundRingtone;
    p.soundVolume = settings_.soundVolume;
    p.micVolume = settings_.micVolume;
    p.outputVolume = settings_.outputVolume;
    p.echoCancel = settings_.echoCancel;
    p.receiveVideo = settings_.receiveVideo;
    p.badNetwork = settings_.badNetwork;
    p.plugins = settings_.plugins;
    p.allowPlaintextToken = settings_.allowPlaintextToken;
    p.markReadOnDiscord = settings_.markReadOnDiscord;
    p.checkUpdates = settings_.checkUpdates;
    p.ledMessage = settings_.ledMessage;
    p.ledMessagePreset = settings_.ledMessagePreset;
    p.ledCall = settings_.ledCall;
    p.ledCallPreset = settings_.ledCallPreset;
    p.ledHw = settings_.ledHw;
    p.ledCustom = settings_.ledCustom;
    return p;
}

void App::setPrefs(const ui::Prefs& p) {
    bool plaintextChanged = false;
    {
        std::lock_guard<std::mutex> sl(setMu_);
        settings_.notifyMessages = p.notifyMessages;
        settings_.soundNotification = p.soundNotification;
        settings_.soundRingtone = p.soundRingtone;
        settings_.soundVolume = std::max(0, std::min(100, p.soundVolume));
        settings_.micVolume = std::max(0, std::min(300, p.micVolume));
        settings_.outputVolume = std::max(0, std::min(300, p.outputVolume));
        settings_.echoCancel = p.echoCancel;
        settings_.receiveVideo = p.receiveVideo;
        settings_.badNetwork = p.badNetwork;
        settings_.plugins = p.plugins;
        plaintextChanged = settings_.allowPlaintextToken != p.allowPlaintextToken;
        settings_.allowPlaintextToken = p.allowPlaintextToken;
        settings_.markReadOnDiscord = p.markReadOnDiscord;
        settings_.checkUpdates = p.checkUpdates;
        settings_.ledMessage = p.ledMessage;
        settings_.ledMessagePreset = std::max(0, std::min(led::kPresetCount - 1, p.ledMessagePreset));
        settings_.ledHw.arg = std::max(0, std::min(1, p.ledHw.arg));
        for (int k = 0; k < 3; k++) settings_.ledHw.pattern[k] = std::max(0, std::min(led::kHwPatternMax, p.ledHw.pattern[k]));
        settings_.ledCall = p.ledCall;
        settings_.ledCallPreset = std::max(0, std::min(led::kPresetCount - 1, p.ledCallPreset));
        settings_.ledCustom = led::clamped(p.ledCustom);
    }
    if (plaintextChanged) {
        // Turning the opt-in on writes the login out now; turning it off wipes the plain-text copy.
        std::lock_guard<std::mutex> l(accMu_);
        if (storage_) {
            storage_->setAllowPlaintext(p.allowPlaintextToken);
            if (p.allowPlaintextToken) saveAccountsLocked();
            else storage_->purgePlaintext();
        }
    }
    if (sfx_) sfx_->setVolume(p.soundVolume);
    applyVoicePrefs();
    applyPlugins();
    markSettingsDirty();
}

void App::userActive() { homeLed_.acknowledge(nettime::nowMs()); }

void App::ledPreview(const led::Pattern& p) { homeLed_.preview(p, nettime::nowMs(), 4000); }

void App::ledPreviewPreset(int preset) { homeLed_.previewPreset(preset, nettime::nowMs(), 4000); }

void App::ledShutdown() { homeLed_.shutdown(); }

void App::testSound(bool ringtone) {
    if (!sfx_ || callGuardFrames_ > 0) return;
    if (ringtone) sfx_->previewRingtone();
    else sfx_->playNotification();
}

bool App::takeNotice(ui::Notice& out) {
    std::lock_guard<std::mutex> l(uiMu_);
    if (notices_.empty()) return false;
    out = notices_.front();
    notices_.pop_front();
    return true;
}

// Gateway thread. A new message is worth a banner (and a ding) when it is for us: a DM, a group DM, a mention or a reply to us,
// written by somebody else, in a channel we are not looking at.
void App::maybeNotify(const discord::Change& c) {
    ui::Notice n;
    bool wanted = false;
    {
        std::lock_guard<std::mutex> sl(setMu_);
        wanted = settings_.notifyMessages;
    }
    if (!wanted) return;
    {
        std::lock_guard<std::mutex> l(state_.mutex());
        const discord::Message* found = nullptr;
        if (const auto* msgs = state_.messages(c.channelId))
            for (auto it = msgs->rbegin(); it != msgs->rend(); ++it)
                if (it->id == c.messageId) { found = &*it; break; }
        if (!found) return;
        const discord::Message& m = *found;
        if (m.author.id == state_.me().id || m.isSystem()) return;
        if (c.channelId == state_.activeChannel()) return;
        const discord::Channel* ch = state_.channel(c.channelId);
        if (!ch) return;
        if (!ch->isDm() && !state_.mentionsMe(m)) return;
        n.user = m.author;
        n.channelId = c.channelId;
        if (ch->isDm()) n.title = ch->type == discord::CT_GroupDM ? m.author.display() + "  -  " + ch->displayName() : m.author.display();
        else {
            const discord::Guild* g = state_.guild(ch->guildId);
            n.title = "#" + ch->name + (g ? "  -  " + g->name : std::string());
        }
        n.body = m.text.empty() ? (m.attachments.empty() ? std::string("(message)") : std::string("sent an attachment")) : m.text;
        if (n.body.size() > 140) { n.body.resize(137); n.body += "..."; }
    }
    {
        std::lock_guard<std::mutex> l(uiMu_);
        if (notices_.size() >= 4) notices_.pop_front();
        notices_.push_back(n);
    }
    dingRequests_++;
    ledNotifies_++;
}

// UI thread, once a frame: the ringtone follows what is ringing, a ding plays when one was asked for, the speakers are let go of when
// quiet, and a settings change that was waiting for a calm moment is written.
void App::sfxPump() {
    if (callGuardFrames_ > 0) callGuardFrames_--;
    if (sfx_) {
        Settings snap;
        {
            std::lock_guard<std::mutex> sl(setMu_);
            snap.soundRingtone = settings_.soundRingtone;
            snap.soundNotification = settings_.soundNotification;
            snap.statusMode = settings_.statusMode;
        }
        const bool dnd = discord::normalizeStatus(snap.statusMode) == discord::MyStatus::DoNotDisturb;   // Do Not Disturb: no sounds
        const bool engineBusy = voice::Engine::instance().active();
        const bool speakersFree = engineBusy || callGuardFrames_ == 0;
        bool ring;
        {
            std::lock_guard<std::mutex> l(callMu_);
            ring = incoming_.ringing();
        }
        ring = ring && snap.soundRingtone && !dnd && !(voice_ && voice_->inCall());
        if (ring && !sfx_->ringing() && speakersFree) sfx_->startRingtone();
        else if (!ring && sfx_->ringing()) sfx_->stopRingtone();
        const int dings = dingRequests_.exchange(0);
        if (dings > 0 && snap.soundNotification && !dnd && speakersFree) sfx_->playNotification();
        sfx_->tick();
    }
    {   // acks that were waiting for a burst of messages to end
        std::vector<std::string> due;
        {
            std::lock_guard<std::mutex> l(ackMu_);
            const long long now = nettime::nowMs();
            for (auto it = ackDue_.begin(); it != ackDue_.end();) {
                if (it->second <= now) { due.push_back(it->first); it = ackDue_.erase(it); } else ++it;
            }
        }
        for (const std::string& id : due) sendAcks(state_.markRead(id));
    }
    {   // the Home button LED
        if (!ledSinkSet_ && ledFn) { homeLed_.setSink(ledFn); ledSinkSet_ = true; }
        LedConfig lc;
        int mode;
        led::HwConfig ledHw;
        {
            std::lock_guard<std::mutex> sl(setMu_);
            lc.message = settings_.ledMessage;
            lc.messagePreset = settings_.ledMessagePreset;
            lc.call = settings_.ledCall;
            lc.callPreset = settings_.ledCallPreset;
            lc.custom = settings_.ledCustom;
            mode = settings_.statusMode;
            ledHw = settings_.ledHw;
        }
        if (ledHwFn) ledHwFn(ledHw);
        homeLed_.setConfig(lc);
        const long long now = nettime::nowMs();
        const bool dnd = discord::normalizeStatus(mode) == discord::MyStatus::DoNotDisturb;
        if (ledNotifies_.exchange(0) > 0 && !dnd) homeLed_.notify(now);
        bool ringing;
        {
            std::lock_guard<std::mutex> l(callMu_);
            ringing = incoming_.ringing();
        }
        ringing = ringing && !(voice_ && voice_->inCall());
        homeLed_.update(now, ringing, dnd);
    }
    int left = settingsDirtyFrames_.load();
    if (left > 0 && settingsDirtyFrames_.compare_exchange_strong(left, left - 1) && left == 1) saveSettings();
}

void App::saveSettings() {
    makeDirs(cfg_.dataDir);
    std::lock_guard<std::mutex> sl(setMu_);
    app::saveSettings(cfg_.dataDir + "/settings.json", settings_);
}

bool App::presenceEnabled() {
    std::lock_guard<std::mutex> sl(setMu_);
    return settings_.showPresence;
}

void App::setPresenceEnabled(bool on) {
    {
        std::lock_guard<std::mutex> sl(setMu_);
        settings_.showPresence = on;
    }
    saveSettings();
    dcu::logf("settings: console icon on the profile switched %s (applies to the next connection: connecting again now)", on ? "on" : "off");
    reconnect();   // the icon is part of IDENTIFY, so it only changes with a new connection
}

std::vector<std::string> App::recentEmoji() {
    std::lock_guard<std::mutex> sl(setMu_);
    return settings_.recentEmoji;
}

void App::useEmoji(const std::string& emoji) {
    {
        std::lock_guard<std::mutex> sl(setMu_);
        settings_.useEmoji(emoji);
    }
    saveSettings();
}

// ====================================================================================================================
// video: cameras on the call connection, one Go Live stream on its own connection
// ====================================================================================================================

bool App::videoPref() {
    std::lock_guard<std::mutex> sl(setMu_);
    return settings_.receiveVideo;
}

std::vector<ui::CameraInfo> App::cameras() {
    std::vector<ui::CameraInfo> out;
    if (!voice_) return out;
    for (const voice::VoiceClient::VideoSource& s : voice_->videoSources()) {
        ui::CameraInfo c;
        c.userId = s.userId;
        c.watching = s.watching;
        c.status = s.status;
        c.w = s.width;
        c.h = s.height;
        out.push_back(c);
    }
    return out;
}

void App::watchCameras(const std::vector<std::string>& userIds) {
    watchedCams_ = userIds;
    if (voice_) voice_->setWatchedCameras(userIds);
}

bool App::cameraView(const std::string& userId, ui::VideoView& out) {
    const auto it = videoTex_.find("cam:" + userId);
    if (it == videoTex_.end() || it->second.tex == 0) return false;
    out.tex = it->second.tex;
    out.w = it->second.w;
    out.h = it->second.h;
    out.ageMs = (int)(nettime::nowMs() - it->second.lastMs);
    return true;
}

bool App::selfCameraView(ui::VideoView& out) {
    const auto it = videoTex_.find("self");
    if (it == videoTex_.end() || it->second.tex == 0) return false;
    out.tex = it->second.tex;
    out.w = it->second.w;
    out.h = it->second.h;
    out.ageMs = (int)(nettime::nowMs() - it->second.lastMs);
    return true;
}

bool App::streamView(ui::VideoView& out) {
    const auto it = videoTex_.find("stream");
    if (it == videoTex_.end() || it->second.tex == 0) return false;
    out.tex = it->second.tex;
    out.w = it->second.w;
    out.h = it->second.h;
    out.ageMs = (int)(nettime::nowMs() - it->second.lastMs);
    return true;
}

ui::StreamInfo App::streamInfo() {
    ui::StreamInfo si;
    std::lock_guard<std::mutex> l(swMu_);
    si.state = sw_.state;
    si.streamerId = sw_.streamerId;
    si.error = sw_.error;
    const auto it = videoTex_.find("stream");
    if (it != videoTex_.end()) { si.w = it->second.w; si.h = it->second.h; }
    return si;
}

// UI thread. Ask Discord to let us watch somebody's screen; the rest happens as its answers arrive (STREAM_CREATE, then
// STREAM_SERVER_UPDATE) and the stream connection comes up. "" stops watching.
void App::watchStream(const std::string& streamerId) {
    std::string oldKey;
    {
        std::lock_guard<std::mutex> l(swMu_);
        oldKey = sw_.key;
        sw_ = StreamWatch();
    }
    if (!oldKey.empty()) {
        std::lock_guard<std::mutex> l(gwOutMu_);
        if (gwOut_.size() < 32) gwOut_.push_back(voice::proto::streamDelete(oldKey));
    }
    if (stream_) { post([this] { if (stream_) stream_->leave(); }); }
    if (streamerId.empty()) return;

    const voice::CallInfo ci = voice_ ? voice_->info() : voice::CallInfo();
    if (ci.state != voice::CallState::Active) return;
    const std::string key = voice::proto::streamKey(ci.guildId, ci.channelId, streamerId);
    {
        std::lock_guard<std::mutex> l(swMu_);
        sw_.state = ui::StreamInfo::Starting;
        sw_.key = key;
        sw_.streamerId = streamerId;
        sw_.startedMs = nettime::nowMs();
    }
    {
        std::lock_guard<std::mutex> l(gwOutMu_);
        if (gwOut_.size() < 32) gwOut_.push_back(voice::proto::streamWatch(key));
    }
    dcu::logf("[Stream] asking to watch %s", key.c_str());
}

void App::initStream() {
    if (stream_) return;
    voice::VoiceHooks h;
    h.selfUserId = [this] {
        std::lock_guard<std::mutex> l(callMu_);
        return voiceSelfId_;
    };
    h.makeTransport = [] {
        auto ws = std::make_unique<net::WsClient>();
        ws->setExtraHeaders("User-Agent: " + dcu::userAgent() + "\r\n");
        return std::unique_ptr<net::ITransport>(std::move(ws));
    };
    h.makeUdp = [] { return std::unique_ptr<net::IUdp>(new net::UdpSocket()); };
    h.nowMs = [] { return (int64_t)nettime::nowMs(); };
    h.log = [](const std::string& s) { dcu::logf("%s", s.c_str()); };
    stream_.reset(new voice::VoiceClient(h));   // no audio device, no gateway: it only receives video
    stream_->setVideoEnabled(true);
    stream_->setVideoMaxWidth(640);
    { std::lock_guard<std::mutex> sl(setMu_); stream_->setBadNetwork(settings_.badNetwork); }
}

// Gateway thread: both answers are in, open the stream connection (on the REST thread: connecting blocks).
void App::tryStartStream() {
    voice::VoiceClient::StreamTarget t;
    {
        std::lock_guard<std::mutex> l(swMu_);
        if (sw_.connectStarted || sw_.key.empty() || sw_.rtcServerId.empty() || sw_.token.empty() || sw_.endpoint.empty()) return;
        sw_.connectStarted = true;
        t.streamerId = sw_.streamerId;
        t.serverId = sw_.rtcServerId;
        t.channelId = sw_.rtcChannelId.empty() ? sw_.rtcServerId : sw_.rtcChannelId;
        t.endpoint = sw_.endpoint;
        t.token = sw_.token;
    }
    post([this, t]() mutable {
        t.sessionId = voice_ ? voice_->sessionId() : std::string();
        initStream();
        stream_->joinStream(t);
    });
}

void App::uploadVideo(const std::string& key, const video::Picture& p) {
    if (p.width <= 0 || p.height <= 0 || p.rgba.size() < (size_t)p.width * (size_t)p.height * 4) return;
    VideoTex& t = videoTex_[key];
    if (t.tex != 0 && (t.w != p.width || t.h != p.height)) {   // a different size: a new texture
        if (imageRelease) imageRelease(t.tex);
        t.tex = 0;
    }
    if (t.tex == 0) {
        if (imageUpload) t.tex = imageUpload(p.rgba.data(), p.width, p.height);
        t.w = p.width;
        t.h = p.height;
    } else if (imageUpdate) {
        imageUpdate(t.tex, p.rgba.data(), p.width, p.height);
    }
    t.lastMs = nettime::nowMs();
}

// UI thread, once a frame.
void App::pumpVideo() {
    const bool inCall = voice_ && voice_->info().state != voice::CallState::Idle;
    if (!inCall) {
        bool had;
        { std::lock_guard<std::mutex> l(swMu_); had = !sw_.key.empty() || sw_.state != ui::StreamInfo::None; }
        if (had) watchStream("");
        if (!watchedCams_.empty()) watchedCams_.clear();
    }
    video::Picture p;
    std::set<std::string> live;
    if (voice_) {
        for (const std::string& id : watchedCams_) {
            live.insert("cam:" + id);
            if (voice_->takeCameraPicture(id, p)) uploadVideo("cam:" + id, p);
        }
    }
    if (voice_ && voice_->cameraOn()) {   // our own tile
        live.insert("self");
        if (voice_->takeSelfPicture(p)) uploadVideo("self", p);
    }
    // the stream: its progress, and its pictures
    std::string streamer;
    ui::StreamInfo::State st;
    int64_t started;
    {
        std::lock_guard<std::mutex> l(swMu_);
        streamer = sw_.streamerId;
        st = sw_.state;
        started = sw_.startedMs;
    }
    if (st == ui::StreamInfo::Starting || st == ui::StreamInfo::Watching) {
        live.insert("stream");
        if (stream_ && stream_->streamMode()) {
            const voice::CallState cs = stream_->info().state;
            std::lock_guard<std::mutex> l(swMu_);
            if (cs == voice::CallState::Active && sw_.state == ui::StreamInfo::Starting) { sw_.state = ui::StreamInfo::Watching; dcu::logf("[Stream] connected"); }
            else if (cs == voice::CallState::Failed) { sw_.state = ui::StreamInfo::Failed; sw_.error = stream_->info().error; }
            else if (cs == voice::CallState::Idle && sw_.connectStarted && sw_.state == ui::StreamInfo::Watching) { sw_.state = ui::StreamInfo::Failed; sw_.error = "The stream connection closed"; }
        }
        if (stream_ && stream_->takeCameraPicture(streamer, p)) uploadVideo("stream", p);
        std::lock_guard<std::mutex> l(swMu_);
        if (sw_.state == ui::StreamInfo::Starting && !sw_.connectStarted && nettime::nowMs() - started > 15000) {
            sw_.state = ui::StreamInfo::Failed;
            sw_.error = "Discord did not start the stream";
            if (!sw_.key.empty()) { std::lock_guard<std::mutex> gl(gwOutMu_); if (gwOut_.size() < 32) gwOut_.push_back(voice::proto::streamDelete(sw_.key)); }
            sw_.key.clear();
        }
    }
    for (auto it = videoTex_.begin(); it != videoTex_.end();) {   // textures of sources nobody watches any more go back to the GPU
        if (live.count(it->first)) { ++it; continue; }
        if (it->second.tex != 0 && imageRelease) imageRelease(it->second.tex);
        it = videoTex_.erase(it);
    }
}

} // namespace app
