// Settings > Voice in Games (util/voice_plugin.h) on a temporary SD folder with a fake GitHub: the other AudioBridge
// plugins are never left on beside the voice plugin, AudioBridge is downloaded only when needed and verified.
#include "check.h"
#include "util/voice_plugin.h"

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unistd.h>

using namespace dcu::voiceplugin;

static std::string get(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}
static void put(const std::string& path, const std::string& body) { std::ofstream(path, std::ios::binary) << body; }
static void sh(const std::string& cmd) { CHECK_EQ(std::system(cmd.c_str()), 0); }

int main() {
    char tmpl[] = "/tmp/dcu_voice_XXXXXX";
    const std::string root = mkdtemp(tmpl);
    const Paths p{root + "/plugins", root + "/modules", root + "/work"};
    std::string module = "\x7f" "ELF";
    for (int i = 0; i < 20000; i++) module += (char)('a' + i % 23);
    const std::string inside = root + "/in/wiiu/environments/aroma/modules";
    sh("mkdir -p '" + inside + "' '" + p.plugins + "' '" + p.work + "'");
    put(inside + "/homebrew_audiobridge.wms", module);
    sh("cd '" + root + "/in' && zip -qr ../bridge.zip .");
    const std::string zip = get(root + "/bridge.zip");

    int asked = 0;
    bool online = false;
    const Fetch fetch = [&](const std::string& url, std::string& body, std::string& error) {
        asked++;
        if (!online) { error = "no connection"; return false; }
        body = url == kApiUrl ? R"({"tag_name":"v1.2.0","assets":[{"name":"b.zip","digest":"sha256:)" + sha256Hex(zip) +
                                    R"(","browser_download_url":"https://github.com/a/b/x.zip"}]})"
                              : zip;
        return true;
    };
    const auto never = [] { return false; };
    const std::string voice = p.plugins + "/diiscordu_voice.wps", ufin = p.plugins + "/ufin_background_music.wps";

    CHECK(run(Action::Enable, p, fetch, never).error);                 // plugin not on the card
    put(voice + ".disabled", "voice");
    put(ufin, "ufin");
    Message m = run(Action::Enable, p, fetch, never);                  // offline and no module: nothing changes
    CHECK(m.error);
    CHECK(isFile(ufin) && !isFile(voice));

    online = true;
    m = run(Action::Enable, p, fetch, never);
    CHECK(!m.error && m.changed);
    CHECK(isFile(voice) && !isFile(ufin) && isFile(ufin + ".disabled"));
    CHECK(get(p.modules + "/homebrew_audiobridge.wms") == module);
    CHECK_STR(read(p).bridgeTag, "v1.2.0");
    CHECK(run(Action::Disable, p, fetch, never).changed);
    CHECK(!isFile(voice) && !isFile(ufin));

    asked = 0;
    online = false;
    CHECK(!run(Action::Enable, p, fetch, never).error);                // module present: no download
    CHECK_EQ(asked, 0);

    online = true;
    put(p.modules + "/homebrew_audiobridge.wms", "old");
    CHECK(run(Action::UpdateBridge, p, fetch, [] { return true; }).title.empty());   // cancelled: nothing written
    CHECK_STR(get(p.modules + "/homebrew_audiobridge.wms"), "old");
    CHECK(!run(Action::UpdateBridge, p, fetch, never).error);
    CHECK(get(p.modules + "/homebrew_audiobridge.wms") == module);
    CHECK_STR(get(p.work + "/audiobridge.wms.bak"), "old");

    put(ufin, "ufin");                                                 // Ufin's switched on since
    CHECK(checkAtStartup(p.plugins) == Startup::SwitchedOff);
    CHECK(!isFile(voice) && isFile(ufin));

    sh("rm -rf '" + root + "'");
    return check::finish("test_voice_plugin");
}
