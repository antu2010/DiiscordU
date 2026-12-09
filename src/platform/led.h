// The GamePad's Home button LED (the one that glows around the HOME button), on or off. The console build uses wut's nn::acp DRC LED
// calls; elsewhere the calls do nothing.
#pragma once

#include "../util/led_pattern.h"

namespace platform {

void homeLedInit();            // once, at start-up (safe to call twice)
void homeLedConfigure(const led::HwConfig& c);   // the numbers to switch the LED on with (re-applied if it is lit)
void homeLedSet(bool on, int slot);   // slot: 0 steady, 1 pulse, 2 fast blink (led::HwConfig::pattern)      // lit or off; cheap, only called when the state changes
void homeLedShutdown();        // off, and let go

} // namespace platform
