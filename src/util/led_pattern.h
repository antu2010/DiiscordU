// An on/off pattern for the Home button LED: a list of (on?, milliseconds) steps that repeats. The LED only knows on and off, so every
// animation (steady, pulse, double blink, whatever the user draws in Settings > Home LED) is such a list. Pure: no hardware in here.
#pragma once
#include <string>
#include <vector>

namespace led {

struct Step { bool on = false; int ms = 300; };
struct Pattern { std::vector<Step> steps; };

static const int kMaxSteps = 16;
static const int kMinMs = 250;          // the LED fades in and out by itself: anything shorter is mostly invisible
static const int kMaxMs = 5000;
static const int kStepMs = 50;          // the editor's granularity

enum Preset { Steady = 0, Pulse = 1, DoubleBlink = 2, FastBlink = 3, Custom = 4 };
static const int kPresetCount = 5;

const char* presetName(int preset);
// The pattern behind a preset ("Custom" is `custom`). An unknown preset is Steady; a custom pattern that is empty becomes Pulse.
Pattern presetPattern(int preset, const Pattern& custom);

// The Wii U's own LED call is ACPTurnOnDrcLed(unk1, pattern). The pattern is a number the system turns into an animation by itself (steady,
// breathing, blinking...) and nobody has documented which number is which, so the user picks three of them in Settings > Home LED:
// the one that looks steady, the slow one and the fast one. Steady / Pulse / Fast blink then use the LED's own animation (no timing
// from us); Double blink and Custom are our own on / off timing on top of the "steady" one.
struct HwConfig {
    int arg = 0;                      // the first argument of ACPTurnOnDrcLed (0 on every console tried so far)
    int pattern[3] = {1, 2, 3};       // [0] steady, [1] pulse, [2] fast blink
};
static const int kHwPatternMax = 31;  // the picker steps through 0..31
// The hardware animation a preset uses: 0 steady, 1 pulse, 2 fast blink; -1 when it is our own timing (Double blink, Custom).
int hardwareSlot(int preset);

// "1:300,0:300" (1 = on). Spaces are fine. parse() returns false and leaves `out` alone when nothing usable is in the text; steps are
// clamped to kMinMs..kMaxMs and at most kMaxSteps are read.
std::string serialize(const Pattern& p);
bool parse(const std::string& text, Pattern& out);

Pattern clamped(Pattern p);
int totalMs(const Pattern& p);
// Is the LED lit tMs milliseconds into the (repeating) pattern? An empty pattern is off.
bool stateAt(const Pattern& p, long long tMs);
// A pattern that is always on or always off needs no animation.
bool isSteady(const Pattern& p);

} // namespace led
