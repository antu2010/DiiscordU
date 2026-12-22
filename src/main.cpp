// DiiscordU: a Discord client for the Nintendo Wii U.
//
// main() only wires things together: logging, process lifecycle (WHBProc), controllers, the display (GX2 + ImGui),
// the App core (network threads + state) and the screens, then runs one loop: read input, update, draw TV + GamePad.
#include "util/version.h"
#include <coreinit/debug.h>
#include <coreinit/time.h>
#include <whb/log.h>
#include <whb/log_module.h>
#include <whb/log_udp.h>
#include <whb/proc.h>

#include <sys/stat.h>

#include "app/app.h"
#include "net/http.h"
#include "net/tls_conn.h"
#include "platform/dcu_log.h"
#include "platform/gpu_image.h" // after the wut headers: redirects OSReport to the SD log too
#include "platform/input.h"
#include "platform/keyboard.h"
#include "platform/led.h"
#include "ui/app_ui.h"
#include "ui/gfx.h"
#include "util/log.h"

// Every dcu::logf() line ends up here: OSReport (UDP/Cafe log) and, through platform/dcu_log.h, the SD-card file.
static void logSink(const char* line) { OSReport("DiiscordU: %s\n", line); }

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    WHBLogModuleInit();
    WHBLogUdpInit();
    WHBProcInit();
    input::init();
    OSReport("DiiscordU: %s\n", dcu::versionLine().c_str());

    // The SD-card log (sd:/wiiu/apps/DiiscordU/diiscordu-log.txt) is ON by default while the app is young; the menu
    // switches it off (that creates an empty "nolog" file next to it, which is checked here at start-up).
    struct stat st;
    DcuLogSetEnabled(stat(DCU_DATA_DIR "/nolog", &st) == 0 ? 0 : 1);
    dcu::setLogSink(&logSink);

    if (!ui::gfx().init()) {
        OSReport("DiiscordU: graphics init failed, nothing to show\n");
        while (WHBProcIsRunning()) OSSleepTicks(OSMillisecondsToTicks(100));
        input::shutdown();
        WHBProcShutdown();
        DcuLogClose();
        WHBLogUdpDeinit();
        WHBLogModuleDeinit();
        return 0;
    }

    app::App::Config cfg; // the real Discord endpoints
    app::App application(cfg);
    application.promptFn = [](const char16_t* hint, const std::string& initial, bool password, std::string& out) {
        std::string error;
        const bool ok = ui::promptKeyboard(hint, initial, password, false, out, error);
        if (!ok && !error.empty()) OSReport("DiiscordU: keyboard: %s\n", error.c_str());
        return ok;
    };
    platform::homeLedInit();
    application.ledHwFn = [](const led::HwConfig& c) { platform::homeLedConfigure(c); };
    application.ledFn = [](bool on, int slot) { platform::homeLedSet(on, slot); };
    application.onLogging = [](bool on) { DcuLogSetEnabled(on ? 1 : 0); };
    application.imageUpload = [](const uint8_t* rgba, int w, int h) { return ui::uploadTexture(rgba, w, h); };
    application.imageRelease = [](uint64_t handle) { ui::releaseTexture(handle); };
    application.imageUpdate = [](uint64_t handle, const uint8_t* rgba, int w, int h) { ui::updateTexture(handle, rgba, w, h); };
    application.start();
    ui::AppUi screens(application);

    uint64_t last = (uint64_t)OSGetSystemTime();
    uint64_t frames = 0;
    uint64_t nextAlive = last + (uint64_t)OSTimerClockSpeed * 2;
    dcu::logMemory("main loop starting");
    while (WHBProcIsRunning()) {
        frames++;
        if ((uint64_t)OSGetSystemTime() >= nextAlive) {
            static int alives = 0;
            dcu::logf("alive: main loop, frame %llu", (unsigned long long)frames);
            if (alives % 4 == 0) dcu::logMemory("main loop");
            nextAlive = (uint64_t)OSGetSystemTime() + (uint64_t)OSTimerClockSpeed * (++alives < 30 ? 2 : 15);
        }
        const input::State in = input::read();
        // Fresh randomness for TLS from what the player does with the controls.
        tlsconn::addEntropy(((uint64_t)(uint32_t)in.touchX << 32) ^ ((uint64_t)(uint32_t)in.touchY << 16) ^ in.hold ^ (uint64_t)OSGetTime());

        const uint64_t now = (uint64_t)OSGetSystemTime();
        float dt = (float)(now - last) / (float)OSTimerClockSpeed;
        last = now;
        if (!(dt > 0.0f && dt < 0.5f)) dt = 1.0f / 60.0f;

        application.pumpImages(); // decoded pictures become textures here, on the thread that owns GX2
        screens.update(in, dt);
        ui::gfx().frameTvDrc([&] { screens.drawTv(); }, [&] { screens.drawDrc(); });
    }

    application.ledShutdown();
    platform::homeLedShutdown();
    application.stop(); // network threads first: they use TLS, not GX2, but they hold the state the UI reads
    ui::gfx().shutdown();
    input::shutdown();
    WHBProcShutdown();
    DcuLogClose();
    WHBLogUdpDeinit();
    WHBLogModuleDeinit();
    return 0;
}
