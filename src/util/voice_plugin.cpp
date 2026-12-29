#include "voice_plugin.h"

#include <sys/stat.h>

#include <cstdint>
#include <cstdio>

#include <mbedtls/sha256.h>
#include <zlib.h>

#include <nlohmann/json.hpp>

#include "json_safe.h"

namespace dcu {
namespace voiceplugin {
namespace {

constexpr size_t kMaxModule = 2 * 1024 * 1024;

bool inflateRaw(const char* in, size_t n, std::string& out) {
    z_stream z = {};
    if (inflateInit2(&z, -MAX_WBITS) != Z_OK) return false;
    z.next_in = (Bytef*)in;
    z.avail_in = (uInt)n;
    z.next_out = (Bytef*)&out[0];
    z.avail_out = (uInt)out.size();
    const bool ok = inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out == out.size();
    inflateEnd(&z);
    return ok;
}

bool endsWith(const std::string& s, const std::string& end) {
    return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

uint32_t le(const std::string& s, size_t at, int bytes) {
    uint32_t v = 0;
    for (int i = bytes - 1; i >= 0; i--) v = (v << 8) | (uint8_t)s[at + (size_t)i];
    return v;
}

bool writeFile(const std::string& path, const std::string& data) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = (std::fclose(f) == 0) && ok;
    return ok;
}

std::string readFile(const std::string& path) {
    std::string out;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return out;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 && out.size() <= kMaxModule) out.append(buf, n);
    std::fclose(f);
    return out;
}

} // namespace

bool parseRelease(const std::string& json, Asset& out) {
    djson::Json doc;
    if (!djson::parse(json, doc, 512u * 1024u)) return false;
    const djson::View root(doc);
    Asset best;
    bool found = false;
    for (const djson::View& a : root["assets"].items(30)) {
        const std::string name = a.str("name", 120), url = a.str("browser_download_url", 500);
        const bool raw = name == kAudioBridge;
        if (!raw && (found || !endsWith(name, ".zip"))) continue;
        if (url.compare(0, 19, "https://github.com/") != 0) continue;   // only ever from GitHub
        const std::string digest = a.str("digest", 80), kind = "sha256:";
        best.url = url;
        best.zip = !raw;
        best.sha256 = digest.compare(0, kind.size(), kind) == 0 ? digest.substr(kind.size()) : "";
        found = true;
        if (raw) break;
    }
    best.tag = root.str("tag_name", 30);
    if (found) out = best;
    return found;
}

bool unzipModule(const std::string& zip, std::string& module, std::string& error) {
    error = "the downloaded ZIP is damaged";
    if (zip.size() < 22) return false;
    size_t end = zip.size() - 22; // the end record is followed by at most a 64 KB comment
    const size_t stop = zip.size() > 22 + 65535 ? zip.size() - 22 - 65535 : 0;
    while (le(zip, end, 4) != 0x06054b50u) {
        if (end == stop) return false;
        end--;
    }
    size_t at = le(zip, end + 16, 4);
    for (uint32_t i = 0, count = le(zip, end + 10, 2); i < count; i++) {
        if (at + 46 > zip.size() || le(zip, at, 4) != 0x02014b50u) return false;
        const uint32_t method = le(zip, at + 10, 2), crc = le(zip, at + 16, 4), packed = le(zip, at + 20, 4),
                       size = le(zip, at + 24, 4), nameLen = le(zip, at + 28, 2),
                       skip = le(zip, at + 30, 2) + le(zip, at + 32, 2), local = le(zip, at + 42, 4);
        if (at + 46 + nameLen > zip.size()) return false;
        const std::string name = zip.substr(at + 46, nameLen);
        at += 46 + nameLen + skip;
        const size_t slash = name.rfind('/');
        if (name.substr(slash == std::string::npos ? 0 : slash + 1) != kAudioBridge) continue;
        if (local + 30 > zip.size() || le(zip, local, 4) != 0x04034b50u) return false;
        const size_t data = local + 30 + le(zip, local + 26, 2) + le(zip, local + 28, 2);
        if (data > zip.size() || packed > zip.size() - data || size == 0 || size > kMaxModule) return false;
        std::string out(size, '\0');
        if (method == 0 && packed == size) {
            out = zip.substr(data, size);
        } else if (method != 8 || !inflateRaw(zip.data() + data, packed, out)) {
            return false;
        }
        if ((uint32_t)::crc32(0, (const Bytef*)out.data(), (uInt)out.size()) != crc) return false;
        module.swap(out);
        error.clear();
        return true;
    }
    error = std::string("the release has no ") + kAudioBridge;
    return false;
}

std::string sha256Hex(const std::string& data) {
    unsigned char h[32];
    mbedtls_sha256_ret((const unsigned char*)data.data(), data.size(), h, 0);
    char hex[65];
    for (int i = 0; i < 32; i++) std::snprintf(hex + i * 2, 3, "%02x", h[i]);
    return std::string(hex, 64);
}

bool download(const Fetch& fetch, std::string& module, std::string& tag, std::string& error) {
    std::string json, body;
    if (!fetch(kApiUrl, json, error)) return false;
    Asset a;
    if (!parseRelease(json, a)) { error = "GitHub's answer has no AudioBridge download"; return false; }
    if (!fetch(a.url, body, error)) return false;
    if (!a.sha256.empty() && sha256Hex(body) != a.sha256) { error = "the download does not match its checksum"; return false; }
    std::string m;
    if (a.zip) {
        if (!unzipModule(body, m, error)) return false;
    } else {
        m.swap(body);
    }
    if (m.size() > kMaxModule || m.compare(0, 4, "\x7f" "ELF") != 0) { error = "the download is not a Wii U module"; return false; }
    module.swap(m);
    tag = a.tag;
    return true;
}

bool install(const std::string& module, const std::string& tag, const Paths& p, std::string& error) {
    const std::string& modulesDir = p.modules;
    const std::string& workDir = p.work;
    mkdir(modulesDir.c_str(), 0777);
    mkdir(workDir.c_str(), 0777);
    // Temporary and backup copies live outside the modules folder, so the loader never sees them.
    const std::string target = modulesDir + "/" + kAudioBridge;
    const std::string fresh = workDir + "/audiobridge.new", backup = workDir + "/audiobridge.wms.bak";
    if (!writeFile(fresh, module) || readFile(fresh) != module) {
        std::remove(fresh.c_str());
        error = "could not write to the SD card";
        return false;
    }
    const bool had = isFile(target);
    if (had) {
        std::remove(backup.c_str());
        if (std::rename(target.c_str(), backup.c_str()) != 0) {
            std::remove(fresh.c_str());
            error = "could not move the old module aside";
            return false;
        }
    }
    if (std::rename(fresh.c_str(), target.c_str()) != 0) {
        if (had) std::rename(backup.c_str(), target.c_str());
        std::remove(fresh.c_str());
        error = "could not put the module in place";
        return false;
    }
    writeFile(workDir + "/audiobridge.version", tag);
    return true;
}

State read(const Paths& p) {
    State s;
    const Status st = status(p.plugins);
    s.installed = st.installed;
    s.enabled = st.enabled;
    s.bridgePresent = isFile(p.modules + "/" + kAudioBridge);
    s.bridgeTag = readFile(p.work + "/audiobridge.version");
    if (s.bridgeTag.size() > 32) s.bridgeTag.clear();
    for (const Other& o : kOthers)
        if (isFile(p.plugins + "/" + o.file)) s.othersOn += (s.othersOn.empty() ? "" : ", ") + std::string(o.name);
    return s;
}

Message run(Action action, const Paths& p, const Fetch& fetch, const std::function<bool()>& cancelled) {
    Message m;
    const State before = read(p);
    if (action == Action::Disable) {
        const Change c = disable(p.plugins);
        if (c.result != Result::Ok) return {"Still on", "Could not rename " + c.failedFile + ". Is the SD card locked?", true, false};
        return {"Voice in games off", "Turn the console off and on to apply it.", false, true};
    }
    if (action == Action::Enable && !before.installed)
        return {"Plugin not found", "diiscordu_voice.wps.disabled is not in sd:/wiiu/environments/aroma/plugins. Reinstall DiiscordU's full release ZIP.", true, false};

    std::string installedNow;
    if (action == Action::UpdateBridge || !before.bridgePresent) {
        std::string module, tag, error;
        const bool got = download(fetch, module, tag, error);
        if (cancelled && cancelled()) return m;
        if (!got || !install(module, tag, p, error))
            return {action == Action::Enable ? "Not turned on" : "AudioBridge not changed",
                    "AudioBridge could not be installed: " + error + ". No plugin was changed.", true, false};
        installedNow = tag;
    }
    if (action == Action::UpdateBridge)
        return {"AudioBridge installed", "Version " + installedNow + ". Turn the console off and on to use it.", false, true};

    const Change c = enable(p.plugins, p.modules);
    if (c.result != Result::Ok)
        return {"Not turned on", "Could not rename " + c.failedFile + ". Is the SD card locked?", true, !installedNow.empty()};
    std::string text = installedNow.empty() ? "" : "AudioBridge " + installedNow + " is installed.\n";
    std::string off;
    for (const std::string& n : c.turnedOff) off += (off.empty() ? "" : ", ") + n;
    if (!off.empty()) text += "Turned off: " + off + ".\n";
    text += "Turn the console off and on to start it.";
    return {"Voice in games on", text, false, true};
}

} // namespace voiceplugin
} // namespace dcu
