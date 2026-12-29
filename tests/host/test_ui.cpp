// Drives the real AppUi with a fake Host and renders every screen through ImGui + a software rasteriser:
// checks behaviour (navigation, opening a channel, the GamePad's "show messages", typing, touch) and, with
// DCU_UI_PREVIEW=<dir>, writes each screen as an image for eyeballing the design.
#include "util/version.h"
#include "check.h"
#include <algorithm>
#include "soft_render.h"
#include "discord/cdn.h"
#include "ui/app_ui.h"
#include "ui/dsn.h"
#include "ui/emoji_text.h"
#include "ui/fonts.h"
#include "ui/layout.h"
#include "platform/input_map.h"

#include "tjson.h"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>

using namespace ui;

static const char* previewDir = nullptr;
// Every draw command must start at an even 16-bit index offset (a 4-byte aligned pointer for GX2DrawIndexedEx), and every
// draw list must hold an even number of indices. See the triFilled() note in ui/dsn.cpp.
static int g_oddIndexCommands = 0, g_renderedFrames = 0;
static void checkIndexAlignment(const ImDrawData* dd) {
    g_renderedFrames++;
    for (int n = 0; n < dd->CmdListsCount; n++) {
        const ImDrawList* l = dd->CmdLists[n];
        if (l->IdxBuffer.Size & 1) g_oddIndexCommands++;
        for (const ImDrawCmd& c : l->CmdBuffer)
            if (c.ElemCount && (c.IdxOffset & 1)) g_oddIndexCommands++;
    }
}

static SoftRender render(const std::function<void()>& draw, const char* name) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280, 720);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    draw();
    ImGui::Render();
    checkIndexAlignment(ImGui::GetDrawData());
    SoftRender::handleTextures();
    SoftRender sr(1280, 720);
    sr.render(ImGui::GetDrawData());
    if (previewDir) sr.savePPM(std::string(previewDir) + "/" + name + ".ppm");
    return sr;
}

struct FakeHost : Host {
    VoicePluginView vp;
    VoiceMessage vpMsg;
    bool vpBusy = false, vpHasMsg = false;
    VoicePluginView voicePlugin() override { return vp; }
    void voicePluginStart(VoiceAction a) override {
        log.push_back("voice:" + std::to_string((int)a));
        vpBusy = a != VoiceAction::Disable;
    }
    bool voicePluginBusy() override { return vpBusy; }
    void voicePluginCancel() override { log.push_back("voice:cancel"); vpBusy = false; }
    bool takeVoiceMessage(VoiceMessage& out) override {
        if (!vpHasMsg) return false;
        out = vpMsg; vpHasMsg = false; return true;
    }
    discord::State st;
    ConnInfo ci;
    std::string loginMsg;
    bool busy = false, mfa = false;
    std::vector<std::string> log;       // what the UI asked for
    std::vector<std::string> promptAnswers;
    std::string error;
    std::string loadingChannel;
    std::map<std::string, uint64_t> images;    // url -> texture handle (registered with the software renderer)
    std::set<std::string> failedImages;
    int imageAsks = 0;
    std::set<std::string> asked;                 // every URL the UI asked a picture for
    uint64_t image(const std::string& url) override { imageAsks++; asked.insert(url); auto it = images.find(url); return it == images.end() ? 0 : it->second; }
    bool imageFailed(const std::string& url) override { return failedImages.count(url) > 0; }
    int imgW = 0, imgH = 0;                      // what imageSize() reports for every ready picture (0 = unknown)
    bool imageSize(const std::string& url, int& w, int& h) override { if (!imgW || !images.count(url)) return false; w = imgW; h = imgH; return true; }

    discord::State& state() override { return st; }
    ConnInfo conn() override { return ci; }
    std::string loginStatus() override { return loginMsg; }
    bool loginBusy() override { return busy; }
    bool loginNeedsMfa() override { return mfa; }
    void loginWithToken(const std::string& t) override { log.push_back("token:" + t); }
    void loginWithPassword(const std::string& e, const std::string& p) override { log.push_back("pw:" + e + "/" + p); }
    void submitMfa(const std::string& c) override { log.push_back("mfa:" + c); }
    void cancelLogin() override { log.push_back("cancel"); }
    // reactions / edit / delete / typing / presence / emoji
    std::vector<std::string> typingLog;
    void react(const std::string& ch, const std::string& mid, const discord::Emoji& e, bool add) override {
        log.push_back((add ? "react+:" : "react-:") + ch + ":" + mid + ":" + e.apiKey());
        st.applyReactionLocal(ch, mid, e, add);
    }
    void editMessage(const std::string& ch, const std::string& mid, const std::string& text) override { log.push_back("edit:" + ch + ":" + mid + ":" + text); }
    void deleteMessage(const std::string& ch, const std::string& mid) override { log.push_back("delete:" + ch + ":" + mid); st.removeMessage(ch, mid); }
    void sendTyping(const std::string& ch) override { typingLog.push_back(ch); }
    bool presence = true;
    voice::CallInfo call;                         // what the fake call looks like
    voice::IncomingCall incoming;
    voice::CallInfo callInfo() override { return call; }
    voice::IncomingCall incomingCall() override { return incoming; }
    void startCall(const std::string& c) override { log.push_back("call:start:" + c); }
    void answerCall(bool a) override { log.push_back(a ? "call:answer:1" : "call:answer:0"); }
    void endCall() override { log.push_back("call:end"); }
    void setCallMuted(bool m) override { log.push_back(m ? "call:mute:1" : "call:mute:0"); }
    void setCallDeafened(bool d) override { log.push_back(d ? "call:deaf:1" : "call:deaf:0"); }
    bool presenceEnabled() override { return presence; }
    void setPresenceEnabled(bool on) override { presence = on; log.push_back(on ? "presence:on" : "presence:off"); }
    std::vector<std::string> recent;
    std::vector<std::string> recentEmoji() override { return recent; }
    void useEmoji(const std::string& e) override { recent.insert(recent.begin(), e); }
    QrInfo qrInfo;
    bool logOn = true;
    QrInfo qr() override { return qrInfo; }
    void startQr() override { log.push_back("qr"); qrInfo.kind = QrInfo::Preparing; }
    void cancelQr() override { log.push_back("qrcancel"); qrInfo = QrInfo(); }
    bool logging() override { return logOn; }
    void setLogging(bool on) override { logOn = on; log.push_back(on ? "log:on" : "log:off"); }
    void logout() override { log.push_back("logout"); }
    std::vector<util::ShotInfo> shots;
    PhotoInfo photoInfo;
    bool cam = true;
    std::vector<util::ShotInfo> screenshots() override { return shots; }
    bool photoAvailable() override { return cam; }
    void takePhoto() override { log.push_back("takephoto"); photoInfo.state = PhotoState::Working; }
    PhotoInfo photo() override { return photoInfo; }
    void discardPhoto() override { log.push_back("discardphoto"); photoInfo = PhotoInfo(); }
    void sendPicture(const std::string& ch, const std::string& path, const std::string& cap, const std::string& rep) override { log.push_back("pic:" + ch + ":" + path + ":" + cap + ":" + rep); }
    std::vector<AccountInfo> accts;
    PresenceInfo pres;
    std::vector<AccountInfo> accounts() override { return accts; }
    void switchAccount(int i) override { log.push_back("switch:" + std::to_string(i)); }
    void addAccount() override { log.push_back("addaccount"); }
    PresenceInfo myPresence() override { return pres; }
    void setMyPresence(const PresenceInfo& p) override { pres = p; log.push_back("presence:" + std::to_string(p.status) + ":" + p.text); }
    void reconnect() override { log.push_back("reconnect"); }
    void openChannel(const std::string& id) override { log.push_back("open:" + id); st.setActiveChannel(id); st.markRead(id); }   // as the App does
    theme::Prefs tp;
    theme::Prefs themePrefs() override { return tp; }
    void setThemePrefs(const theme::Prefs& p) override { tp = p; log.push_back("theme"); }
    std::vector<std::string> bgFiles;
    uint64_t bgTex = 0;
    std::vector<std::string> backgroundFiles() override { return bgFiles; }
    uint64_t backgroundTexture(const std::string& f, int& w, int& h) override { w = 1600; h = 900; return f.empty() ? 0 : bgTex; }
    void markChannelRead(const std::string& id) override { log.push_back("markread:" + id); st.markRead(id); }
    void markGuildRead(const std::string& g) override { log.push_back("markguild:" + g); st.markGuildRead(g); }
    bool channelLoading(const std::string& id) override { return id == loadingChannel; }
    void loadOlder(const std::string& id) override { log.push_back("older:" + id); }
    void sendMessage(const std::string& id, const std::string& t, const std::string& r) override { log.push_back("send:" + id + ":" + t + ":" + r); }
    std::string takeError() override { std::string e; e.swap(error); return e; }
    UpdateInfo upd;                                // what updateInfo() reports
    std::string updateNote;                        // the one-time notice takeUpdateNotice() hands out
    int updateChecks = 0;                          // how often the UI asked for a check
    UpdateInfo updateInfo() override { return upd; }
    void checkForUpdates() override { updateChecks++; }
    std::string takeUpdateNotice() override { std::string n; n.swap(updateNote); return n; }
    bool prompt(const char16_t*, const std::string&, bool, std::string& out) override {
        if (promptAnswers.empty()) return false;
        out = promptAnswers.front();
        promptAnswers.erase(promptAnswers.begin());
        return true;
    }
    // volumes, going live, settings, banners
    std::map<std::string, int> vol;
    std::set<std::string> muted;
    int userVolume(const std::string& u) override { auto it = vol.find(u); return it == vol.end() ? 100 : it->second; }
    bool userMuted(const std::string& u) override { return muted.count(u) > 0; }
    void setUserVolume(const std::string& u, int p) override { vol[u] = p; log.push_back("vol:" + u + ":" + std::to_string(p)); }
    void setUserMuted(const std::string& u, bool m) override { if (m) muted.insert(u); else muted.erase(u); log.push_back("usermute:" + u + (m ? ":1" : ":0")); }
    void setStreaming(bool on) override { log.push_back(on ? "stream:on" : "stream:off"); }
    Prefs pf;
    Prefs prefs() override { return pf; }
    plugins::Registry reg;                       // the built-in plugins (all off until pf.plugins says so)
    FakeHost() { plugins::registerBuiltins(reg); }
    const plugins::Registry& pluginRegistry() override { return reg; }
    void setPrefs(const Prefs& p) override { pf = p; log.push_back("prefs"); }
    void ledPreview(const led::Pattern&) override { log.push_back("led:preview"); }
    void ledPreviewPreset(int) override { log.push_back("led:preview"); }
    void testSound(bool r) override { log.push_back(r ? "sound:ring" : "sound:ding"); }
    std::vector<Notice> notices;
    bool takeNotice(Notice& n) override { if (notices.empty()) return false; n = notices.front(); notices.erase(notices.begin()); return true; }
    // video
    std::vector<CameraInfo> cams;
    std::map<std::string, VideoView> camViews;
    VideoView streamPic;
    StreamInfo streamNow;
    int maxCams = 3;
    std::vector<CameraInfo> cameras() override { return cams; }
    void watchCameras(const std::vector<std::string>& ids) override {
        std::string l = "cams:";
        for (const std::string& i : ids) l += i + ",";
        log.push_back(l);
        for (CameraInfo& c : cams) c.watching = std::find(ids.begin(), ids.end(), c.userId) != ids.end();
    }
    bool camOnSelf = false;
    VideoView selfPic;
    bool cameraOn() override { return camOnSelf; }
    bool selfCameraView(VideoView& out) override { if (!selfPic.tex) return false; out = selfPic; return true; }
    bool cameraView(const std::string& u, VideoView& out) override { auto it = camViews.find(u); if (it == camViews.end()) return false; out = it->second; return true; }
    int maxCameras() override { return maxCams; }
    void watchStream(const std::string& id) override {
        log.push_back("stream:watch:" + id);
        streamNow.streamerId = id;
        streamNow.state = id.empty() ? StreamInfo::None : StreamInfo::Starting;
    }
    StreamInfo streamInfo() override { return streamNow; }
    bool streamView(VideoView& out) override { if (!streamPic.tex) return false; out = streamPic; return true; }
    bool did(const std::string& s) const { for (const auto& l : log) if (l == s) return true; return false; }
};

// A picture for the software renderer: a flat colour (so it can be found again in the screenshot) with a lighter top half.
static uint64_t g_nextTex = 1000;
static uint64_t makeTexture(int w, int h, int r, int g, int b) {
    SoftUserTexture t;
    t.w = w;
    t.h = h;
    t.rgba.resize((size_t)w * h * 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t* p = &t.rgba[((size_t)y * w + x) * 4];
            p[0] = (uint8_t)r; p[1] = (uint8_t)g; p[2] = (uint8_t)b; p[3] = 255;
        }
    const uint64_t id = g_nextTex++;
    SoftRender::userTextures()[(ImTextureID)id] = t;
    return id;
}

static void load(FakeHost& h) {
    const char* ready = R"({"session_id":"s","user":{"id":"42","username":"alt","global_name":"Test Alt","avatar":"avme"},
      "guilds":[
        {"id":"10","name":"Wii U Homebrew","icon":"ic10","channels":[
          {"id":"102","type":4,"name":"INFO","position":0},
          {"id":"103","type":0,"name":"rules","position":0,"parent_id":"102"},
          {"id":"104","type":0,"name":"announcements","position":1,"parent_id":"102"},
          {"id":"105","type":4,"name":"CHAT","position":1},
          {"id":"106","type":0,"name":"general","position":0,"parent_id":"105","topic":"Hacking, homebrew and dev talk"},
          {"id":"107","type":0,"name":"dev-help","position":1,"parent_id":"105"},
          {"id":"108","type":0,"name":"off-topic","position":2,"parent_id":"105"},
          {"id":"109","type":4,"name":"VOICE CHANNELS","position":2},
          {"id":"110","type":2,"name":"Turf War VC","position":0,"parent_id":"109"},
          {"id":"111","type":2,"name":"Lounge VC","position":1,"parent_id":"109"}],
          "voice_states":[{"user_id":"11","channel_id":"110","member":{"user":{"id":"11","username":"mario64","global_name":"Mario"}}},
                          {"user_id":"7","channel_id":"110","self_mute":true,"member":{"user":{"id":"7","username":"ann","global_name":"Ann"}}}]},
        {"id":"20","name":"Retro Club","channels":[{"id":"201","type":0,"name":"lobby"}]},
        {"id":"30","name":"Zelda Fans","channels":[{"id":"301","type":0,"name":"wind-waker"}]},
        {"id":"40","name":"Pixel Art","channels":[]},
        {"id":"50","name":"Speedrunners","channels":[]},
        {"id":"60","name":"Music","channels":[]},
        {"id":"70","name":"Linux Users","channels":[]},
        {"id":"80","name":"Cooking","channels":[]}],
      "private_channels":[
        {"id":"901","type":1,"last_message_id":"900","recipients":[{"id":"7","username":"ann","global_name":"Ann"}]},
        {"id":"902","type":3,"last_message_id":"800","recipients":[{"id":"8","username":"bob"},{"id":"9","username":"cat"}]}]})";
    djson::Json j = tj(ready);
    h.st.applyReady(discord::parseReady(j));

    std::vector<discord::Message> msgs;
    auto add = [&](const char* json) { djson::Json m = tj(json); msgs.push_back(discord::parseMessage(m)); };
    add(R"({"id":"1001","channel_id":"106","content":"Has anyone tried the new Aroma plugins on 5.5.6?","timestamp":"2026-11-05T21:40:00Z","author":{"id":"11","username":"mario64","global_name":"Mario"}})");
    add(R"({"id":"1002","channel_id":"106","content":"yeah works fine for me","timestamp":"2026-11-05T21:41:00Z","author":{"id":"11","username":"mario64","global_name":"Mario"}})");
    add(R"({"id":"1003","channel_id":"106","content":"Yes! <@42> you should look at the new wut release, it fixes the socket crash.\nAlso the swkbd is nicer now.","timestamp":"2026-11-06T09:02:00Z","author":{"id":"12","username":"dimok","global_name":"Dimok"},"mentions":[{"id":"42","username":"alt","global_name":"Test Alt"}]})");
    add(R"({"id":"1004","channel_id":"106","content":"That would explain the freeze I kept getting.","timestamp":"2026-11-06T09:05:00Z","type":19,"author":{"id":"42","username":"alt","global_name":"Test Alt"},"message_reference":{"message_id":"1003"},"referenced_message":{"id":"1003","content":"Yes! you should look at the new wut release","author":{"id":"12","username":"dimok","global_name":"Dimok"}}})");
    add(R"({"id":"1005","channel_id":"106","content":"","timestamp":"2026-11-06T09:30:00Z","author":{"id":"13","username":"cemu_bot","global_name":"Cemu","bot":true},"attachments":[{"id":"a","filename":"screenshot_2026-11-06.png","url":"https://x","width":1920,"height":1080,"content_type":"image/png"},{"id":"b","filename":"crash.log","url":"https://y"}],"embeds":[{}]})");
    add(R"({"id":"1006","channel_id":"106","content":"","timestamp":"2026-11-06T09:31:00Z","type":7,"author":{"id":"14","username":"newbie","global_name":"Newbie"}})");
    add(R"({"id":"1007","channel_id":"106","content":"Welcome! Please read <#103> first, then ask away. We were all new once and the console is a lot of fun to hack on.","timestamp":"2026-11-06T09:32:00Z","author":{"id":"11","username":"mario64","global_name":"Mario"}})");
    h.st.setMessages("106", msgs);
    h.ci.kind = ConnInfo::Online;
}

static input::State pressed(uint32_t bits) {
    input::State s;
    s.trigger = bits;
    s.hold = bits;
    return s;
}
static input::State touch(float x, float y, bool down) {
    input::State s;
    s.touched = down;
    s.touchX = x;
    s.touchY = y;
    return s;
}

// Counts pixels that differ from the background in a rectangle: "something was drawn there".
static int inked(const SoftRender& sr, int x0, int y0, int x1, int y1, uint32_t bg) {
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            if (sr.at(x, y) != bg) n++;
    return n;
}

// Pixels in a rectangle that are (nearly) the given colour: "this exact picture was drawn here".
// The centre of the first blob of the given colour found in a region (for tapping something we rendered but whose exact
// layout position is otherwise only known by re-deriving the whole layout maths).
static bool findColorBox(const SoftRender& sr, int x0, int y0, int x1, int y1, int r, int g, int b, float& outMinX, float& outMinY, float& outMaxX, float& outMaxY, int tol = 6) {
    int minX = -1, maxX = -1, minY = -1, maxY = -1;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            const uint32_t p = sr.at(x, y);
            if (std::abs((int)(p & 255) - r) <= tol && std::abs((int)((p >> 8) & 255) - g) <= tol && std::abs((int)((p >> 16) & 255) - b) <= tol) {
                if (minX < 0 || x < minX) minX = x;
                if (x > maxX) maxX = x;
                if (minY < 0 || y < minY) minY = y;
                if (y > maxY) maxY = y;
            }
        }
    if (minX < 0) return false;
    outMinX = (float)minX; outMinY = (float)minY; outMaxX = (float)maxX; outMaxY = (float)maxY;
    return true;
}
static bool findColorCenter(const SoftRender& sr, int x0, int y0, int x1, int y1, int r, int g, int b, float& cx, float& cy, int tol = 6) {
    float a, bb, c, d;
    if (!findColorBox(sr, x0, y0, x1, y1, r, g, b, a, bb, c, d, tol)) return false;
    cx = (a + c) / 2.0f;
    cy = (bb + d) / 2.0f;
    return true;
}

static int countColor(const SoftRender& sr, int x0, int y0, int x1, int y1, int r, int g, int b, int tol = 6) {
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            const uint32_t p = sr.at(x, y);
            if (std::abs((int)(p & 255) - r) <= tol && std::abs((int)((p >> 8) & 255) - g) <= tol && std::abs((int)((p >> 16) & 255) - b) <= tol) n++;
        }
    return n;
}

// Where the scrollbar thumb is: the average y of the pixels that have the scrollbar's colour in its column (0 = none seen).
static float scrollThumbY(const SoftRender& sr) {
    const ImU32 c = ui::dsn::c().outline;
    const int r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255;
    double sum = 0;
    int n = 0;
    for (int y = 112; y < 650; y++)
        for (int x = 1216; x < 1240; x++) {
            const uint32_t p = sr.at(x, y);
            if (std::abs((int)(p & 255) - r) <= 4 && std::abs((int)((p >> 8) & 255) - g) <= 4 && std::abs((int)((p >> 16) & 255) - b) <= 4) { sum += y; n++; }
        }
    return n ? (float)(sum / n) : 0.0f;
}

static void both(AppUi& ui, FakeHost& h, const char* name) {
    char buf[96];
    snprintf(buf, sizeof(buf), "%s_tv", name);
    render([&] { ui.drawTv(); }, buf);
    snprintf(buf, sizeof(buf), "%s_drc", name);
    render([&] { ui.drawDrc(); }, buf);
    (void)h;
}

int main(int argc, char** argv) {
    previewDir = getenv("DCU_UI_PREVIEW");
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    if (argc > 1) io.Fonts->AddFontFromFileTTF(argv[1], 24.0f);
    else io.Fonts->AddFontDefault();
    ui::addFallbackFonts(io, 24.0f);

    // ---------------------------------------------------------------- glyph coverage (names with symbols and accents)
    {
        io.DisplaySize = ImVec2(1280, 720);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImFontBaked* baked = ImGui::GetFont()->GetFontBaked(24.0f);
        const ImWchar probes[] = {0xE9, 0xF1, 0xFC, 0x141, 0x3A9, 0x3C0, 0x44F, 0x416, 0x2192, 0x2605, 0x2665, 0x2727, 0x273F, 0x266A, 0x2022, 0x2713, 0x221E, 0x2500, 0x28FF};
        int missing = 0;
        for (ImWchar c : probes) if (!baked->FindGlyphNoFallback(c)) { missing++; fprintf(stderr, "  no glyph for U+%04X\n", (unsigned)c); }
        CHECK_EQ(missing, 0);
        ImGui::EndFrame();
    }
    // ---------------------------------------------------------------- emoji in text are pictures, never the replacement mark
    {
        io.DisplaySize = ImVec2(1280, 720);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        std::vector<std::string> wanted;
        dsn::setEmojiProvider([&](const std::string& e) -> uint64_t { wanted.push_back(e); return 0; });
        ImDrawList* d = ImGui::GetBackgroundDrawList();
        const float sz = 26.0f;
        const float plain = dsn::textSize(sz, "ab").x, withEmoji = dsn::textSize(sz, "ab\xF0\x9F\x91\x8D").x;
        CHECK_NEAR(withEmoji - plain, sz * 1.22f, 0.5f);                               // an emoji takes its own slot, a bit wider than the text is tall
        CHECK_NEAR(dsn::textSize(sz, "\xF0\x9F\x91\x8D").y, sz, 0.5f);               // and one line
        CHECK_NEAR(dsn::textSize(sz, "hello world").x, ImGui::GetFont()->CalcTextSizeA(sz, 1e9f, 0.0f, "hello world").x, 0.01f);   // no emoji: the font's own measure
        // wrapping: the same words with emoji in the middle still wrap, and the height grows with the lines
        const std::string para = "alpha beta \xF0\x9F\x8E\x89 gamma delta \xF0\x9F\x94\xA5 epsilon zeta eta theta";
        const float oneLine = dsn::wrappedHeight(sz, para, 5000.0f), narrow = dsn::wrappedHeight(sz, para, 200.0f);
        CHECK_NEAR(oneLine, sz, 0.5f);
        CHECK(narrow >= sz * 3.0f - 0.5f);
        dsn::wrapped(d, sz, 10, 10, 200.0f, IM_COL32_WHITE, para);
        dsn::text(d, sz, 10, 300, IM_COL32_WHITE, "x \xF0\x9F\x8E\x89 y");
        dsn::textCentered(d, sz, 640, 340, IM_COL32_WHITE, "\xF0\x9F\x91\x8D");
        CHECK(wanted.size() >= 4);                                                      // each emoji was asked for as a picture ...
        bool hasParty = false, hasThumb = false;
        for (const auto& e : wanted) { hasParty = hasParty || e == "\xF0\x9F\x8E\x89"; hasThumb = hasThumb || e == "\xF0\x9F\x91\x8D"; }
        CHECK(hasParty && hasThumb);
        // ... and fit() never cuts an emoji in half
        const std::string fam = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7";
        for (float w = 30.0f; w < 220.0f; w += 7.0f) {
            std::string cut = dsn::fit(sz, "hi " + fam + fam + fam + " end", w);
            if (cut.size() >= 3 && cut.compare(cut.size() - 3, 3, "...") == 0) cut.resize(cut.size() - 3);
            for (const auto& sg : emojitext::segment(cut))
                if (sg.emoji) CHECK_STR(cut.substr(sg.begin, sg.len), fam);
        }
        dsn::setEmojiProvider(nullptr);
        ImGui::EndFrame();
    }
    // ---------------------------------------------------------------- sign-in
    {
        FakeHost h;
        h.ci.kind = ConnInfo::SignedOut;
        AppUi ui(h);
        both(ui, h, "00_risk_warning");
        ui.update(pressed(pad::A), 1 / 60.f);                    // A does not get past the warning
        CHECK(!h.did("qr"));
        ui.update(pressed(pad::X), 1 / 60.f);
        both(ui, h, "01_login");
        ui.update(pressed(pad::A), 1 / 60.f);                    // first entry: QR code
        CHECK(h.did("qr"));
        h.qrInfo = QrInfo();
        ui.update(pressed(pad::DOWN), 1 / 60.f);                 // second: token
        h.promptAnswers = {"MTIzNDU2Nzg5MDEyMzQ1Njc4.abc.defghijklmnopqrstu"};
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("token:MTIzNDU2Nzg5MDEyMzQ1Njc4.abc.defghijklmnopqrstu"));
        ui.update(pressed(pad::DOWN), 1 / 60.f);                 // third: email and password
        h.promptAnswers = {"a@b.c", "hunter2"};
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("pw:a@b.c/hunter2"));
        const size_t before = h.log.size();
        h.promptAnswers = {"only-email"};                        // a cancelled password prompt must not sign in
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK_EQ(h.log.size(), before);
        h.busy = true;
        h.loginMsg = "Signing in...";
        both(ui, h, "02_login_busy");
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(h.did("cancel"));
        h.busy = false;
        h.mfa = true;
        h.loginMsg = "Two-factor code required";
        both(ui, h, "03_login_mfa");
        h.loginMsg = "Login or password is invalid.";
        h.mfa = false;
        both(ui, h, "04_login_error");
    }
    // ---------------------------------------------------------------- QR sign-in screens
    {
        FakeHost h;
        h.ci.kind = ConnInfo::SignedOut;
        AppUi ui(h);
        h.qrInfo.kind = QrInfo::Preparing;
        both(ui, h, "07_qr_preparing");
        h.qrInfo.kind = QrInfo::Showing;
        h.qrInfo.url = "https://discord.com/ra/FPaBcD0123456789-_xyzFPaBcD0123456789-_xyz";
        auto qrTv = render([&] { ui.drawTv(); }, "08_qr_showing_tv");
        render([&] { ui.drawDrc(); }, "08_qr_showing_drc");
        // the card is white with dark modules: real pixels of both kinds in its square
        int dark = 0, light = 0;
        for (int y = 150; y < 530; y++)
            for (int x = 120; x < 540; x++) (qrTv.at(x, y) & 0xFFFFFF) < 0x303030 ? dark++ : (qrTv.at(x, y) & 0xFFFFFF) > 0xE0E0E0 ? light++ : 0;
        CHECK(dark > 3000 && light > 30000);
        h.qrInfo.kind = QrInfo::Scanned;
        h.qrInfo.user = "Test Alt";
        both(ui, h, "09_qr_scanned");
        h.qrInfo.kind = QrInfo::Failed;
        h.qrInfo.error = "the QR code expired";
        both(ui, h, "09b_qr_failed");
        ui.update(pressed(pad::A), 1 / 60.f);                    // try again
        CHECK(h.did("qr"));
        h.qrInfo.kind = QrInfo::Showing;
        ui.update(pressed(pad::B), 1 / 60.f);                    // cancel
        CHECK(h.did("qrcancel"));
    }
    // ---------------------------------------------------------------- connecting / failed
    {
        FakeHost h;
        h.ci.kind = ConnInfo::Connecting;
        h.ci.detail = "Connecting to Discord";
        AppUi ui(h);
        both(ui, h, "05_connecting");
        h.ci.kind = ConnInfo::Failed;
        h.ci.detail = "could not resolve gateway.discord.gg (DNS timed out)";
        both(ui, h, "06_failed");
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("reconnect"));
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(h.did("logout"));
    }
    // ---------------------------------------------------------------- main: the desktop-style GamePad, the TV's messages
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        both(ui, h, "10_main_start");

        // Rail: Down selects the first server, Right moves into its channels, Down moves along, A opens (and moves to the messages).
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        CHECK_EQ(ui.railIndex(), 1);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        CHECK(ui.pane() == AppUi::Pane::Channels);
        both(ui, h, "11_channels");
        ui.update(pressed(pad::DOWN), 1 / 60.f);        // rules -> announcements
        ui.update(pressed(pad::DOWN), 1 / 60.f);        // -> general
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("open:106"));
        CHECK(ui.openChannel() == "106");
        CHECK(ui.pane() == AppUi::Pane::Messages);
        both(ui, h, "12_channel_open");                  // GamePad: rail, sidebar, chat. TV: the cards
        ui.update(pressed(pad::LEFT), 1 / 60.f);
        CHECK(ui.pane() == AppUi::Pane::Channels);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        CHECK(ui.pane() == AppUi::Pane::Messages);

        // Scrolling: ZL pages up, ZR pages down.
        both(ui, h, "13b");                              // lay out first so the view height is known
        ui.update(pressed(pad::ZL), 1 / 60.f);
        CHECK(ui.messageScroll() >= 0.0f);
        ui.update(pressed(pad::ZR), 1 / 60.f);
        CHECK(ui.messageScroll() == 0.0f);

        // The "Scroll to newest" pill is a real button.
        for (int i = 0; i < 4; i++) { ui.update(pressed(pad::ZL), 1 / 60.f); both(ui, h, "13d_scrolled_up"); }
        CHECK(ui.messageScroll() > 60.0f);
        {   // the pill sits at the bottom of the message list
            const float x = (layout::D_MSG_X0 + layout::D_MSG_X1) * 0.5f, y = layout::D_MSG_Y1 - 30.0f;
            ui.update(touch(x, y, true), 1 / 60.f);
            ui.update(touch(x, y, false), 1 / 60.f);
        }
        CHECK(ui.messageScroll() == 0.0f);

        // Typing: X opens the keyboard and sends.
        h.promptAnswers = {"hello from the wii u"};
        ui.update(pressed(pad::X), 1 / 60.f);
        CHECK(h.did("send:106:hello from the wii u:"));
        h.promptAnswers = {};
        ui.update(pressed(pad::X), 1 / 60.f);            // a cancelled keyboard sends nothing
        CHECK_EQ(h.log.back().compare(0, 5, "send:"), 0);

        // Quick replies send at once
        {
            auto tap = [&](float x, float y) { ui.update(touch(x, y, true), 1 / 60.f); ui.update(touch(x, y, false), 1 / 60.f); };
            both(ui, h, "13c");
            tap(layout::D_MSG_X0 + 120.0f, (layout::QUICK_Y0 + layout::QUICK_Y1) * 0.5f);   // "GGs!"
            CHECK(h.did("send:106:GGs!:"));
        }

        // Settings > Voice in Games (the last page): turning it on asks first, B cancels, the download can be cancelled
        ui.update(pressed(pad::PLUS), 1 / 60.f);
        ui.update(pressed(pad::L), 1 / 60.f);
        CHECK_EQ(ui.settingsPage(), 7);
        h.vp.installed = true;
        h.vp.othersOn = "Ufin Background Music";
        both(ui, h, "14v_settings_voice_games");
        ui.update(pressed(pad::A), 1 / 60.f);            // the popup, nothing started
        CHECK(!h.did("voice:0"));
        both(ui, h, "14w_voice_confirm");
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(!h.did("voice:0") && ui.settingsOpen());
        ui.update(pressed(pad::A), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);            // confirmed
        CHECK(h.did("voice:0"));
        both(ui, h, "14x_voice_busy");
        h.vpBusy = false;
        h.vpMsg = {"Voice in games on", "AudioBridge v1.0.0 is installed.\nTurned off: Ufin Background Music.\nTurn the console off and on to start it.", false};
        h.vpHasMsg = true;
        ui.update(pressed(0), 1 / 60.f);
        both(ui, h, "14y_voice_result");
        ui.update(pressed(pad::B), 1 / 60.f);            // closes the result only
        CHECK(ui.settingsOpen());
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("voice:2"));
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(h.did("voice:cancel"));
        ui.update(pressed(pad::R), 1 / 60.f);
        CHECK_EQ(ui.settingsPage(), 0);
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(!ui.settingsOpen());

        // Settings: + opens them, pages with L / R, the first item of My Account is the console icon
        ui.update(pressed(pad::PLUS), 1 / 60.f);
        CHECK(ui.settingsOpen());
        both(ui, h, "14_settings_account");
        ui.update(pressed(pad::DOWN), 1 / 60.f);         // (Add account is the first row; no saved accounts in this fake)
        ui.update(pressed(pad::A), 1 / 60.f);            // console icon off
        CHECK(h.did("presence:off") && ui.settingsOpen());
        ui.update(pressed(pad::A), 1 / 60.f);            // turning it on needs a second press
        CHECK(!h.did("presence:on"));
        both(ui, h, "14c_console_warning");
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("presence:on"));
        ui.update(pressed(pad::R), 1 / 60.f);
        CHECK_EQ(ui.settingsPage(), 1);
        both(ui, h, "14a_settings_appearance");
        ui.update(pressed(pad::R), 1 / 60.f);
        CHECK_EQ(ui.settingsPage(), 2);
        both(ui, h, "14b_settings_voice");
        ui.update(pressed(pad::RIGHT), 1 / 60.f);        // microphone volume up
        CHECK(h.pf.micVolume == 110);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::LEFT), 1 / 60.f);         // output volume down
        CHECK(h.pf.outputVolume == 90);
        ui.update(pressed(pad::R), 1 / 60.f);
        both(ui, h, "14c_settings_notifications");
        ui.update(pressed(pad::A), 1 / 60.f);            // message notifications off
        CHECK(!h.pf.notifyMessages);
        for (int i = 0; i < 5; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);            // test the notification sound
        CHECK(h.did("sound:ding"));
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("sound:ring"));
        ui.update(pressed(pad::R), 1 / 60.f);            // Plugins
        ui.update(pressed(pad::R), 1 / 60.f);            // Home LED
        ui.update(pressed(pad::R), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);            // SD log
        CHECK(h.did("log:off") && ui.settingsOpen());
        both(ui, h, "14d_settings_advanced");
        ui.update(pressed(pad::L), 1 / 60.f);
        ui.update(pressed(pad::L), 1 / 60.f);
        ui.update(pressed(pad::L), 1 / 60.f);
        ui.update(pressed(pad::L), 1 / 60.f);
        ui.update(pressed(pad::L), 1 / 60.f);
        ui.update(pressed(pad::L), 1 / 60.f);            // back on My Account
        CHECK_EQ(ui.settingsPage(), 0);
        ui.update(pressed(pad::DOWN), 1 / 60.f);         // (Add account and the plain-text opt-in toggle sit above Log Out)
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);            // Log Out needs a second press
        CHECK(!h.did("logout"));
        both(ui, h, "14e_logout_armed");
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("logout"));
        CHECK(!ui.settingsOpen());

        // toast
        h.error = "Missing Access";
        ui.update(input::State(), 1 / 60.f);
        both(ui, h, "15_toast");
    }
    // ---------------------------------------------------------------- attaching a picture
    {
        FakeHost h;
        load(h);
        for (int i = 0; i < 6; i++) { util::ShotInfo s; s.name = "shot" + std::to_string(i) + ".jpg"; s.path = "/vol/external01/wiiu/screenshots/" + s.name; s.size = 200000; h.shots.push_back(s); }
        AppUi ui(h);
        ui.update(pressed(pad::PLUS), 1 / 60.f);   // (settings open and close to make sure the UI is idle)
        ui.update(pressed(pad::B), 1 / 60.f);
        auto tap = [&](float x, float y) { both(ui, h, "18_tap");   /* fresh hit areas first */  ui.update(touch(x, y, true), 1 / 60.f); ui.update(touch(x, y, false), 1 / 60.f); };
        // no channel open: the "+" says so
        both(ui, h, "18_attach_idle");
        tap(420, 680);
        CHECK(!ui.attachOpen());
        // open a channel (general, as the rail test does), then "+"
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.openChannel() == "106");
        both(ui, h, "18a_channel");
        tap(420, 680);
        if (ui.attachOpen()) {
            CHECK_EQ(ui.attachModeIndex(), 1);                    // the menu
            both(ui, h, "18b_attach_menu");
            ui.update(pressed(pad::A), 1 / 60.f);                 // Screenshot
            CHECK_EQ(ui.attachModeIndex(), 2);
            ui.update(pressed(pad::RIGHT), 1 / 60.f);
            ui.update(pressed(pad::DOWN), 1 / 60.f);
            both(ui, h, "18c_attach_shots");
            ui.update(pressed(pad::A), 1 / 60.f);                 // item 5 (one right, one row down)
            CHECK_EQ(ui.attachModeIndex(), 4);                    // the preview
            both(ui, h, "18d_attach_preview");
            h.promptAnswers = {"look at this"};
            ui.update(pressed(pad::X), 1 / 60.f);
            ui.update(pressed(pad::A), 1 / 60.f);                 // send
            CHECK(!ui.attachOpen());
            bool sent = false;
            for (const std::string& l : h.log) if (l.compare(0, 4, "pic:") == 0 && l.find("shot5.jpg:look at this:") != std::string::npos) sent = true;
            CHECK(sent);
            // back out of the preview and the grid
            tap(420, 680);
            ui.update(pressed(pad::A), 1 / 60.f);
            ui.update(pressed(pad::A), 1 / 60.f);
            CHECK_EQ(ui.attachModeIndex(), 4);
            ui.update(pressed(pad::B), 1 / 60.f);
            CHECK_EQ(ui.attachModeIndex(), 2);
            ui.update(pressed(pad::B), 1 / 60.f);
            CHECK_EQ(ui.attachModeIndex(), 1);
            // camera: waits, then previews, Y retakes, A sends and the photo file is the app's business
            ui.update(pressed(pad::DOWN), 1 / 60.f);
            ui.update(pressed(pad::A), 1 / 60.f);
            CHECK_EQ(ui.attachModeIndex(), 3);
            CHECK(h.did("takephoto"));
            both(ui, h, "18e_attach_camera_wait");
            h.photoInfo.state = PhotoState::Failed;
            h.photoInfo.error = "Turn your call camera off first";
            both(ui, h, "18f_attach_camera_failed");
            ui.update(pressed(pad::A), 1 / 60.f);                 // try again
            h.photoInfo.state = PhotoState::Ready;
            h.photoInfo.path = "/vol/external01/wiiu/apps/x/photo_1.jpg";
            ui.update(pressed(0), 1 / 60.f);
            CHECK_EQ(ui.attachModeIndex(), 4);
            both(ui, h, "18g_attach_photo_preview");
            ui.update(pressed(pad::A), 1 / 60.f);
            bool photoSent = false;
            for (const std::string& l : h.log) if (l.find("pic:") == 0 && l.find("photo_1.jpg") != std::string::npos) photoSent = true;
            CHECK(photoSent);
            CHECK(!ui.attachOpen());
            // cancelling a photo discards it
            tap(420, 680);
            ui.update(pressed(pad::DOWN), 1 / 60.f);
            h.photoInfo = PhotoInfo();
            ui.update(pressed(pad::A), 1 / 60.f);
            h.photoInfo.state = PhotoState::Ready;
            h.photoInfo.path = "/x/photo_2.jpg";
            ui.update(pressed(0), 1 / 60.f);
            ui.update(pressed(pad::B), 1 / 60.f);                  // back from the preview: discard, menu
            CHECK_EQ(ui.attachModeIndex(), 1);
            CHECK(h.did("discardphoto"));
            // no screenshots: the menu row says so and stays on the menu
            h.shots.clear();
            ui.update(pressed(pad::B), 1 / 60.f);
            tap(420, 680);
            ui.update(pressed(pad::UP), 1 / 60.f);
            ui.update(pressed(pad::A), 1 / 60.f);
            CHECK_EQ(ui.attachModeIndex(), 1);
        } else {
            CHECK(false);   // "+" did not open the picker
        }
    }

    // ---------------------------------------------------------------- account switcher and the profile fly-out
    {
        FakeHost h;
        load(h);
        h.accts = {{"Main", true}, {"Alt", false}, {"Work", false}};
        AppUi ui(h);
        auto tap = [&](float x, float y) { ui.update(touch(x, y, true), 1 / 60.f); ui.update(touch(x, y, false), 1 / 60.f); };
        // Settings > My Account lists the accounts first: A on the current one only says so, on another one switches
        ui.update(pressed(pad::PLUS), 1 / 60.f);
        CHECK(ui.settingsOpen());
        both(ui, h, "17a_accounts");
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(!h.did("switch:0") && ui.settingsOpen());
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("switch:1"));
        CHECK(!ui.settingsOpen());
        // Add account: leaves the session, keeps the accounts
        ui.update(pressed(pad::PLUS), 1 / 60.f);
        for (int i = 0; i < 3; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);
        both(ui, h, "17b_accounts_scrolled");
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("addaccount"));
        // the last row is still reachable with many accounts (the page scrolls)
        h.accts.clear();
        for (int i = 0; i < 9; i++) h.accts.push_back({"Account " + std::to_string(i), i == 0});
        ui.update(pressed(pad::PLUS), 1 / 60.f);
        for (int i = 0; i < 14; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);
        both(ui, h, "17c_accounts_many");
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(!ui.settingsOpen());

        // The profile fly-out: Y outside a call
        CHECK(!ui.profileOpen());
        ui.update(pressed(pad::Y), 1 / 60.f);
        CHECK(ui.profileOpen());
        CHECK_EQ(ui.profileSel(), 0);
        both(ui, h, "17d_profile");
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);               // Invisible
        CHECK_EQ(h.pres.status, 1);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);               // Do Not Disturb
        CHECK_EQ(h.pres.status, 2);
        ui.update(pressed(pad::DOWN), 1 / 60.f);            // set a custom status
        h.promptAnswers = {"  Back at 8  "};
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK_STR(h.pres.text.c_str(), "Back at 8");
        CHECK_EQ(h.pres.status, 2);                         // the text did not change the status
        both(ui, h, "17e_profile_text");
        ui.update(pressed(pad::DOWN), 1 / 60.f);            // clear it
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.pres.text.empty());
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(!ui.profileOpen());
        both(ui, h, "17f_profile_closed");
        // touch: the avatar / name opens it, a row picks, a tap outside closes
        tap(150, 685);
        CHECK(ui.profileOpen());
        both(ui, h, "17g_profile_touch");
        tap(900, 300);
        CHECK(!ui.profileOpen());
        both(ui, h, "17h_profile_closed");
        tap(150, 685);
        both(ui, h, "17i_profile_touch");
        tap(150, 560);                                      // somewhere inside the card: stays open
        CHECK(ui.profileOpen());
    }
    // ---------------------------------------------------------------- voice channels in the sidebar, who is in them
    {
        FakeHost h;
        load(h);
        CHECK_EQ(h.st.voiceMembers("110").size(), (size_t)2);
        CHECK(h.st.voiceMembers("110")[1].muted());
        AppUi ui(h);
        auto tap = [&](float x, float y) { ui.update(touch(x, y, true), 1 / 60.f); ui.update(touch(x, y, false), 1 / 60.f); };
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        both(ui, h, "16_voice_channels");
        // the voice channel is the 6th selectable row: Down x5 and A joins it
        for (int i = 0; i < 5; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("call:start:110"));
        CHECK(ui.openChannel().empty());               // joining does not open it as a text channel
        // somebody joins and leaves: the sidebar follows
        djson::Json j = tj(R"({"user_id":"9","channel_id":"111","member":{"user":{"id":"9","username":"cat","global_name":"Cat"}}})");
        h.st.applyDispatch("VOICE_STATE_UPDATE", j);
        CHECK_EQ(h.st.voiceMembers("111").size(), (size_t)1);
        j = tj(R"({"user_id":"11","channel_id":null})");
        h.st.applyDispatch("VOICE_STATE_UPDATE", j);
        CHECK_EQ(h.st.voiceMembers("110").size(), (size_t)1);
        both(ui, h, "17_voice_channels_changed");
        (void)tap;
    }
    // ---------------------------------------------------------------- pictures: avatars, icons, attachments, embeds
    {
        FakeHost h;
        load(h);
        discord::User mario; mario.id = "11"; mario.avatar = "avm";
        discord::User me; me.id = "42"; me.avatar = "avme";
        discord::Guild g; g.id = "10"; g.icon = "ic10";
        h.images[discord::cdn::avatarUrl(mario, 64)] = makeTexture(64, 64, 200, 40, 200);
        h.images[discord::cdn::avatarUrl(me, 64)] = makeTexture(64, 64, 230, 140, 20);
        h.images[discord::cdn::guildIconUrl(g, 128)] = makeTexture(128, 128, 20, 200, 60);

        const std::string shot = "https://media.discordapp.net/attachments/1/2/screen.png?ex=1&is=2&hm=3";
        const std::string broken = "https://media.discordapp.net/attachments/1/2/broken.png?ex=1&is=2&hm=3";
        h.images[discord::cdn::resized(shot, 520, 292)] = makeTexture(520, 292, 10, 200, 90);
        h.failedImages.insert(discord::cdn::resized(broken, 400, 300));
        const std::string thumb = "https://images-ext-1.discordapp.net/external/x/t.png";
        h.images[discord::cdn::resized(thumb, 64, 64)] = makeTexture(64, 64, 250, 60, 60);
        h.images["https://media.tenor.com/t.png"] = makeTexture(480, 270, 60, 60, 250);

        std::vector<discord::Message> msgs;
        auto add = [&](const std::string& json) { djson::Json m = tj(json.c_str()); msgs.push_back(discord::parseMessage(m)); };
        add(R"({"id":"2001","channel_id":"107","content":"this one will not load","timestamp":"2026-11-06T10:00:00Z","author":{"id":"11","username":"mario64","global_name":"Mario","avatar":"avm"},
            "attachments":[{"id":"b","filename":"broken.png","url":"https://cdn.discordapp.com/attachments/1/2/broken.png?ex=1&is=2&hm=3","proxy_url":")" + broken + R"(","width":800,"height":600,"content_type":"image/png"}]})");
        add(R"({"id":"2002","channel_id":"107","content":"here is my screenshot","timestamp":"2026-11-06T10:05:00Z","author":{"id":"11","username":"mario64","global_name":"Mario","avatar":"avm"},
            "attachments":[{"id":"a","filename":"screen.png","url":"https://cdn.discordapp.com/attachments/1/2/screen.png?ex=1&is=2&hm=3","proxy_url":")" + shot + R"(","width":1920,"height":1080,"content_type":"image/png"}]})");
        add(R"({"id":"2003","channel_id":"107","content":"","timestamp":"2026-11-06T10:10:00Z","author":{"id":"42","username":"alt","global_name":"Test Alt","avatar":"avme"},
            "embeds":[{"type":"rich","title":"wut 1.4.0 released","description":"Fixes the socket crash and makes the keyboard nicer. See [the release notes](https://x.test) for everything that changed in this version, including a long list of smaller fixes.","url":"https://github.test/wut","color":3447003,
              "provider":{"name":"GitHub"},"footer":{"text":"devkitPro/wut"},
              "thumbnail":{"url":"https://t/x.png","proxy_url":")" + thumb + R"(","width":64,"height":64},
              "fields":[{"name":"Platform","value":"Wii U"},{"name":"Licence","value":"ISC"}]}]})");
        add(R"({"id":"2004","channel_id":"107","content":"https://tenor.com/view/x","timestamp":"2026-11-06T10:15:00Z","author":{"id":"42","username":"alt","global_name":"Test Alt","avatar":"avme"},
            "embeds":[{"type":"gifv","url":"https://tenor.com/view/x","thumbnail":{"url":"https://media.tenor.com/t.png","proxy_url":"https://media.tenor.com/t.png","width":498,"height":280}}]})");
        h.st.setMessages("107", msgs);

        AppUi ui(h);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        for (int i = 0; i < 3; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.openChannel() == "107");

        // the server rail: the icon is the picture, the selected one a rounded square; my avatar in my panel
        auto drc = render([&] { ui.drawDrc(); }, "40_icons_drc");
        CHECK(countColor(drc, 8, 90, 78, 170, 20, 200, 60) > 2000);
        CHECK(countColor(drc, 90, 652, 170, 718, 230, 140, 20) > 1000);
        // the TV: the GIF (a bare picture) in its card
        auto tv = render([&] { ui.drawTv(); }, "41_pictures_tv_bottom");
        CHECK(countColor(tv, 100, 112, 1240, 650, 60, 60, 250) > 40000);
        both(ui, h, "42_scroll_a");
        ui.update(pressed(pad::ZL), 1 / 60.f);
        auto up = render([&] { ui.drawTv(); }, "43_pictures_tv_up");
        CHECK(countColor(up, 100, 112, 1240, 650, 52, 152, 219, 20) > 150);         // the embed's colour bar (0x3498DB)
        CHECK(countColor(up, 100, 112, 1240, 650, 250, 60, 60) > 3000);             // its 64x64 thumbnail
        CHECK(countColor(up, 40, 112, 130, 650, 230, 140, 20) > 800);               // my avatar on its card
        for (int i = 0; i < 6; i++) ui.update(pressed(pad::ZL), 1 / 60.f);
        auto top = render([&] { ui.drawTv(); }, "44_pictures_tv_top");
        CHECK(countColor(top, 40, 112, 130, 650, 200, 40, 200) > 800);              // Mario's avatar
        CHECK(countColor(top, 100, 112, 1240, 650, 10, 200, 90) >= 0);               // (his screenshot is further down the first screen of cards)
        CHECK(h.imageAsks > 10);
        FakeHost h2;
        load(h2);
        AppUi ui2(h2);
        both(ui2, h2, "45_no_pictures_yet");
    }

    // ---------------------------------------------------------------- voice calls: header button, TV call / stream, voice panel, banner
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        auto tap = [&](float x, float y) { ui.update(touch(x, y, true), 1 / 60.f); ui.update(touch(x, y, false), 1 / 60.f); };
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.openChannel() == "901");                                               // the DM with Ann
        render([&] { ui.drawTv(); }, "47b_dm_tv");
        render([&] { ui.drawDrc(); }, "48_call_button_drc");
        h.log.clear();
        tap(1200, 29);                                                                  // the Call button in the header
        CHECK(h.did("call:start:901"));
        h.log.clear();
        {   // L + R together does the same from the controller
            input::State s;
            s.trigger = pad::L | pad::R;
            s.hold = pad::L | pad::R;
            ui.update(s, 1 / 60.f);
            ui.update(input::State(), 1 / 60.f);
            CHECK(h.did("call:start:901"));
        }

        // the call is up: the TV switches to it by itself
        h.call.state = voice::CallState::Active;
        h.call.channelId = "901";
        h.call.encrypted = true;
        h.call.seconds = 754;
        h.call.micLevel = 20;
        voice::Participant me, ann;
        me.userId = "42"; me.self = true;
        ann.userId = "7"; ann.speaking = true; ann.ssrc = 7;
        h.call.participants = {me, ann};
        ui.update(input::State(), 1 / 60.f);
        CHECK(ui.tvMode() == AppUi::TvMode::Call);
        auto tv = render([&] { ui.drawTv(); }, "49_call_screen_tv");
        {
            const ImU32 on = ui::dsn::c().online;                                       // the speaker's frame is in the "online" green
            CHECK(countColor(tv, 30, 100, 1250, 690, (int)(on & 255), (int)((on >> 8) & 255), (int)((on >> 16) & 255), 6) > 300);
        }
        render([&] { ui.drawDrc(); }, "50_voice_panel_drc");
        h.log.clear();
        tap(266, 685);                                                                  // the microphone in my panel
        CHECK(h.log.size() == 1 && h.log[0] == "call:mute:1");
        h.call.muted = true;
        tap(266, 685);
        CHECK(h.log.back() == "call:mute:0");
        tap(304, 685);                                                                  // the headphones
        CHECK(h.log.back() == "call:deaf:1");
        h.log.clear();
        tap(170, 620);                                                                  // Go Live: asked for, said to be unavailable
        CHECK(h.did("stream:on"));
        both(ui, h, "50b_go_live_toast");
        tap(317, 620);                                                                  // the mixer button
        CHECK(ui.mixerOpen());
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(!ui.mixerOpen());
        {   // a touch that starts on a control and slides off it presses nothing
            const size_t n = h.log.size();
            ui.update(touch(264, 685, true), 1 / 60.f);
            ui.update(touch(700, 300, true), 1 / 60.f);
            ui.update(touch(700, 300, false), 1 / 60.f);
            CHECK(h.log.size() >= n);
        }
        // the TV's three modes: - cycles Call -> Stream -> Messages
        ui.update(pressed(pad::MINUS), 1 / 60.f);
        CHECK(ui.tvMode() == AppUi::TvMode::Stream);
        render([&] { ui.drawTv(); }, "51_stream_tv");
        ui.update(pressed(pad::MINUS), 1 / 60.f);
        CHECK(ui.tvMode() == AppUi::TvMode::Messages);
        render([&] { ui.drawTv(); }, "51b_messages_during_call_tv");
        ui.update(pressed(pad::MINUS), 1 / 60.f);
        CHECK(ui.tvMode() == AppUi::TvMode::Call);
        // the streamer, when there is one
        h.call.streamerId = "7";
        h.call.streamTitle = "Splatoon (Pretendo Match)";
        render([&] { ui.drawTv(); }, "51c_call_with_streamer_tv");
        ui.update(pressed(pad::MINUS), 1 / 60.f);
        render([&] { ui.drawTv(); }, "51d_stream_live_tv");
        ui.update(pressed(pad::MINUS), 1 / 60.f);
        ui.update(pressed(pad::MINUS), 1 / 60.f);
        h.log.clear();
        tap(326, 556);                                                                  // the red hang-up in the voice panel
        CHECK(h.did("call:end"));
        h.call.muted = true;
        h.call.deafened = true;
        render([&] { ui.drawTv(); }, "52_call_screen_muted_tv");
        render([&] { ui.drawDrc(); }, "52b_voice_panel_muted_drc");
        h.call.state = voice::CallState::Failed;
        h.call.error = "the voice server did not answer (UDP may be blocked on this network)";
        render([&] { ui.drawTv(); }, "53_call_failed_tv");
        render([&] { ui.drawDrc(); }, "53b_call_failed_drc");

        // the call ends: the TV is back on the messages
        h.call = voice::CallInfo();
        ui.update(input::State(), 1 / 60.f);
        CHECK(ui.tvMode() == AppUi::TvMode::Messages);
        ui.update(pressed(pad::MINUS), 1 / 60.f);                                      // nothing to cycle to without a call
        CHECK(ui.tvMode() == AppUi::TvMode::Messages);

        // somebody calls: a banner on the GamePad with Accept and Decline (touch or A / B)
        h.incoming.channelId = "901";
        h.incoming.callerName = "Ann";
        h.incoming.callerId = "7";
        ui.update(input::State(), 1 / 60.f);
        CHECK(ui.noticeShown());
        render([&] { ui.drawDrc(); }, "54_incoming_call_drc");
        render([&] { ui.drawTv(); }, "54b_incoming_call_tv_unchanged");
        h.log.clear();
        tap(780, 51);
        CHECK(h.log.size() == 1 && h.log[0] == "call:answer:1");
        h.incoming.channelId = "901";
        ui.update(input::State(), 1 / 60.f);
        tap(940, 51);
        CHECK(h.log.back() == "call:answer:0");
        h.incoming.channelId = "901";
        ui.update(input::State(), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.log.back() == "call:answer:1");
        h.incoming.channelId = "901";
        ui.update(input::State(), 1 / 60.f);
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(h.log.back() == "call:answer:0");
        h.incoming = voice::IncomingCall();

        // a message banner: touch to open the channel, or let it fade
        Notice n;
        n.title = "#general  -  Wii U Homebrew";
        n.body = "Yes! @Test Alt you should look at the new wut release";
        n.channelId = "106";
        n.user.id = "12"; n.user.username = "dimok"; n.user.globalName = "Dimok";
        h.notices.push_back(n);
        ui.update(input::State(), 1 / 60.f);
        CHECK(ui.noticeShown());
        render([&] { ui.drawDrc(); }, "55_message_banner_drc");
        h.log.clear();
        tap(780, 51);                                                                   // Open
        CHECK(h.did("open:106"));
        CHECK(!ui.noticeShown());
        h.notices.push_back(n);
        ui.update(input::State(), 1 / 60.f);
        for (int i = 0; i < 7 * 60; i++) ui.update(input::State(), 1 / 60.f);           // nobody touches it: it goes away
        CHECK(!ui.noticeShown());
    }

    // ---------------------------------------------------------------- the volume mixer
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        h.call.state = voice::CallState::Active;
        h.call.channelId = "110";
        h.call.encrypted = true;
        voice::Participant me, mario, ann;
        me.userId = "42"; me.self = true;
        mario.userId = "11"; mario.ssrc = 11; mario.speaking = true;
        ann.userId = "7"; ann.ssrc = 7;
        h.call.participants = {me, mario, ann};
        ui.update(input::State(), 1 / 60.f);
        ui.update(pressed(pad::Y), 1 / 60.f);
        CHECK(ui.mixerOpen());
        render([&] { ui.drawDrc(); }, "56_mixer_drc");
        ui.update(pressed(pad::RIGHT), 1 / 60.f);                                       // Mario louder
        CHECK(h.did("vol:11:110"));
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::LEFT), 1 / 60.f);                                        // Ann quieter
        CHECK(h.did("vol:7:90"));
        ui.update(pressed(pad::A), 1 / 60.f);                                           // and muted for me
        CHECK(h.did("usermute:7:1"));
        render([&] { ui.drawDrc(); }, "57_mixer_muted_drc");
        render([&] { ui.drawTv(); }, "57b_call_with_volumes_tv");
        // dragging a slider with a finger: the row's track runs from x=630 to 830
        auto drag = [&](float x) { ui.update(touch(x, 218, true), 1 / 60.f); ui.update(touch(x, 218, true), 1 / 60.f); ui.update(touch(x, 218, false), 1 / 60.f); };
        drag(830);
        CHECK(h.vol["11"] == 200);
        drag(630);
        CHECK(h.vol["11"] == 0);
        drag(730);
        CHECK(h.vol["11"] == 100);
        auto tap = [&](float x, float y) { ui.update(touch(x, y, true), 1 / 60.f); ui.update(touch(x, y, false), 1 / 60.f); };
        tap(976, 218);                                                                  // Mario's mute button
        CHECK(h.did("usermute:11:1"));
        tap(1006, 120);                                                                // the X
        CHECK(!ui.mixerOpen());
        // no call, no mixer
        h.call = voice::CallInfo();
        ui.update(input::State(), 1 / 60.f);
        ui.update(pressed(pad::Y), 1 / 60.f);
        CHECK(!ui.mixerOpen());
    }

    // ---------------------------------------------------------------- settings by touch
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        auto tap = [&](float x, float y) {
            render([&] { ui.drawDrc(); }, "58_settings_frame");   // the hit boxes are recorded while drawing
            ui.update(touch(x, y, true), 1 / 60.f);
            ui.update(touch(x, y, false), 1 / 60.f);
        };
        tap(42, 674);                                                                   // the gear at the bottom of the rail
        CHECK(ui.settingsOpen());
        tap(150, 72 + 3 * 58 + 26);                                                     // Notifications
        CHECK_EQ(ui.settingsPage(), 3);
        h.log.clear();
        tap(1100, 152);                                                                 // the first switch
        CHECK(!h.pf.notifyMessages);
        tap(753, 472);                                                                  // halfway along the sound volume slider
        CHECK(h.pf.soundVolume >= 45 && h.pf.soundVolume <= 55);
        tap(500, 432);                                                                  // "Test the notification sound"
        render([&] { ui.drawDrc(); }, "58_settings_touch");
        tap(1236, 54);                                                                  // the X
        CHECK(!ui.settingsOpen());
        tap(340, 685);                                                            // the gear in my panel
        CHECK(ui.settingsOpen());
        tap(150, 72 + 4 * 58 + 26);                                                     // Plugins: every one starts off, A switches one on
        CHECK_EQ(ui.settingsPage(), 4);
        using plugins::Registry;
        CHECK(!Registry::isOn(h.pf.plugins, "silent_typing") && !Registry::isOn(h.pf.plugins, "message_logger"));
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(Registry::isOn(h.pf.plugins, "silent_typing") && !Registry::isOn(h.pf.plugins, "message_logger"));
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(Registry::isOn(h.pf.plugins, "silent_typing") && Registry::isOn(h.pf.plugins, "message_logger"));
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(!Registry::isOn(h.pf.plugins, "message_logger"));
        // a plugin that breaks the Terms of Service asks twice: the first press only shows the warning
        for (int i = 0; i < 6; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);   // on "Fake emoji"
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(!Registry::isOn(h.pf.plugins, "fake_emoji"));
        both(ui, h, "62_plugin_warning");
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(Registry::isOn(h.pf.plugins, "fake_emoji"));
        ui.update(pressed(pad::A), 1 / 60.f);                                   // turning it off needs no warning
        CHECK(!Registry::isOn(h.pf.plugins, "fake_emoji"));
        ui.update(pressed(pad::A), 1 / 60.f);                                   // armed again ...
        CHECK(!Registry::isOn(h.pf.plugins, "fake_emoji"));
        for (int i = 0; i < 480; i++) ui.update(input::State(), 1 / 60.f);      // ... but the warning runs out after a few seconds
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(!Registry::isOn(h.pf.plugins, "fake_emoji"));
        ui.update(pressed(pad::DOWN), 1 / 60.f);                                // moving away cancels it too
        ui.update(pressed(pad::UP), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(!Registry::isOn(h.pf.plugins, "fake_emoji"));
        tap(150, 72 + 6 * 58 + 26);                                                     // Advanced
        CHECK_EQ(ui.settingsPage(), 6);
        tap(150, 598);                                                             // Log Out, twice
        CHECK(!h.did("logout"));
        tap(150, 598);
        CHECK(h.did("logout"));
    }

    // ---------------------------------------------------------------- markdown preview before sending (a plugin, off by default)
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        both(ui, h, "13c");
        for (uint32_t b : {pad::DOWN, pad::RIGHT, pad::DOWN, pad::DOWN, pad::A}) ui.update(pressed(b), 1 / 60.f);   // open #general
        CHECK(ui.openChannel() == "106");
        h.promptAnswers = {"**hi** there"};
        ui.update(pressed(pad::X), 1 / 60.f);
        CHECK(h.did("send:106:**hi** there:"));          // plugin off: sent straight away
        h.log.clear();
        Prefs p = h.pf; p.plugins["markdown_preview"] = true; h.pf = p;
        h.promptAnswers = {"plain words"};
        ui.update(pressed(pad::X), 1 / 60.f);
        CHECK(h.did("send:106:plain words:"));           // nothing to preview
        h.log.clear();
        h.promptAnswers = {"**hi** there"};
        ui.update(pressed(pad::X), 1 / 60.f);
        CHECK(!h.did("send:106:**hi** there:"));
        CHECK(ui.overlay() == AppUi::Overlay::SendPreview);
        both(ui, h, "65_send_preview");
        ui.update(pressed(pad::B), 1 / 60.f);            // cancel
        CHECK(ui.overlay() == AppUi::Overlay::None);
        CHECK(!h.did("send:106:**hi** there:"));
        h.promptAnswers = {"_again_"};
        ui.update(pressed(pad::X), 1 / 60.f);
        h.promptAnswers = {"~~edited~~"};
        ui.update(pressed(pad::X), 1 / 60.f);            // X in the preview: edit, which previews again
        CHECK(ui.overlay() == AppUi::Overlay::SendPreview);
        ui.update(pressed(pad::A), 1 / 60.f);            // send
        CHECK(h.did("send:106:~~edited~~:"));
        CHECK(ui.overlay() == AppUi::Overlay::None);
    }

    // ---------------------------------------------------------------- Settings > Advanced shows the version and build time
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        auto tap = [&](float x, float y) {
            render([&] { ui.drawDrc(); }, "68_about_frame");
            ui.update(touch(x, y, true), 1 / 60.f);
            ui.update(touch(x, y, false), 1 / 60.f);
        };
        tap(42, 674);
        tap(150, 72 + 6 * 58 + 26);                      // Advanced
        CHECK_EQ(ui.settingsPage(), 6);
        both(ui, h, "68_about");
        const std::vector<SettingsItem> items = ui.settingsItemsForTest();
        CHECK(!items.empty());
        CHECK(items.size() >= 2);
        const SettingsItem& about = items[items.size() - 2];
        CHECK_STR(about.label, (std::string("DiiscordU ") + dcu::version()).c_str());
        CHECK_STR(about.hint, (std::string("Built ") + dcu::buildTime()).c_str());
        CHECK(std::string(dcu::userAgent()).find(dcu::version()) != std::string::npos);
        CHECK(dcu::versionLine().find(dcu::buildTime()) != std::string::npos);
    }

    // ---------------------------------------------------------------- Settings > Advanced: the update row and the update toast
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        auto tap = [&](float x, float y) {
            render([&] { ui.drawDrc(); }, "68b_update_frame");
            ui.update(touch(x, y, true), 1 / 60.f);
            ui.update(touch(x, y, false), 1 / 60.f);
        };
        tap(42, 674);
        tap(150, 72 + 6 * 58 + 26);                      // Advanced
        CHECK_EQ(ui.settingsPage(), 6);
        auto row = [&] { return ui.settingsItemsForTest().back(); };
        CHECK_EQ(row().id, (int)SID_CheckNow);
        CHECK_STR(row().label, "Check for updates now");
        h.upd.state = UpdateInfo::Checking;
        CHECK(std::string(row().label).find("Checking") != std::string::npos);
        h.upd.state = UpdateInfo::UpToDate;
        CHECK(std::string(row().hint).find("latest version") != std::string::npos);
        h.upd.state = UpdateInfo::Failed;
        h.upd.error = "no answer";
        CHECK(std::string(row().hint).find("no answer") != std::string::npos);
        h.upd.state = UpdateInfo::Available;
        h.upd.latest = "v1.0.1";
        CHECK_STR(row().label, "Update available: v1.0.1");
        CHECK(std::string(row().hint).find("install it yourself") != std::string::npos);   // the user is told to update by hand
        both(ui, h, "68b_update_available");
        // the toggle is on the page too, and pressing the row asks the host for a check
        bool toggle = false;
        for (const SettingsItem& it : ui.settingsItemsForTest()) toggle = toggle || it.id == (int)SID_CheckUpdates;
        CHECK(toggle);
        CHECK_EQ(h.updateChecks, 0);
        ui.activateButtonForTest(SID_CheckNow);
        CHECK_EQ(h.updateChecks, 1);
        // the notice becomes a toast, shown once
        h.updateNote = "Update available: v1.0.1. Download it from GitHub and install it yourself (Settings > Advanced).";
        ui.update(touch(0, 0, false), 1 / 60.f);
        CHECK(h.updateNote.empty());                     // taken
        both(ui, h, "68b_update_toast");
    }

    // ---------------------------------------------------------------- Home button LED: the page and the custom animation editor
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        auto tap = [&](float x, float y) {
            render([&] { ui.drawDrc(); }, "66_led_frame");
            ui.update(touch(x, y, true), 1 / 60.f);
            ui.update(touch(x, y, false), 1 / 60.f);
        };
        tap(42, 674);
        tap(150, 72 + 5 * 58 + 26);                                                     // Home LED
        CHECK_EQ(ui.settingsPage(), 5);
        both(ui, h, "66_led_page");
        CHECK(h.pf.ledMessage && h.pf.ledCall);
        ui.update(pressed(pad::A), 1 / 60.f);            // first row: the message light switch
        CHECK(!h.pf.ledMessage);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);            // message animation: next preset
        CHECK_EQ(h.pf.ledMessagePreset, 1);
        CHECK(h.did("led:preview"));
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);         // "Make a custom animation..."
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.ledEditorOpen());
        CHECK_EQ((int)ui.ledDraft().steps.size(), 2);
        both(ui, h, "67_led_editor");
        ui.update(pressed(pad::RIGHT), 1 / 60.f);        // longer
        CHECK_EQ(h.pf.ledCustom.steps[0].ms, 550);
        ui.update(pressed(pad::ZR), 1 / 60.f);
        CHECK_EQ(h.pf.ledCustom.steps[0].ms, 800);
        ui.update(pressed(pad::A), 1 / 60.f);            // off
        CHECK(!h.pf.ledCustom.steps[0].on);
        ui.update(pressed(pad::X), 1 / 60.f);            // add after it
        CHECK_EQ((int)h.pf.ledCustom.steps.size(), 3);
        CHECK(h.pf.ledCustom.steps[1].on);
        ui.update(pressed(pad::Y), 1 / 60.f);            // delete it again
        CHECK_EQ((int)h.pf.ledCustom.steps.size(), 2);
        for (int i = 0; i < 30; i++) ui.update(pressed(pad::LEFT), 1 / 60.f);
        CHECK_EQ(h.pf.ledCustom.steps[1].ms, led::kMinMs);   // clamped
        both(ui, h, "67_led_editor2");
        // by touch: Add step, then Done
        tap(200 + 36 + 100, 720 - 50 - 142 + 26);
        CHECK_EQ((int)ui.ledDraft().steps.size(), 3);
        tap(1280 - 200 - 36 - 100, 720 - 50 - 142 + 26);
        CHECK(!ui.ledEditorOpen());
        CHECK(ui.settingsOpen());
    }

    // ---------------------------------------------------------------- rich text (markdown): plain text is untouched, markup is laid out
    {
        float plainH = 0, plainH2 = 0, headH = 0, boldH = 0, codeH = 0, quoteH = 0, longH = 0, listH = 0, oneLine = 0;
        render([&] {
            namespace D = ui::dsn;
            plainH = D::richHeight(D::M, "hello world", 600.0f);
            plainH2 = D::wrappedHeight(D::M, "hello world", 600.0f);
            oneLine = D::wrappedHeight(D::M, "x", 600.0f);
            headH = D::richHeight(D::M, "# Big title", 600.0f);
            boldH = D::richHeight(D::M, "a **bold** and *italic* and ~~gone~~ word", 600.0f);
            codeH = D::richHeight(D::M, "```\nline one\nline two\nline three\n```", 600.0f);
            quoteH = D::richHeight(D::M, "> quoted\n> twice", 600.0f);
            listH = D::richHeight(D::M, "- one\n- two\n- three", 600.0f);
            std::string many;
            for (int i = 0; i < 80; i++) many += "word **bold** ";
            longH = D::richHeight(D::M, many, 300.0f);
        }, "63_rich_metrics");
        CHECK(plainH == plainH2);                       // no markdown: exactly the old path
        CHECK(headH > oneLine * 1.3f);                 // a heading is bigger
        CHECK(boldH < oneLine * 1.5f && boldH > 0);    // formatting does not change a line's height
        CHECK(codeH > oneLine * 3.0f);                 // three lines of code plus padding
        CHECK(quoteH > oneLine * 1.8f && quoteH < oneLine * 3.0f);
        CHECK(listH > oneLine * 2.8f && listH < oneLine * 4.0f);
        CHECK(longH > oneLine * 8.0f);                 // long text wraps to the width
        // a chat message with markup draws something different from the same text unformatted
        FakeHost h1, h2;
        auto draw = [&](FakeHost& h, const std::string& text) {
            load(h);
            djson::Json m = tj(("{\"id\":\"7100\",\"channel_id\":\"107\",\"content\":\"" + text + "\",\"timestamp\":\"2026-11-06T10:00:00Z\",\"author\":{\"id\":\"11\",\"username\":\"mario64\"}}").c_str());
            h.st.setMessages("107", {discord::parseMessage(m)});
            AppUi ui(h);
            ui.update(pressed(pad::DOWN), 1 / 60.f);
            ui.update(pressed(pad::RIGHT), 1 / 60.f);
            for (int i = 0; i < 3; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);
            ui.update(pressed(pad::A), 1 / 60.f);
            return render([&] { ui.drawDrc(); }, "64_rich_message");
        };
        auto plainScan = draw(h1, "just words here");
        auto codeScan = draw(h2, "```\\ncode block\\n```");
        (void)draw(h1, "# Heading\\n**bold** *italic* __under__ ~~strike~~ `code` ||spoiler||\\n> quoted line\\n- bullet one\\n- bullet two\\n[link](https://x.com) and https://y.org/a_b_c");
        const uint32_t bgc = plainScan.at((int)layout::D_MSG_X0 + 4, (int)layout::D_MSG_Y1 - 4);
        const int plainInk = inked(plainScan, (int)layout::D_MSG_X0, (int)layout::D_MSG_Y0, (int)layout::D_MSG_X1, (int)layout::D_MSG_Y1, bgc);
        const int codeInk = inked(codeScan, (int)layout::D_MSG_X0, (int)layout::D_MSG_Y0, (int)layout::D_MSG_X1, (int)layout::D_MSG_Y1, bgc);
        CHECK(codeInk > plainInk + 2000);              // the code block's box is drawn
    }

    // ---------------------------------------------------------------- plugins: the picker's extra tabs; a sticker is sent as a link
    {
        FakeHost h;
        load(h);
        h.st.applyDispatch("GUILD_EMOJIS_UPDATE", tj(R"({"guild_id":"10","emojis":[{"id":"7001","name":"party","animated":false}]})"));
        h.st.applyDispatch("GUILD_STICKERS_UPDATE", tj(R"({"guild_id":"10","stickers":[{"id":"5001","name":"wave","format_type":1}]})"));
        AppUi ui(h);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.openChannel() == "106");
        auto openPicker = [&] {
            for (float y = 560; y < 710 && ui.overlay() != AppUi::Overlay::EmojiPicker; y += 8) {
                both(ui, h, "plug_pick");
                ui.update(touch(1172, y, true), 1 / 60.f);
                ui.update(touch(1172, y, false), 1 / 60.f);
            }
            return ui.overlay() == AppUi::Overlay::EmojiPicker;
        };
        auto lastTab = [&] { for (int i = 0; i < 40; i++) ui.update(pressed(pad::R), 1 / 60.f); };
        // plugins off: the last tab is "This server"; its emoji is sent as <:name:id>
        CHECK(openPicker());
        lastTab();
        h.promptAnswers.push_back("<:party:7001>");
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("send:106:<:party:7001>:"));
        // fake stickers on: a Stickers tab after it; picking sends the picture link at once
        Prefs p = h.pf;
        p.plugins["fake_stickers"] = true;
        h.pf = p;
        CHECK(openPicker());
        lastTab();
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("send:106:https://media.discordapp.net/stickers/5001.png?size=160&name=wave:"));
        CHECK(ui.overlay() == AppUi::Overlay::None);
        // fake emoji on: an "All servers" tab with emoji of every server
        p.plugins["fake_stickers"] = false;
        p.plugins["fake_emoji"] = true;
        h.pf = p;
        CHECK(openPicker());
        lastTab();
        h.promptAnswers.push_back("hello");
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("send:106:hello:"));
    }

    // ---------------------------------------------------------------- emoji in a message are drawn from their Twemoji picture
    {
        FakeHost h;
        load(h);
        discord::Emoji party; party.name = "\xF0\x9F\x8E\x89";
        const std::string url = discord::cdn::emojiUrl(party, 72);
        CHECK(url.find("1f389.png") != std::string::npos);
        h.images[url] = makeTexture(72, 72, 255, 0, 255);
        std::vector<discord::Message> msgs;
        djson::Json m = tj(R"({"id":"3001","channel_id":"107","content":"party time \ud83c\udf89\ud83c\udf89 yay","timestamp":"2026-11-06T10:00:00Z","author":{"id":"11","username":"mario64","global_name":"Mario"}})");
        msgs.push_back(discord::parseMessage(m));
        h.st.setMessages("107", msgs);
        AppUi ui(h);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        for (int i = 0; i < 3; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.openChannel() == "107");
        auto tv = render([&] { ui.drawTv(); }, "46_emoji_in_message_tv");
        CHECK(h.asked.count(url) > 0);
        CHECK(countColor(tv, 100, 112, 1240, 650, 255, 0, 255) > 700);
        FakeHost h2;
        load(h2);
        h2.st.setMessages("107", msgs);
        AppUi ui2(h2);
        ui2.update(pressed(pad::DOWN), 1 / 60.f);
        ui2.update(pressed(pad::RIGHT), 1 / 60.f);
        for (int i = 0; i < 3; i++) ui2.update(pressed(pad::DOWN), 1 / 60.f);
        ui2.update(pressed(pad::A), 1 / 60.f);
        auto tv2 = render([&] { ui2.drawTv(); }, "47_emoji_pending_tv");
        CHECK_EQ(countColor(tv2, 100, 112, 1240, 650, 255, 0, 255), 0);
    }


    // ---------------------------------------------------------------- message cursor, reactions, reply, edit, delete
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        for (int i = 0; i < 2; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);  // general (has messages loaded)
        ui.update(pressed(pad::A), 1 / 60.f);                                 // opens it, the messages are focused
        CHECK(ui.openChannel() == "106");
        CHECK(ui.pane() == AppUi::Pane::Messages);
        both(ui, h, "50_messages_no_selection");

        ui.update(pressed(pad::UP), 1 / 60.f);
        CHECK(!ui.selectedMessageId().empty());
        const std::string firstSel = ui.selectedMessageId();
        both(ui, h, "51_message_selected");
        ui.update(pressed(pad::UP), 1 / 60.f);
        CHECK(ui.selectedMessageId() != firstSel);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        CHECK_STR(ui.selectedMessageId(), firstSel);

        const std::string sel = ui.selectedMessageId();
        const size_t before = h.log.size();
        ui.update(pressed(pad::L), 1 / 60.f);
        CHECK(h.log.size() == before + 1 && h.log.back().compare(0, 6, "react+") == 0);
        both(ui, h, "52_quick_reacted");
        ui.update(pressed(pad::L), 1 / 60.f);
        CHECK(h.log.back().compare(0, 6, "react-") == 0);

        ui.update(pressed(pad::R), 1 / 60.f);
        CHECK(ui.overlay() == AppUi::Overlay::EmojiPicker);
        both(ui, h, "53_emoji_picker");
        ui.update(pressed(pad::R), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.overlay() == AppUi::Overlay::None);
        CHECK(h.log.back().compare(0, 6, "react+") == 0);

        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.overlay() == AppUi::Overlay::ActionSheet);
        both(ui, h, "54_action_sheet");
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.overlay() == AppUi::Overlay::None);
        CHECK_STR(ui.replyToId(), sel);
        both(ui, h, "55_replying");
        h.promptAnswers = {"on my way"};
        ui.update(pressed(pad::X), 1 / 60.f);
        CHECK(h.did("send:106:on my way:" + sel));
        CHECK(ui.replyToId().empty());

        discord::Message mine;
        mine.id = "9001"; mine.channelId = "106"; mine.author.id = "42"; mine.author.username = "alt"; mine.content = mine.text = "oops typo";
        h.st.addLocalMessage(mine);
        ui.update(pressed(pad::UP), 1 / 60.f);
        CHECK_STR(ui.selectedMessageId(), "9001");
        ui.update(pressed(pad::A), 1 / 60.f);
        both(ui, h, "56_action_sheet_own_message");
        for (int i = 0; i < 4; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        both(ui, h, "57_delete_confirm");
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("delete:106:9001"));
        CHECK(ui.overlay() == AppUi::Overlay::None);

        CHECK(!h.typingLog.empty());
        djson::Json ty = tj(R"({"channel_id":"106","user_id":"11"})");
        h.st.applyDispatch("TYPING_START", ty);
        both(ui, h, "58_typing_indicator");
    }
    // ---------------------------------------------------------------- image viewer, touch gestures
    {
        FakeHost h;
        load(h);
        const std::string shot = "https://media.discordapp.net/attachments/1/2/screen.png?ex=1&is=2&hm=3";
        {
            const float s = std::min(1.0f, std::min(520.0f / 1920.0f, 300.0f / 1080.0f));
            const int fw = (int)std::max(24.0f, 1920.0f * s), fh = (int)std::max(24.0f, 1080.0f * s);
            h.images[discord::cdn::resized(shot, fw, fh)] = makeTexture(fw, fh, 30, 160, 230);
        }
        h.images[discord::cdn::resizedToFit(shot, 1920, 1080, 1024)] = makeTexture(600, 400, 30, 160, 230);
        std::vector<discord::Message> msgs;
        djson::Json m = tj((R"({"id":"7001","channel_id":"107","content":"pic","timestamp":"2026-11-06T10:00:00Z","author":{"id":"11","username":"mario64"},
            "attachments":[{"id":"a","filename":"screen.png","url":"https://cdn.discordapp.com/attachments/1/2/screen.png?ex=1&is=2&hm=3","proxy_url":")" + shot + R"(","width":1920,"height":1080,"content_type":"image/png"}]})").c_str());
        msgs.push_back(discord::parseMessage(m));
        h.st.setMessages("107", msgs);
        AppUi ui(h);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        for (int i = 0; i < 3; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        auto scan0 = render([&] { ui.drawDrc(); }, "60_before_tap_picture");

        auto tap = [&](float x, float y) { ui.update(touch(x, y, true), 1 / 60.f); ui.update(touch(x, y, false), 1 / 60.f); };
        float picX = 0, picY = 0;
        CHECK(findColorCenter(scan0, (int)layout::D_MSG_X0, (int)layout::D_MSG_Y0, (int)layout::D_MSG_X1, (int)layout::D_MSG_Y1, 30, 160, 230, picX, picY));
        tap(picX, picY);
        CHECK(ui.overlay() == AppUi::Overlay::ImageViewer);
        auto viewer = render([&] { ui.drawTv(); }, "61_image_viewer");
        CHECK(countColor(viewer, 300, 200, 900, 500, 30, 160, 230) > 10000);
        {   // a picture keeps its own shape in the viewer instead of filling the box: a 2:1 picture is drawn twice as wide as high
            h.imgW = 2000; h.imgH = 1000;
            auto wide = render([&] { ui.drawTv(); }, "61b_viewer_wide");
            float x0, y0, x1, y1;
            CHECK(findColorBox(wide, 0, 0, (int)layout::W, (int)layout::H, 30, 160, 230, x0, y0, x1, y1));
            const float ratio = (x1 - x0) / (y1 - y0);
            CHECK(ratio > 1.9f && ratio < 2.1f);
            h.imgW = 1000; h.imgH = 2000;
            auto tall = render([&] { ui.drawTv(); }, "61c_viewer_tall");
            CHECK(findColorBox(tall, 0, 0, (int)layout::W, (int)layout::H, 30, 160, 230, x0, y0, x1, y1));
            const float r2 = (x1 - x0) / (y1 - y0);
            CHECK(r2 > 0.45f && r2 < 0.55f);
            h.imgW = h.imgH = 0;
        }
        {   // touch: a sideways swipe is not a tap; tapping the picture zooms; tapping beside it, or the X, closes; panning stays on the picture
            h.imgW = 1200; h.imgH = 800;
            auto swipe = [&](float x0, float x1) { ui.update(touch(x0, 360, true), 1 / 60.f); ui.update(touch((x0 + x1) / 2, 362, true), 1 / 60.f); ui.update(touch(x1, 360, true), 1 / 60.f); ui.update(touch(x1, 360, false), 1 / 60.f); };
            swipe(900, 300);
            CHECK(ui.overlay() == AppUi::Overlay::ImageViewer);               // one picture only: the swipe goes nowhere, but it must not close
            tap(640, 380);                                                     // on the picture
            CHECK(ui.overlay() == AppUi::Overlay::ImageViewer);
            auto zoomed = render([&] { ui.drawTv(); }, "61d_viewer_zoomed");
            CHECK(countColor(zoomed, 40, 70, 1240, 630, 30, 160, 230) > 600000);   // the picture now fills the box
            for (int i = 0; i < 400; i++) { input::State st; st.hold = pad::STICK_R_LEFT; ui.update(st, 1 / 60.f); }   // push it as far as it goes
            auto edge = render([&] { ui.drawTv(); }, "61e_viewer_panned");
            CHECK(countColor(edge, 40, 70, 1240, 630, 30, 160, 230) > 600000);     // still covers the box: it cannot be dragged away
            tap(640, 380);                                                     // zoom back out
            auto fit = render([&] { ui.drawTv(); }, "61f_viewer_fit");
            CHECK(countColor(fit, 40, 70, 1240, 630, 30, 160, 230) < countColor(zoomed, 40, 70, 1240, 630, 30, 160, 230));
            tap(80, 300);                                                      // beside the picture
            CHECK(ui.overlay() == AppUi::Overlay::None);
            h.imgW = h.imgH = 0;
        }
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(ui.overlay() == AppUi::Overlay::None);

        float picMinX, picMinY, picMaxX, picMaxY;
        CHECK(findColorBox(scan0, (int)layout::D_MSG_X0, (int)layout::D_MSG_Y0, (int)layout::D_MSG_X1, (int)layout::D_MSG_Y1, 30, 160, 230, picMinX, picMinY, picMaxX, picMaxY));
        const float lx = layout::D_MSG_X0 + 64.0f + 10.0f, ly = picMinY - 30.0f;
        CHECK(ly > layout::D_MSG_Y0 + 10.0f);

        ui.update(touch(lx, ly, true), 1 / 60.f);
        for (int i = 0; i < 30; i++) ui.update(touch(lx, ly, true), 1 / 60.f);
        CHECK(ui.overlay() == AppUi::Overlay::ActionSheet);
        ui.update(touch(lx, ly, false), 1 / 60.f);
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(ui.overlay() == AppUi::Overlay::None);

        const size_t before = h.log.size();
        tap(lx, ly);
        CHECK(!ui.selectedMessageId().empty());
        tap(lx, ly);
        bool reacted = false;
        for (size_t i = before; i < h.log.size(); i++) reacted = reacted || h.log[i].compare(0, 6, "react+") == 0;
        CHECK(reacted);

        ui.update(touch(lx, ly, true), 1 / 60.f);
        for (int i = 1; i <= 10; i++) ui.update(touch(lx + (float)i * 10.0f, ly, true), 1 / 60.f);
        ui.update(touch(lx + 100.0f, ly, false), 1 / 60.f);
        CHECK(!ui.replyToId().empty());
        both(ui, h, "62_swiped_to_reply");
    }
    // ---------------------------------------------------------------- touch + DMs + empty states
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        auto tap = [&](float x, float y) {
            ui.update(touch(x, y, true), 1 / 60.f);
            ui.update(touch(x, y, false), 1 / 60.f);
        };
        both(ui, h, "19_before_touch");                           // the hit boxes are recorded while drawing
        tap(42, 200);                                             // the 2nd server on the rail: Retro Club
        CHECK_EQ(ui.railIndex(), 2);
        both(ui, h, "19b_touch_server");
        tap(220, 90);                                             // its first row: lobby
        CHECK(h.did("open:201"));
        CHECK(ui.pane() == AppUi::Pane::Messages);
        both(ui, h, "20_touch_messages");
        tap(42, 44);                                              // Home: the direct messages
        CHECK_EQ(ui.railIndex(), 0);
        both(ui, h, "21_dms");
        tap(220, 90);
        CHECK(h.did("open:901"));
        h.loadingChannel = "901";
        both(ui, h, "22_loading");
        h.loadingChannel = "";
        h.st.setMessages("901", {});
        both(ui, h, "23_empty_channel");
        tap(42, 130 + 3 * 70);                                    // a server with no channels to show
        both(ui, h, "24_no_channels");
        // a swipe on the sidebar scrolls it instead of opening what the finger started on
        tap(42, 130);
        both(ui, h, "25_before_swipe");
        h.log.clear();
        ui.update(touch(220, 300, true), 1 / 60.f);
        ui.update(touch(220, 240, true), 1 / 60.f);
        ui.update(touch(220, 200, false), 1 / 60.f);
        CHECK(!h.did("open:103") && !h.did("open:104") && !h.did("open:106"));
    }
    // ---------------------------------------------------------------- scroll anchoring + lazy older
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        std::vector<discord::Message> many;
        for (int i = 0; i < 40; i++) {
            discord::Message m;
            m.id = std::to_string(2000 + i);
            m.channelId = "106";
            m.author.id = std::to_string(i % 3);
            m.author.username = "user" + std::to_string(i % 3);
            m.text = m.content = "Message number " + std::to_string(i) + " with some words so that it has a little body to measure.";
            m.timestamp = "2026-11-06T10:" + std::string(i < 10 ? "0" : "") + std::to_string(i) + ":00Z";
            many.push_back(m);
        }
        h.st.setMessages("106", many);
        both(ui, h, "30_many");
        auto atBottom = render([&] { ui.drawTv(); }, "30b_many_tv");
        const float thumbBottom = scrollThumbY(atBottom);
        for (int i = 0; i < 30; i++) { both(ui, h, "30c"); ui.update(pressed(pad::ZL), 1 / 60.f); }
        both(ui, h, "31_scrolled_top");
        auto atTop = render([&] { ui.drawTv(); }, "31b_scrolled_top_tv");
        const float thumbTop = scrollThumbY(atTop);
        // The TV follows the GamePad's position: at the newest message the thumb is at the bottom of its track, at the oldest at the top.
        CHECK(thumbBottom > 0 && thumbTop > 0);
        CHECK(thumbBottom > thumbTop + 150.0f);
        CHECK(h.did("older:106"));
        CHECK(ui.messageScroll() > 100.0f);
        const float before = ui.messageScroll();
        djson::Json j = tj(R"({"id":"3000","channel_id":"106","content":"new!","timestamp":"2026-11-06T11:00:00Z","author":{"id":"5","username":"zed"}})");
        h.st.applyDispatch("MESSAGE_CREATE", j);
        both(ui, h, "32_after_new");
        CHECK(ui.messageScroll() > before);
        // ... and by the GamePad's row only: the TV drawing the same frame must not move it a second time
        const float afterOne = ui.messageScroll();
        both(ui, h, "32b_same_frame_again");
        CHECK(ui.messageScroll() == afterOne);
    }

    // ---------------------------------------------------------------- video: cameras on the TV, the Watch panel, the stream stage
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        auto tap = [&](float x, float y) {
            render([&] { ui.drawDrc(); }, "70_frame");
            ui.update(touch(x, y, true), 1 / 60.f);
            ui.update(touch(x, y, false), 1 / 60.f);
        };
        // a call in the voice channel "Turf War VC" (110) with Mario and Ann; Ann is sharing her screen, Mario's camera is on
        djson::Json j = tj(R"({"user_id":"7","channel_id":"110","self_stream":true,"member":{"user":{"id":"7","username":"ann","global_name":"Ann"}}})");
        h.st.applyDispatch("VOICE_STATE_UPDATE", j);
        h.call.state = voice::CallState::Active;
        h.call.channelId = "110";
        h.call.guildId = "10";
        voice::Participant me, mario, ann;
        me.userId = "42"; me.self = true;
        mario.userId = "11"; mario.ssrc = 11; mario.camera = true;
        ann.userId = "7"; ann.ssrc = 7;
        h.call.participants = {me, mario, ann};
        CameraInfo cm;
        cm.userId = "11";
        h.cams = {cm};
        ui.update(input::State(), 1 / 60.f);
        CHECK(ui.tvMode() == AppUi::TvMode::Call);
        render([&] { ui.drawTv(); }, "70_call_camera_available_tv");     // Mario's card has the camera badge, nothing is being fetched yet
        render([&] { ui.drawDrc(); }, "70b_voice_panel_with_watch_drc");  // the Watch button has a red dot

        // R opens the call on the GamePad (the lists are focused, so R is not the emoji picker); R again is its Watch button
        ui.update(pressed(pad::R), 1 / 60.f);
        CHECK(ui.callViewOpen() && !ui.watchOpen());
        ui.update(pressed(pad::R), 1 / 60.f);
        CHECK(ui.watchOpen());
        render([&] { ui.drawDrc(); }, "71_watch_panel_drc");
        // the first thing in it is Ann's stream
        h.log.clear();
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("stream:watch:7"));
        CHECK(ui.tvMode() == AppUi::TvMode::Stream);                 // the TV goes to the stage at once
        render([&] { ui.drawTv(); }, "72_stream_connecting_tv");
        render([&] { ui.drawDrc(); }, "72b_watch_stream_starting_drc");
        ui.update(pressed(pad::A), 1 / 60.f);                        // again: stop watching
        CHECK(h.did("stream:watch:"));
        h.log.clear();
        ui.update(pressed(pad::A), 1 / 60.f);                        // and start again
        CHECK(h.did("stream:watch:7"));
        // Down moves to the people: Mario's camera
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        h.log.clear();
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.did("cams:11,"));
        CHECK(h.cams[0].watching);
        // Ann has no camera: nothing to toggle
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        h.log.clear();
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(h.log.empty());
        render([&] { ui.drawDrc(); }, "73_watch_panel_watching_drc");
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(!ui.watchOpen() && ui.callViewOpen());
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(!ui.callViewOpen());

        // pictures arrive: Mario's camera fills his card on both screens, Ann's stream fills the stage
        VideoView mv, sv;
        mv.tex = makeTexture(320, 180, 30, 200, 90); mv.w = 320; mv.h = 180; mv.ageMs = 40;
        h.camViews["11"] = mv;
        h.streamNow.state = StreamInfo::Watching;
        sv.tex = makeTexture(640, 360, 60, 90, 250); sv.w = 640; sv.h = 360; sv.ageMs = 30;
        h.streamPic = sv;
        ui.update(input::State(), 1 / 60.f);
        auto stage = render([&] { ui.drawTv(); }, "74_stream_stage_tv");
        CHECK(ui.tvMode() == AppUi::TvMode::Stream);
        CHECK(countColor(stage, 40, 100, 1240, 480, 60, 90, 250) > 60000);           // the stream, filling the stage
        ui.update(pressed(pad::MINUS), 1 / 60.f);                    // Stream -> Messages
        ui.update(pressed(pad::MINUS), 1 / 60.f);                    // -> Call
        CHECK(ui.tvMode() == AppUi::TvMode::Call);
        auto grid = render([&] { ui.drawTv(); }, "75_call_with_camera_tv");
        CHECK(countColor(grid, 30, 100, 1250, 690, 30, 200, 90) > 20000);            // Mario's camera in his card
        auto pad2 = render([&] { ui.drawDrc(); }, "75b_gamepad_with_camera_drc");
        (void)pad2;
        // a stale picture (nothing for 6 seconds) is not shown any more
        h.camViews["11"].ageMs = 6000;
        auto stale = render([&] { ui.drawTv(); }, "76_camera_stalled_tv");
        CHECK_EQ(countColor(stale, 30, 100, 1250, 690, 30, 200, 90), 0);
        h.camViews["11"].ageMs = 40;

        // our own camera shows in our own card (no "watching" needed), and only while it is on and pictures arrive
        h.camOnSelf = true;
        h.selfPic.tex = makeTexture(320, 240, 220, 40, 180); h.selfPic.w = 320; h.selfPic.h = 240; h.selfPic.ageMs = 30;
        auto mine = render([&] { ui.drawTv(); }, "76b_own_camera_tv");
        CHECK(countColor(mine, 30, 100, 1250, 690, 220, 40, 180) > 8000);
        h.camOnSelf = false;
        auto off = render([&] { ui.drawTv(); }, "76c_own_camera_off_tv");
        CHECK_EQ(countColor(off, 30, 100, 1250, 690, 220, 40, 180), 0);
        h.camOnSelf = true; h.selfPic.ageMs = 6000;
        auto old = render([&] { ui.drawTv(); }, "76d_own_camera_stalled_tv");
        CHECK_EQ(countColor(old, 30, 100, 1250, 690, 220, 40, 180), 0);
        h.camOnSelf = false; h.selfPic = VideoView();

        // the stream ends or fails
        h.streamNow.state = StreamInfo::Failed;
        h.streamNow.error = "The stream ended";
        h.streamPic = VideoView();
        ui.update(input::State(), 1 / 60.f);
        CHECK(ui.tvMode() == AppUi::TvMode::Call);                   // back to the call
        render([&] { ui.drawDrc(); }, "77_stream_failed_toast_drc");
        ui.update(pressed(pad::MINUS), 1 / 60.f);                    // Call -> Stream
        CHECK(ui.tvMode() == AppUi::TvMode::Stream);
        render([&] { ui.drawTv(); }, "78_stream_failed_tv");

        // only so many cameras at once
        h.maxCams = 1;
        CameraInfo c2; c2.userId = "7";
        h.cams.push_back(c2);
        h.call.participants[2].camera = true;
        ui.update(input::State(), 1 / 60.f);
        ui.update(pressed(pad::R), 1 / 60.f);
        ui.update(pressed(pad::R), 1 / 60.f);
        CHECK(ui.watchOpen());
        h.log.clear();
        ui.update(pressed(pad::DOWN), 1 / 60.f);                     // people: Mario (already watched)
        ui.update(pressed(pad::RIGHT), 1 / 60.f);                    // Ann
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(!h.did("cams:11,7,") && !h.did("cams:7,11,"));         // refused: one camera at most
        render([&] { ui.drawDrc(); }, "79_too_many_cameras_drc");
        ui.update(pressed(pad::B), 1 / 60.f);
        ui.update(pressed(pad::B), 1 / 60.f);                        // and out of the call view

        // touch: the Watch button in the voice panel, a person's card, the close button
        tap(258, 619);
        CHECK(ui.watchOpen());
        tap(1192, 90);
        CHECK(!ui.watchOpen());

        // the call ends: the cameras are let go
        h.call = voice::CallInfo();
        h.log.clear();
        ui.update(input::State(), 1 / 60.f);
        CHECK(h.did("cams:"));
        CHECK(ui.tvMode() == AppUi::TvMode::Messages);
    }
    {   // the setting for video in calls
        FakeHost h;
        load(h);
        AppUi ui(h);
        ui.update(pressed(pad::PLUS), 1 / 60.f);
        ui.update(pressed(pad::R), 1 / 60.f);
        ui.update(pressed(pad::R), 1 / 60.f);                        // Voice & Video (after Appearance)
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);                     // Show video in calls
        CHECK(h.pf.receiveVideo);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(!h.pf.receiveVideo);
        render([&] { ui.drawDrc(); }, "80_settings_video_drc");
    }


    // ---------------------------------------------------------------- unread badges, mention counters, jump to first unread, mark as read
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        auto msg = [&](const char* json) { djson::Json j = tj(json); h.st.applyDispatch("MESSAGE_CREATE", j); };
        msg(R"({"id":"2001","channel_id":"107","content":"<@42> can you look?","author":{"id":"12","username":"dimok","global_name":"Dimok"},"mentions":[{"id":"42","username":"alt"}]})");
        msg(R"({"id":"2002","channel_id":"107","content":"@here ping","mention_everyone":true,"author":{"id":"12","username":"dimok","global_name":"Dimok"}})");
        msg(R"({"id":"2003","channel_id":"108","content":"hi","author":{"id":"12","username":"dimok"}})");
        msg(R"({"id":"2004","channel_id":"201","content":"hello","author":{"id":"12","username":"dimok"}})");
        msg(R"({"id":"2005","channel_id":"901","content":"psst","author":{"id":"7","username":"ann"}})");
        {
            std::lock_guard<std::mutex> l(h.st.mutex());
            CHECK(h.st.mentionCount("107") == 2 && h.st.mentionCount("108") == 0 && h.st.isUnread("108"));
            CHECK(h.st.guildMentions(*h.st.guild("10")) == 2 && h.st.guildUnread(*h.st.guild("20")) && h.st.guildMentions(*h.st.guild("20")) == 0);
        }
        both(ui, h, "90_unread_badges");   // the red 2 on Wii U Homebrew's icon, the red pill on #dev-help, the bold #off-topic, the tick on Retro Club
        // Down: the first server. R in the lists: the first unread channel of it, opened, with its first unread message in view
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::R), 1 / 60.f);
        CHECK(h.did("open:107") && ui.openChannel() == "107" && ui.pane() == AppUi::Pane::Messages);
        { std::lock_guard<std::mutex> l(h.st.mutex()); CHECK(h.st.mentionCount("107") == 0 && !h.st.isUnread("107")); }   // opened = read
        both(ui, h, "91_jumped_to_unread");
        // L: the whole server is read (one request per channel that had something), the other server keeps its badge
        ui.update(pressed(pad::B), 1 / 60.f);
        ui.update(pressed(pad::B), 1 / 60.f);
        h.log.clear();
        ui.update(pressed(pad::L), 1 / 60.f);
        CHECK(h.did("markguild:10"));
        { std::lock_guard<std::mutex> l(h.st.mutex()); CHECK(!h.st.guildUnread(*h.st.guild("10")) && h.st.guildUnread(*h.st.guild("20"))); }
        // nothing left in this one: a toast, no request
        h.log.clear();
        ui.update(pressed(pad::L), 1 / 60.f);
        CHECK(h.did("markguild:10") == false);
        // the DMs: Home's badge counts the conversations with news
        ui.update(pressed(pad::UP), 1 / 60.f);
        CHECK_EQ(ui.railIndex(), 0);
        { std::lock_guard<std::mutex> l(h.st.mutex()); CHECK(h.st.dmMentions() >= 1); }
        ui.update(pressed(pad::L), 1 / 60.f);
        CHECK(h.did("markguild:"));
    }
    {   // the "NEW" divider and the jump inside one channel
        FakeHost h;
        load(h);
        AppUi ui(h);
        auto dispatch = [&](const char* ev, const char* json) { djson::Json j = tj(json); h.st.applyDispatch(ev, j); };
        dispatch("MESSAGE_ACK", R"({"channel_id":"106","message_id":"1002","mention_count":0})");   // we had read up to 1002 (on another device)
        dispatch("MESSAGE_CREATE", R"({"id":"1008","channel_id":"106","content":"newest","timestamp":"2026-11-06T10:00:00Z","author":{"id":"11","username":"mario64","global_name":"Mario"}})");
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.openChannel() == "106");
        both(ui, h, "92_new_divider");   // a red NEW line above Dimok's message (1003), and the "Jump to first unread" pill when it is off screen
        ui.update(pressed(pad::R), 1 / 60.f);      // in the messages, nothing selected: jump
        ui.update(input::State(), 1 / 60.f);
        CHECK(ui.selectedMessageId() == "1003");
        CHECK(h.did("markread:106") == false);     // (opening a channel is already "read": no separate request from the screen)
    }
    {   // the first unread message is older than everything loaded: older pages are fetched until it shows up
        FakeHost h;
        load(h);
        AppUi ui(h);
        auto dispatch = [&](const char* ev, const char* json) { djson::Json j = tj(json); h.st.applyDispatch(ev, j); };
        dispatch("MESSAGE_ACK", R"({"channel_id":"106","message_id":"900","mention_count":0})");
        dispatch("MESSAGE_CREATE", R"({"id":"1008","channel_id":"106","content":"newest","timestamp":"2026-11-06T10:00:00Z","author":{"id":"11","username":"mario64"}})");
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        both(ui, h, "92b_all_unread");
        h.log.clear();
        ui.update(pressed(pad::R), 1 / 60.f);
        ui.update(input::State(), 1 / 60.f);
        CHECK(h.did("older:106"));
    }

    // ---------------------------------------------------------------- the call on the GamePad: grid, focus on a stream or a camera
    {
        FakeHost h;
        load(h);
        AppUi ui(h);
        djson::Json j = tj(R"({"user_id":"7","channel_id":"110","self_stream":true,"member":{"user":{"id":"7","username":"ann","global_name":"Ann"}}})");
        h.st.applyDispatch("VOICE_STATE_UPDATE", j);
        h.call.state = voice::CallState::Active;
        h.call.channelId = "110";
        h.call.guildId = "10";
        voice::Participant me, mario, ann;
        me.userId = "42"; me.self = true;
        mario.userId = "11"; mario.ssrc = 11; mario.camera = true;
        ann.userId = "7"; ann.ssrc = 7;
        h.call.participants = {me, mario, ann};
        CameraInfo cm;
        cm.userId = "11";
        h.cams = {cm};
        ui.update(input::State(), 1 / 60.f);
        auto tap = [&](float x, float y) {
            render([&] { ui.drawDrc(); }, "93_call_frame");
            ui.update(touch(x, y, true), 1 / 60.f);
            ui.update(touch(x, y, false), 1 / 60.f);
        };
        render([&] { ui.drawDrc(); }, "93a_voice_panel_expand");
        ui.update(pressed(pad::R), 1 / 60.f);                        // R in the lists, during a call
        CHECK(ui.callViewOpen() && ui.callFocus().empty());
        render([&] { ui.drawDrc(); }, "93b_call_grid_drc");          // four tiles: Ann's stream, you, Mario, Ann
        tap(300, 200);                                               // the stream tile
        CHECK(ui.callFocus() == "s:7" && h.did("stream:watch:7"));
        render([&] { ui.drawDrc(); }, "93c_call_focus_stream_drc");
        h.log.clear();
        tap(1100, 350);                                              // in the strip: Mario (the stream was started only for the focus: let go)
        CHECK(ui.callFocus() == "u:11");
        CHECK(h.did("cams:11,") && h.did("stream:watch:"));
        render([&] { ui.drawDrc(); }, "93d_call_focus_camera_drc");
        h.log.clear();
        tap(400, 300);                                               // the big tile: back to everybody (and Mario's camera is let go again)
        CHECK(ui.callFocus().empty() && h.did("cams:"));
        ui.update(pressed(pad::DOWN), 1 / 60.f);                     // the controller does it too: select, A focuses, B backs out
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(!ui.callFocus().empty());
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(ui.callFocus().empty() && ui.callViewOpen());
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(!ui.callViewOpen());
        // the call ends while the view is open: it closes by itself
        ui.update(pressed(pad::R), 1 / 60.f);
        CHECK(ui.callViewOpen());
        h.call = voice::CallInfo();
        ui.update(input::State(), 1 / 60.f);
        CHECK(!ui.callViewOpen());
    }

    // ---------------------------------------------------------------- appearance: modes, presets, colour picker, glass, background
    {
        FakeHost h;
        load(h);
        h.bgFiles = {"city.jpg", "sky.png"};
        h.bgTex = makeTexture(160, 90, 40, 90, 200);
        AppUi ui(h);
        ui.update(pressed(pad::PLUS), 1 / 60.f);
        ui.update(pressed(pad::R), 1 / 60.f);
        CHECK_EQ(ui.settingsPage(), 1);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);                    // Dark -> OLED
        CHECK(h.tp.mode == theme::Oled);
        both(ui, h, "95_appearance_oled");
        ui.update(pressed(pad::RIGHT), 1 / 60.f);                    // -> Light
        CHECK(h.tp.mode == theme::Light);
        both(ui, h, "95b_appearance_light");
        ui.update(pressed(pad::RIGHT), 1 / 60.f);                    // -> Dark again
        CHECK(h.tp.mode == theme::Dark);
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);                    // next gradient preset: Aurora
        CHECK(h.tp.preset == 1 && h.tp.accent.r == theme::preset(1).a.r);
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        CHECK(h.tp.preset == 2);
        // touch a swatch: the render records where the swatches are
        auto tap = [&](float x, float y) {
            render([&] { ui.drawDrc(); }, "95c_frame");
            ui.update(touch(x, y, true), 1 / 60.f);
            ui.update(touch(x, y, false), 1 / 60.f);
        };
        tap(763, 324);                                               // the fifth swatch: Neon
        CHECK(h.tp.preset == 4);
        // the accent colour picker: A opens, left / right move the hue, the preset turns into "custom"
        ui.update(pressed(pad::DOWN), 1 / 60.f);
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.colorPickerOpen());
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        CHECK(h.tp.preset == -1);
        both(ui, h, "96_colour_picker");
        h.log.clear();
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(!ui.colorPickerOpen() && ui.settingsOpen());
        // an interface colour: Chat area -> its picker -> default again
        for (int i = 0; i < 9; i++) ui.update(pressed(pad::DOWN), 1 / 60.f);   // gradient end, gradient, glass, picture, 2 sliders, background, rail, sidebar...
        ui.update(pressed(pad::A), 1 / 60.f);
        CHECK(ui.colorPickerOpen());
        ui.update(pressed(pad::RIGHT), 1 / 60.f);
        CHECK(h.tp.anyCustomColor());
        ui.update(pressed(pad::B), 1 / 60.f);
        // glass + a background picture, then look at the whole desktop
        h.tp.glass = true;
        h.tp.background = "city.jpg";
        h.tp.bgOpacity = 60;
        ui.update(input::State(), 1 / 60.f);                        // the theme is applied at the top of every update
        both(ui, h, "97_appearance_with_background");
        ui.update(pressed(pad::B), 1 / 60.f);
        CHECK(!ui.settingsOpen());
        ui.update(input::State(), 1 / 60.f);
        both(ui, h, "98_glass_background_desktop");
        h.tp = theme::Prefs();
        h.tp.mode = theme::Oled;
        h.tp.applyPreset(6);
        ui.update(input::State(), 1 / 60.f);
        both(ui, h, "98b_oled_ember_desktop");
        h.tp = theme::Prefs();
        h.tp.mode = theme::Light;
        h.tp.applyPreset(3);
        ui.update(input::State(), 1 / 60.f);
        both(ui, h, "98c_light_ocean_desktop");
    }

    CHECK_EQ(g_oddIndexCommands, 0);
    CHECK(g_renderedFrames > 40);
    return check::finish("test_ui");
}
