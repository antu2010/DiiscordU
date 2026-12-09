#include "led_pattern.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace led {

int hardwareSlot(int preset) {
    switch (preset) {
    case Steady: return 0;
    case Pulse: return 1;
    case FastBlink: return 2;
    default: return -1;
    }
}

const char* presetName(int preset) {
    switch (preset) {
    case Steady: return "Steady";
    case Pulse: return "Pulse";
    case DoubleBlink: return "Double blink";
    case FastBlink: return "Fast blink";
    case Custom: return "Custom";
    default: return "Steady";
    }
}

Pattern presetPattern(int preset, const Pattern& custom) {
    Pattern p;
    switch (preset) {
    case Pulse: p.steps = {{true, 1000}, {false, 1000}}; break;
    case DoubleBlink: p.steps = {{true, 400}, {false, 300}, {true, 400}, {false, 1200}}; break;
    case FastBlink: p.steps = {{true, 400}, {false, 400}}; break;
    case Custom:
        p = clamped(custom);
        if (p.steps.empty()) p.steps = {{true, 700}, {false, 700}};
        break;
    default: p.steps = {{true, 1000}}; break;
    }
    return p;
}

std::string serialize(const Pattern& p) {
    std::string s;
    for (const Step& st : p.steps) {
        if (!s.empty()) s += ',';
        s += st.on ? "1:" : "0:";
        s += std::to_string(st.ms);
    }
    return s;
}

bool parse(const std::string& text, Pattern& out) {
    Pattern p;
    size_t i = 0;
    const size_t n = std::min<size_t>(text.size(), 512);
    while (i < n && (int)p.steps.size() < kMaxSteps) {
        while (i < n && (text[i] == ' ' || text[i] == ',')) i++;
        if (i >= n) break;
        if (text[i] != '0' && text[i] != '1') return false;
        const bool on = text[i] == '1';
        i++;
        if (i >= n || text[i] != ':') return false;
        i++;
        if (i >= n || text[i] < '0' || text[i] > '9') return false;
        long v = 0;
        while (i < n && text[i] >= '0' && text[i] <= '9') { v = std::min(v * 10 + (text[i] - '0'), 1000000L); i++; }
        p.steps.push_back({on, (int)std::max<long>(kMinMs, std::min<long>(kMaxMs, v))});
    }
    if (p.steps.empty()) return false;
    out = p;
    return true;
}

Pattern clamped(Pattern p) {
    if ((int)p.steps.size() > kMaxSteps) p.steps.resize(kMaxSteps);
    for (Step& s : p.steps) s.ms = std::max(kMinMs, std::min(kMaxMs, s.ms));
    return p;
}

int totalMs(const Pattern& p) {
    long t = 0;
    for (const Step& s : p.steps) t += std::max(kMinMs, std::min(kMaxMs, s.ms));
    return (int)t;
}

bool stateAt(const Pattern& p, long long tMs) {
    const int total = totalMs(p);
    if (p.steps.empty() || total <= 0) return false;
    long long t = tMs % total;
    if (t < 0) t += total;
    for (const Step& s : p.steps) {
        const int ms = std::max(kMinMs, std::min(kMaxMs, s.ms));
        if (t < ms) return s.on;
        t -= ms;
    }
    return false;
}

bool isSteady(const Pattern& p) {
    if (p.steps.empty()) return true;
    for (const Step& s : p.steps) if (s.on != p.steps[0].on) return false;
    return true;
}

} // namespace led
