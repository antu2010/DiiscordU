#include <cstdlib>
#include <string>
#include "app/settings.h"
#include <vector>

#include "check.h"
#include "app/home_led.h"
#include "util/led_pattern.h"

int main() {
    using namespace led;
    // parse / serialize
    Pattern p;
    CHECK(parse("1:300, 0:250", p));
    CHECK_EQ((int)p.steps.size(), 2);
    CHECK(p.steps[0].on && p.steps[0].ms == 300 && !p.steps[1].on && p.steps[1].ms == 250);
    CHECK_STR(serialize(p).c_str(), "1:300,0:250");
    Pattern keep = p;
    CHECK(!parse("", p)); CHECK(!parse("x:1", p)); CHECK(!parse("1;300", p)); CHECK(!parse("1:", p));
    CHECK(serialize(p) == serialize(keep));            // failures leave it alone
    CHECK(parse("1:1,0:99999999", p));
    CHECK_EQ(p.steps[0].ms, kMinMs); CHECK_EQ(p.steps[1].ms, kMaxMs);
    std::string many; for (int i = 0; i < 40; i++) many += "1:100,";
    CHECK(parse(many, p)); CHECK_EQ((int)p.steps.size(), kMaxSteps);
    // stateAt loops
    Pattern b; b.steps = {{true, 300}, {false, 600}};
    CHECK(stateAt(b, 0)); CHECK(stateAt(b, 299)); CHECK(!stateAt(b, 300)); CHECK(!stateAt(b, 899)); CHECK(stateAt(b, 900)); CHECK(stateAt(b, 2700)); CHECK(!stateAt(b, 3100));
    CHECK(!stateAt(Pattern(), 5));
    CHECK(isSteady(presetPattern(Steady, Pattern())));
    CHECK(!isSteady(presetPattern(Pulse, Pattern())));
    CHECK(!presetPattern(Custom, Pattern()).steps.empty());   // an empty custom falls back
    CHECK(!presetPattern(99, Pattern()).steps.empty());

    // controller
    using namespace app;
    HomeLed h;
    std::vector<bool> calls;
    int lastSlot = -1;
    h.setSink([&](bool on, int slot) { calls.push_back(on); lastSlot = slot; });
    LedConfig c;
    h.setConfig(c);
    h.update(0, false, false);
    CHECK(calls.empty());                                  // nothing to do: no calls
    h.notify(1000);
    h.update(1000, false, false);
    CHECK(h.lit() && calls.size() == 1);
    h.update(1500, false, false);
    CHECK(calls.size() == 1);                              // steady: no repeated calls
    h.acknowledge(1200);                                   // too soon
    h.update(1300, false, false);
    CHECK(h.lit());
    h.acknowledge(3000);
    h.update(3000, false, false);
    CHECK(!h.lit());
    // timeout
    h.notify(10000); h.update(10000, false, false); CHECK(h.lit());
    h.update(10000 + HomeLed::kMaxShownMs + 10, false, false); CHECK(!h.lit());
    // DND suppresses
    h.notify(80000); h.update(80000, false, true); CHECK(!h.lit());
    h.acknowledge(90000);
    // a call on the hardware "fast blink": lit once, the LED animates itself
    calls.clear();
    h.update(100000, true, false); CHECK(h.lit() && lastSlot == 2);
    h.update(100410, true, false); h.update(100810, true, false); CHECK(h.lit() && calls.size() == 1);
    h.update(100820, false, false); CHECK(!h.lit());
    // ...and our own timing for Double blink (400 on, 300 off, 400 on, 1200 off)
    c.callPreset = DoubleBlink; h.setConfig(c);
    h.update(110000, true, false); CHECK(h.lit() && lastSlot == 0);
    h.update(110450, true, false); CHECK(!h.lit());
    h.update(110750, true, false); CHECK(h.lit());
    h.update(111200, true, false); CHECK(!h.lit());
    h.update(111300, false, false); CHECK(!h.lit());
    c.callPreset = FastBlink; h.setConfig(c);
    // changing the slot while lit re-sends
    c.messagePreset = Pulse; h.setConfig(c); h.notify(120000); h.update(120000, false, false); CHECK(h.lit() && lastSlot == 1);
    h.acknowledge(125000); h.update(125000, false, false); CHECK(!h.lit());
    c.messagePreset = Steady; h.setConfig(c);
    h.previewPreset(FastBlink, 130000, 1000); h.update(130100, false, false); CHECK(h.lit() && lastSlot == 2);
    h.update(131200, false, false); CHECK(!h.lit());
    // message light off in config
    c.message = false; h.setConfig(c); h.notify(200000); h.update(200000, false, false); CHECK(!h.lit());
    // preview wins, then ends
    h.preview(b, 300000, 1000);
    h.update(300050, false, false); CHECK(h.lit());
    h.update(300450, false, false); CHECK(!h.lit());
    h.update(301500, false, false); CHECK(!h.lit());
    // shutdown
    c.call = true; h.setConfig(c); h.update(400000, true, false); CHECK(h.lit());
    h.shutdown(); CHECK(!h.lit());
    // settings round trip
    {
        char tmpl[] = "/tmp/dcu_led_XXXXXX";
        const char* dir = mkdtemp(tmpl);
        CHECK(dir != nullptr);
        if (dir) {
            const std::string path = std::string(dir) + "/settings.json";
            app::Settings s, back;
            CHECK(s.ledMessage && s.ledCall && s.ledMessagePreset == Steady && s.ledCallPreset == FastBlink && s.ledCustom.steps.empty());
            s.ledHw.arg = 1; s.ledHw.pattern[0] = 5; s.ledHw.pattern[1] = 9; s.ledHw.pattern[2] = 31; s.ledMessage = false; s.ledMessagePreset = Custom; s.ledCallPreset = DoubleBlink;
            CHECK(parse("1:300,0:250,1:900", s.ledCustom));
            CHECK(app::saveSettings(path, s));
            CHECK(app::loadSettings(path, back));
            CHECK(back.ledHw.arg == 1 && back.ledHw.pattern[0] == 5 && back.ledHw.pattern[1] == 9 && back.ledHw.pattern[2] == 31);
            CHECK(hardwareSlot(Steady) == 0 && hardwareSlot(Pulse) == 1 && hardwareSlot(FastBlink) == 2 && hardwareSlot(Custom) < 0 && hardwareSlot(DoubleBlink) < 0);
            CHECK(!back.ledMessage && back.ledCall && back.ledMessagePreset == Custom && back.ledCallPreset == DoubleBlink);
            CHECK(serialize(back.ledCustom) == "1:300,0:250,1:900");
        }
    }
    return check::finish("test_led");
}
