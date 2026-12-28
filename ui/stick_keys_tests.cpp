// SYSTEM > RC Stick control: the sticks as keys, when they are none, and that no
// gesture is one of Betaflight's own on the way.
#include "ui/controller.hpp"
#include "ui/stick_keys.hpp"
#include <cstdio>
#include <stdexcept>
#include <string>
using namespace kestrel_ui;
namespace {
using What = StickKeys::What;
void check(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
    std::printf("ok: %s\n", why.c_str());
}
StickSample at(int roll, int pitch, int yaw, int throttle = 1000) {
    StickSample s;
    s.fresh = s.betaflight = s.disarmed = s.arm_switch = s.commands_off = true;
    s.fc_menu = false;
    s.roll = roll; s.pitch = pitch; s.yaw = yaw; s.throttle = throttle;
    return s;
}
const StickSample kRest = at(1500, 1500, 1500);
const StickSample kCorner = at(2000, 1000, 1000);

// Betaflight's own (cms.c, rc_controls.c, both at their defaults), disarmed,
// with an arm switch: what a stick position is to it, "" nothing.
std::string betaflight(const StickSample& s) {
    auto lo = [](int v) { return v <= 1050; };
    auto hi = [](int v) { return v >= 1900; };
    auto ce = [&](int v) { return !lo(v) && !hi(v); };
    if (s.throttle > 1250 && s.throttle < 1750 && s.yaw < 1250 && s.pitch > 1750) return "its menu";
    if (lo(s.throttle)) {
        if (lo(s.yaw) && lo(s.pitch) && ce(s.roll)) return "gyro calibration";
        if (lo(s.yaw) && ce(s.pitch) && !ce(s.roll)) return "PID profile";
        if (lo(s.yaw) && hi(s.pitch)) return "PID profile, or inflight calibration";
        if (lo(s.yaw) && lo(s.pitch) && hi(s.roll)) return "save";
        if (ce(s.yaw) && hi(s.pitch) && !ce(s.roll)) return "dashboard";
    }
    if (hi(s.throttle)) return "calibration, trims, rates or VTX";
    return "";
}
}  // namespace

int main() {
    try {
        {   // Opening: the corner, held, from rest.
            StickKeys k;
            check(k.update(kCorner, true, false, 0).what == What::None &&
                  k.update(kCorner, true, false, 5000).what == What::None, "Nothing before the sticks were centred");
            k.update(kRest, true, false, 6000);
            check(k.update(kCorner, true, false, 6100).what == What::None &&
                  k.update(kCorner, true, false, 7000).what == What::None, "The corner, not yet a second");
            const auto a = k.update(kCorner, true, false, 7100);
            check(a.what == What::Press && a.key == Key::Menu, "The corner held 1 s opens the menu");
            check(k.update(kCorner, true, true, 9000).what == What::None, "Held on, it does not close it again");
            k.update(kRest, true, true, 9100);
            k.update(kCorner, true, true, 9200);
            check(k.update(kCorner, true, true, 10200).key == Key::Menu, "Centred and held again, it closes it");
        }
        {   // A hold broken half way starts again.
            StickKeys k;
            k.update(kRest, true, false, 0);
            k.update(kCorner, true, false, 100);
            k.update(at(1700, 1300, 1300), true, false, 600);
            k.update(kCorner, true, false, 700);
            check(k.update(kCorner, true, false, 1200).what == What::None, "A hold let go of half way starts again");
        }
        {   // Without STICK COMMANDS DISABLE the corners are Betaflight's.
            StickSample there = kCorner, rest = kRest, up = at(1500, 2000, 1500);
            there.commands_off = rest.commands_off = up.commands_off = false;
            check(!betaflight(there).empty(), "The corners are a Betaflight command");
            StickKeys k;
            k.update(rest, true, false, 0);
            k.update(there, true, false, 100);
            check(k.update(there, true, false, 5000).what == What::None, "Without the mode they open nothing");
            k.update(rest, true, true, 5100);
            check(k.update(up, true, true, 5200).key == Key::Up, "... and the keys still work");
        }
        {   // One stick there first, with the menu open: its key closed it on the way.
            StickKeys k;
            k.update(kRest, true, true, 0);
            check(k.update(at(1500, 1500, 1000), true, true, 100).key == Key::Back, "The left stick first is Back");
            k.update(kCorner, true, false, 200);
            check(k.update(kCorner, true, false, 1300).what == What::None, "... which closed the menu: not opened again");
        }
        {   // The menu's keys.
            struct { StickSample s; Key key; const char* name; } keys[] = {
                {at(1500, 2000, 1500), Key::Up, "Up"},      {at(1500, 1000, 1500), Key::Down, "Down"},
                {at(1000, 1500, 1500), Key::Left, "Left"},  {at(2000, 1500, 1500), Key::Right, "Right"},
                {at(1500, 1500, 2000), Key::Enter, "Enter"}, {at(1500, 1500, 1000), Key::Back, "Back"}};
            for (const auto& c : keys) {
                StickKeys k;
                k.update(kRest, true, true, 0);
                const auto a = k.update(c.s, true, true, 100);
                check(a.what == What::Press && a.key == c.key && !a.repeat, std::string("Menu open: ") + c.name);
                check(k.update(c.s, true, true, 500).what == What::None, "... once");
                const auto held = k.update(c.s, true, true, 700);
                const bool arrow = c.key != Key::Enter && c.key != Key::Back;
                check(arrow ? held.what == What::Press && held.key == c.key && held.repeat : held.what == What::None,
                      arrow ? "... then repeats" : "... and does not repeat");
                StickKeys shut;
                shut.update(kRest, true, false, 0);
                check(shut.update(c.s, true, false, 100).what == What::None, "... nothing with the menu shut");
            }
            StickKeys k;
            k.update(kRest, true, true, 0);
            check(k.update(at(2000, 2000, 1500), true, true, 100).what == What::None, "Two axes at once: nothing");
        }
        {   // When the sticks are not the menu's.
            struct { void (*spoil)(StickSample&); const char* why; } cases[] = {
                {[](StickSample& s) { s.disarmed = false; }, "Armed"},
                {[](StickSample& s) { s.fresh = false; }, "Stale"},
                {[](StickSample& s) { s.fc_menu = true; }, "Betaflight's own menu open"},
                {[](StickSample& s) { s.arm_switch = false; }, "No arm switch (yaw right arms)"},
                {[](StickSample& s) { s.betaflight = false; }, "Not Betaflight"}};
            for (const auto& c : cases) {
                StickKeys k;
                StickSample rest = kRest, up = at(1500, 2000, 1500);
                c.spoil(rest); c.spoil(up);
                k.update(rest, true, true, 0);
                check(k.update(up, true, true, 100).what == What::None, std::string(c.why) + ": no keys");
                check(k.update(at(1500, 2000, 1500), true, true, 200).what == What::None, "... nor after, until centred");
                k.update(kRest, true, true, 300);
                check(k.update(at(1500, 2000, 1500), true, true, 400).what == What::Press, "... then they are back");
            }
        }
        {   // The throttle.
            auto off = [](StickSample s) { s.commands_off = false; return s; };
            StickKeys k;
            k.update(off(kRest), true, true, 0);
            const StickSample up = off(at(1500, 2000, 1500, 1500));
            check(k.update(off(at(1500, 1500, 1500, 1500)), true, true, 50).what == What::None, "The throttle up alone says nothing");
            check(k.update(up, true, true, 100).what == What::ThrottleUp, "A stick moved with the throttle up: said");
            check(k.update(up, true, true, 200).what == What::None, "... once");
            check(k.update(off(at(1500, 2000, 1500)), true, true, 300).what == What::None, "The throttle put down with the stick still out: no key");
            StickKeys shut;
            shut.update(off(kRest), true, false, 0);
            check(shut.update(up, true, false, 100).what == What::None, "... nothing said with the menu shut");
        }
        {   // A throttle that springs to its middle, STICK COMMANDS DISABLE on.
            StickKeys k;
            const StickSample rest = at(1500, 1500, 1500, 1460);
            k.update(rest, true, false, 0);
            k.update(at(1800, 1300, 1300, 1200), true, false, 100);
            k.update(kCorner, true, false, 200);
            check(k.update(kCorner, true, false, 1200).key == Key::Menu &&
                  k.update(kCorner, true, true, 1300).what == What::None, "Throttle sprung: straight to the corner opens the menu");
            k.update(rest, true, true, 1400);
            auto a = k.update(at(1500, 1500, 2000, 1560), true, true, 1500);
            check(a.what == What::Press && a.key == Key::Enter, "... yaw right is Enter");
            k.update(rest, true, true, 1600);
            a = k.update(at(1500, 1500, 1000, 1380), true, true, 1700);
            check(a.what == What::Press && a.key == Key::Back, "... yaw left is Back");
            k.update(rest, true, true, 1800);
            StickSample armed = at(1500, 2000, 1500, 1460);
            armed.disarmed = false;
            check(k.update(armed, true, true, 1900).what == What::None, "... nothing once armed");
            StickKeys m;
            StickSample there = at(2000, 1000, 1000, 1460), r = rest;
            there.commands_off = r.commands_off = false;
            m.update(r, true, false, 0);
            m.update(there, true, false, 100);
            check(m.update(there, true, false, 2000).what == What::None, "Without the mode, nothing");
        }
        {   // The setting.
            StickKeys k;
            k.update(kRest, false, false, 0);
            k.update(kCorner, false, false, 100);
            check(k.update(kCorner, false, false, 2000).what == What::None, "OFF: the corner opens nothing");
            StickKeys on;
            on.update(kRest, true, true, 0);
            check(on.update(at(1500, 1500, 2000), false, true, 100).key == Key::Enter,
                  "Stepped to OFF with the sticks: they go on until the menu closes");
            on.update(kRest, false, false, 200);
            check(on.update(at(1500, 2000, 1500), false, true, 300).what == What::None, "... then they are off");
        }
        {   // Clear of Betaflight: at any throttle these are taken at, from the
            // centre to each gesture by any way that keeps to its axes.
            const int level[] = {1000, 1050, 1150, 1300, 1500, 1700, 1850, 1900, 2000};
            int seen = 0;
            for (int throttle = 988; throttle <= StickKeys::kThrottleDown; throttle += 4) {
                for (int v : level) {
                    seen += !betaflight(at(v, 1500, 1500, throttle)).empty();
                    seen += !betaflight(at(1500, v, 1500, throttle)).empty();
                    seen += !betaflight(at(1500, 1500, v, throttle)).empty();
                }
                // And nothing at all opens its menu down here.
                for (int r : level) for (int p : level) for (int y : level)
                    seen += betaflight(at(r, p, y, throttle)) == "its menu";
            }
            check(seen == 0, "No key, nor the way to it, is one of Betaflight's; nothing here opens its menu");
        }
        {   // Through the menu itself: opened, SYSTEM > RC Stick control there.
            Model m;
            Controller c(m);
            StickKeys k;
            uint64_t t = 0;
            auto feed = [&](const StickSample& s) {
                const auto a = k.update(s, true, m.menu_open, t += 100);
                if (a.what == What::Press) c.key(a.key, a.repeat);
            };
            feed(kRest);
            for (int i = 0; i < 12; ++i) feed(kCorner);
            check(m.menu_open, "The sticks open the menu");
            feed(kRest); feed(at(1500, 1500, 2000));
            check(m.stage == MenuStage::Browse, "Yaw right goes in");
            feed(kRest); feed(at(1500, 1500, 1000));
            check(m.stage == MenuStage::Pick, "Yaw left comes out");
            feed(kRest); feed(at(1500, 1500, 1000));
            check(!m.menu_open, "... and closes it");
            feed(at(1500, 1500, 1000));
            check(m.scene == SceneMode::Live, "Held on, it does not open the gallery");
        }
        std::puts("stick keys: all good");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
