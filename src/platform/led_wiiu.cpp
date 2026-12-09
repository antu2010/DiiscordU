// The Home button LED through wut's <nn/acp/drcled_c.h>: ACPTurnOnDrcLed(unk1, pattern) and ACPTurnOffDrcLed().
//
// NOT VERIFIED ON HARDWARE. wut documents the two calls and the pattern type but not what the numbers mean:
//   - the pattern number is a hardware animation (steady, breathing, blinking...) and the numbers are undocumented, so the user picks
//     which number looks like what in Settings > Home LED (led::HwConfig). Timing is the LED's own, except for Double blink / Custom.
// ACP needs ACPInitialize() first (nn/acp/client.h), which is done in homeLedInit().
#include "led.h"

#ifdef __WIIU__

#include <nn/acp/client.h>
#include <nn/acp/drcled_c.h>

#include "../util/led_pattern.h"

namespace platform {
namespace {
led::HwConfig g_cfg;
bool g_ready = false;
bool g_on = false;
int g_slot = 0;

void lightNow() { ACPTurnOnDrcLed((uint32_t)g_cfg.arg, (ACPDrcLedPattern)g_cfg.pattern[g_slot]); }
} // namespace

void homeLedInit() {
    if (g_ready) return;
    ACPInitialize();   // returns void in wut
    g_ready = true;
}

void homeLedConfigure(const led::HwConfig& c) {
    const bool changed = c.arg != g_cfg.arg || c.pattern[0] != g_cfg.pattern[0] || c.pattern[1] != g_cfg.pattern[1] || c.pattern[2] != g_cfg.pattern[2];
    g_cfg = c;
    if (changed && g_ready && g_on) lightNow();
}

void homeLedSet(bool on, int slot) {
    if (!g_ready) return;
    if (slot < 0 || slot > 2) slot = 0;
    if (on) {
        if (g_on && slot == g_slot) return;
        g_on = true;
        g_slot = slot;
        lightNow();
    } else if (g_on) {
        g_on = false;
        ACPTurnOffDrcLed();
    }
}

void homeLedShutdown() {
    if (!g_ready) return;
    if (g_on) ACPTurnOffDrcLed();
    g_on = false;
    ACPFinalize();
    g_ready = false;
}

} // namespace platform

#else

namespace platform {
void homeLedInit() {}
void homeLedConfigure(const led::HwConfig&) {}
void homeLedSet(bool, int) {}
void homeLedShutdown() {}
} // namespace platform

#endif
