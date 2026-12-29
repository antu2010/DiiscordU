// voice_plugin.h -- switching the DiiscordU Voice plugin on and off from inside DiiscordU.
//
// Aroma only loads files ending in ".wps", once, when the console starts. So a plugin is switched off by renaming
// it to "<name>.wps.disabled" and on by renaming it back; either takes effect after a restart of the console.
// The other plugins that use AudioBridge (kOthers) must never be on together with DiiscordU Voice: together they
// use more memory than the plugin system has. Every change here keeps that rule, or changes nothing.
#pragma once

#include <sys/stat.h>

#include <cstdio>
#include <string>
#include <vector>

namespace dcu {
namespace voiceplugin {

constexpr const char* kPluginsDir = "/vol/external01/wiiu/environments/aroma/plugins";
constexpr const char* kModulesDir = "/vol/external01/wiiu/environments/aroma/modules";

constexpr const char* kVoice = "diiscordu_voice.wps";
constexpr const char* kAudioBridge = "homebrew_audiobridge.wms"; // the module the plugin plays and records through
struct Other { const char* file; const char* name; };
constexpr Other kOthers[] = {{"ufin_background_music.wps", "Ufin Background Music"}, {"sd_background_music.wps", "SD Background Music"},
                             {"pcm_test.wps", "AudioBridge PCM test"}, {"mic_test.wps", "AudioBridge mic test"}};

inline bool isFile(const std::string& path, time_t* modified = nullptr) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    if (modified) *modified = st.st_mtime;
    return true;
}

// The SD card cannot rename onto an existing file. A second copy of a plugin is moved to "<name>.wps.old"
// (which Aroma ignores), never just deleted.
inline bool setAside(const std::string& path, const std::string& enabledName) {
    const std::string old = enabledName + ".old";
    std::remove(old.c_str());
    return std::rename(path.c_str(), old.c_str()) == 0;
}

// Leaves no "<name>.wps". With both copies present, the newer one stays as ".disabled".
inline bool turnOff(const std::string& dir, const char* file) {
    const std::string on = dir + "/" + file, off = on + ".disabled";
    time_t onTime = 0, offTime = 0;
    if (!isFile(on, &onTime)) return true;
    if (isFile(off, &offTime)) {
        if (offTime >= onTime) return setAside(on, on) && !isFile(on);
        if (!setAside(off, on)) return false;
    }
    return std::rename(on.c_str(), off.c_str()) == 0 && !isFile(on);
}

// Leaves "<name>.wps". With both copies present, the newer one is the one switched on.
inline bool turnOn(const std::string& dir, const char* file) {
    const std::string on = dir + "/" + file, off = on + ".disabled";
    time_t onTime = 0, offTime = 0;
    const bool haveOn = isFile(on, &onTime), haveOff = isFile(off, &offTime);
    if (haveOn && (!haveOff || offTime <= onTime)) return true;
    if (!haveOff) return false;
    if (haveOn && !setAside(on, on)) return false;
    return std::rename(off.c_str(), on.c_str()) == 0 && isFile(on);
}

struct Status {
    bool installed = false; // either copy of the Ufin plugin is on the card
    bool enabled = false;
};

inline Status status(const std::string& pluginsDir) {
    const std::string on = pluginsDir + "/" + kVoice;
    Status s;
    s.enabled = isFile(on);
    s.installed = s.enabled || isFile(on + ".disabled");
    return s;
}

enum class Result { Ok, NotInstalled, NoModule, Failed };

struct Change {
    Result result = Result::Ok;
    std::vector<std::string> turnedOff; // names of the other plugins that were switched off
    std::string failedFile;             // Result::Failed: the file that could not be renamed
};

// DiiscordU Voice on: the others go off first, so there is no moment with both on. If any rename fails,
// whatever was switched off is switched back and the voice plugin stays off.
inline Change enable(const std::string& pluginsDir, const std::string& modulesDir) {
    Change c;
    if (!status(pluginsDir).installed) { c.result = Result::NotInstalled; return c; }
    if (!isFile(modulesDir + "/" + kAudioBridge)) { c.result = Result::NoModule; return c; }
    std::vector<const char*> done;
    const char* failed = nullptr;
    for (const Other& o : kOthers) {
        if (!isFile(pluginsDir + "/" + o.file)) continue;
        if (!turnOff(pluginsDir, o.file)) { failed = o.file; break; }
        done.push_back(o.file);
        c.turnedOff.push_back(o.name);
    }
    if (!failed && !turnOn(pluginsDir, kVoice)) failed = kVoice;
    if (failed) {
        turnOff(pluginsDir, kVoice);
        for (const char* f : done) turnOn(pluginsDir, f);
        c.turnedOff.clear();
        c.result = Result::Failed;
        c.failedFile = failed;
    }
    return c;
}

inline Change disable(const std::string& pluginsDir) {
    Change c;
    if (!turnOff(pluginsDir, kVoice)) { c.result = Result::Failed; c.failedFile = kVoice; }
    return c;
}

enum class Startup { Nothing, Updated, SwitchedOff };

// Run when DiiscordU starts. Another of the plugins switched on since (by its own app, or a fresh install) wins and
// the voice plugin goes off. A newer ".disabled" copy beside the running one is an update of the package: it is put in.
inline Startup checkAtStartup(const std::string& pluginsDir) {
    const std::string on = pluginsDir + "/" + kVoice;
    time_t onTime = 0, offTime = 0;
    if (!isFile(on, &onTime)) return Startup::Nothing;
    for (const Other& o : kOthers)
        if (isFile(pluginsDir + "/" + o.file))
            return turnOff(pluginsDir, kVoice) ? Startup::SwitchedOff : Startup::Nothing;
    if (isFile(on + ".disabled", &offTime) && offTime > onTime && turnOn(pluginsDir, kVoice)) return Startup::Updated;
    return Startup::Nothing;
}

} // namespace voiceplugin
} // namespace dcu
