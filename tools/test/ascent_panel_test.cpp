#include "platform/panel_logic.hpp"
#include <cstdio>
#include <cstdlib>
#include <vector>
using namespace platform;
void check(bool ok, const char *message) {
    if (!ok) {
        fprintf(stderr, "%s\n", message);
        exit(1);
    }
}
struct Samples {
    PanelDebouncer debounce;
    uint64_t now = 0;
    std::vector<PanelEvent> events;
    void sample(PanelKey key, int count = 1, bool valid = true) {
        for (int i = 0; i < count; ++i, now += 20)
            if (auto e = debounce.sample(key, valid, now))
                events.push_back(*e);
    }
};
int main() {
    using K = PanelKey;
    Samples s;
    s.sample(K::Ok, 10);
    check(s.events.empty(), "boot-held OK must not activate UI");
    s.sample(K::None, 3);
    s.sample(K::Left, 5);
    check(s.events.size() == 1 && s.events[0].key == K::Left, "stable LEFT press");
    s.sample(K::Rec);
    s.sample(K::None, 3);
    check(s.events.size() == 1, "observed 464mV release transient must not start recording");
    s.sample(K::Ok, 30);
    check(s.events.size() == 2, "OK must not repeat");
    s.sample(K::Rec, 5);
    check(s.events.size() == 2, "require release before a different key");
    s.sample(K::None, 3);
    s.sample(K::Down, 30);
    check(s.events.size() == 4 && s.events.back().repeat, "direction repeats after delay");
    s.sample(K::None, 1, false);
    s.sample(K::Down, 40);
    check(s.events.size() == 4, "I/O recovery while held must not synthesize press or repeat");
    s.sample(K::None, 3);
    s.sample(K::Down, 3);
    check(s.events.size() == 5, "released input rearms after error");
    s.now += 1000;
    s.sample(K::Down, 30);
    check(s.events.size() == 5, "polling stall disarms a held key");
    Samples link;
    link.sample(K::None, 3);
    link.sample(K::Link, 10);
    check(link.events.empty(), "LINK acts on release");
    link.sample(K::None, 3);
    check(link.events.size() == 1 && link.events.back().key == K::Link, "short LINK release binds once");
    link.sample(K::Link, 410);
    link.sample(K::None, 3);
    check(link.events.size() == 2 && link.events.back().key == K::Upgrade, "long LINK cannot bind");
    link.sample(K::Link, 10);
    link.sample(K::None, 1, false);
    link.sample(K::None, 10);
    check(link.events.size() == 2, "invalid LINK read must not synthesize release action");
    Samples dual;
    dual.sample(K::None, 3);
    dual.sample(K::OkBack, 10);
    check(dual.events.empty(), "OkBack waits for release or hold");
    dual.sample(K::None, 3);
    check(dual.events.size() == 1 && dual.events.back().key == K::Ok, "OkBack tap is OK");
    dual.sample(K::OkBack, 24);
    check(dual.events.size() == 1, "OkBack under 500 ms is not Back yet");
    dual.sample(K::OkBack, 3);
    check(dual.events.size() == 2 && dual.events.back().key == K::Back, "OkBack held 500 ms is Back");
    // Held on: Back again 500 ms later, then every 400 ms (2 s more: at +500, +900, +1300, +1700),
    // each a Back of its own; no OK on release.
    dual.sample(K::OkBack, 23);   // to 480 ms past the first Back (seen 20 ms after it fired)
    check(dual.events.size() == 2, "OkBack held under 500 ms past its Back: no second Back yet");
    dual.sample(K::OkBack, 77);
    dual.sample(K::None, 3);
    check(dual.events.size() == 6, "OkBack held on keeps going back");
    for (size_t i = 1; i < dual.events.size(); i++)
        check(dual.events[i].key == K::Back && !dual.events[i].repeat, "each held Back is a Back of its own");
    check(dual.events[2].stamp_ms - dual.events[1].stamp_ms >= 500 && dual.events[3].stamp_ms - dual.events[2].stamp_ms >= 400 &&
              dual.events[3].stamp_ms - dual.events[2].stamp_ms < 440, "Back again after 500 ms, then every 400 ms");
    dual.sample(K::OkBack, 10);
    dual.sample(K::None, 1, false);
    dual.sample(K::None, 10);
    check(dual.events.size() == 6, "invalid OkBack read must not synthesize OK");
    // Released between the last sample under 500 ms and the first over it.
    Samples edge;
    edge.sample(K::None, 3);
    edge.sample(K::OkBack, 25); // held samples at 0..480 ms: no Back yet
    check(edge.events.empty(), "OkBack at 480 ms held has not acted");
    edge.sample(K::None, 3);    // release first seen at 500 ms
    check(edge.events.size() == 1 && edge.events.back().key == K::Ok, "OkBack released at the 500 ms edge is still OK");
    // Physical captures, including the release transient, not just nominal centres.
    check(bsp::ascent_panel::gnd485::decode(30 << 4) == K::Rec, "386mV REC");
    check(bsp::ascent_panel::gnd485::decode(61 << 4) == K::Up, "786mV UP");
    check(bsp::ascent_panel::gnd485::decode(77 << 4) == K::Left, "992mV LEFT");
    check(bsp::ascent_panel::gnd485::decode(92 << 4) == K::Right, "1185mV RIGHT");
    check(bsp::ascent_panel::gnd485::decode(108 << 4) == K::Ok, "1392mV OK");
    check(bsp::ascent_panel::gnd485::decode(123 << 4) == K::Down, "1585mV DOWN");
    check(bsp::ascent_panel::gnd485::decode(138 << 4) == K::Back, "1778mV BACK");
    check(bsp::ascent_panel::gnd485::decode(0) == K::None, "idle");
    // Per board. Gnd485: no ADC reading is the tap/hold key, and its OK and
    // Back each act once on the press - held past 500 ms they do nothing more.
    namespace g485 = bsp::ascent_panel::gnd485;
    namespace sd = bsp::ascent_panel::steadydigital;
    for (unsigned word = 0; word < 65536; ++word)
        check(g485::decode(uint16_t(word)) != K::OkBack, "no Gnd485 reading is the tap/hold key");
    for (K key : {K::Ok, K::Back}) {
        Samples gnd;
        gnd.sample(K::None, 3);
        gnd.sample(g485::decode(uint16_t((key == K::Ok ? 108 : 138) << 4)), 3);
        check(gnd.events.size() == 1 && gnd.events[0].key == key, "Gnd485 OK/Back acts on the press");
        gnd.sample(key, 60);
        gnd.sample(K::None, 3);
        check(gnd.events.size() == 1, "Gnd485 OK/Back held 1.2 s: no second event, no Back from a hold");
    }
    // SteadyDigital: the back key alone is the tap/hold key; nothing is OK or
    // Back outright, the centre is REC and PAIR is LINK.
    unsigned tap_hold = 0;
    for (const auto &button : sd::buttons) {
        check(button.key != K::Ok && button.key != K::Back, "SteadyDigital has no plain OK or Back key");
        if (button.key == K::OkBack) {
            ++tap_hold;
            check(button.code == KEY_ESC, "SteadyDigital tap/hold is the back key");
        }
        if (button.code == KEY_ENTER)
            check(button.key == K::Rec, "SteadyDigital centre is REC");
        if (button.code == KEY_WPS_BUTTON)
            check(button.key == K::Link, "SteadyDigital PAIR is LINK");
    }
    check(tap_hold == 1, "SteadyDigital has exactly one tap/hold key");
    // Draco: its own RECORD, ENTER and BACK keys - REC on RECORD, OK on
    // ENTER, Back on BACK, PAIR (CONNECT) is LINK; nothing is the tap/hold
    // key, and the eight-button map covers exactly the d-pad and those four.
    namespace draco = bsp::ascent_panel::draco;
    unsigned draco_tap_hold = 0;
    for (const auto &button : draco::buttons) {
        if (button.key == K::OkBack)
            ++draco_tap_hold;
        if (button.code == KEY_RECORD)
            check(button.key == K::Rec, "Draco RECORD is REC");
        if (button.code == KEY_ENTER)
            check(button.key == K::Ok, "Draco ENTER is OK");
        if (button.code == KEY_BACK)
            check(button.key == K::Back, "Draco BACK is Back");
        if (button.code == KEY_CONNECT)
            check(button.key == K::Link, "Draco PAIR is LINK");
        if (button.code == KEY_UP)
            check(button.key == K::Up, "Draco UP is Up");
        if (button.code == KEY_DOWN)
            check(button.key == K::Down, "Draco DOWN is Down");
        if (button.code == KEY_LEFT)
            check(button.key == K::Left, "Draco LEFT is Left");
        if (button.code == KEY_RIGHT)
            check(button.key == K::Right, "Draco RIGHT is Right");
    }
    check(draco_tap_hold == 0, "Draco has no tap/hold key");
    // ENTER is the d-pad's centre: it is read ahead of every direction, so a
    // centre press that tilts onto one is OK, not that direction.
    bool draco_enter_seen = false, draco_enter_first = true;
    for (const auto &button : draco::buttons) {
        if (button.code == KEY_ENTER)
            draco_enter_seen = true;
        if (bsp::ascent_panel::direction(button.key) && !draco_enter_seen)
            draco_enter_first = false;
    }
    check(draco_enter_seen && draco_enter_first, "Draco ENTER is read ahead of the directions");
    check(sizeof(draco::buttons) / sizeof(draco::buttons[0]) == 8, "Draco has exactly eight keys");
    // PanelReplay: an evdev keypad read once per main loop iteration.
    using C = PanelReplay::Change;
    const unsigned back = PanelReplay::bit(K::Back), left = PanelReplay::bit(K::Left);
    {
        // The usual pace (an iteration of 16 ms): a 100 ms tap is one Back.
        PanelReplay r;
        std::vector<PanelEvent> got;
        uint64_t t = 10000;
        for (; t < 10100; t += 16) r.take({}, true, 0, true, t);
        for (; t < 10200; t += 16) for (auto &e : r.take({}, true, back, true, t)) got.push_back(e);
        for (; t < 10300; t += 16) for (auto &e : r.take({}, true, 0, true, t)) got.push_back(e);
        check(got.size() == 1 && got[0].key == K::Back, "a tap at the usual pace is one Back");
    }
    {
        // An iteration of 1.5 s (HUD > Stats with a live link once): an 80 ms
        // tap inside it is still one Back, played back from its event times.
        PanelReplay r;
        r.take({}, true, 0, true, 10000);
        auto got = r.take({C{10700, K::Back, true}, C{10780, K::Back, false}}, true, 0, true, 11500);
        check(got.size() == 1 && got[0].key == K::Back && got[0].stamp_ms > 10700 && got[0].stamp_ms < 10800,
              "a tap inside a 1.5 s iteration is one Back");
        got = r.take({}, true, 0, true, 13000);
        check(got.empty(), "the tap acts once");
        // Unknown event times (or SYN_DROPPED): only the bitmap, as before - the tap is lost.
        PanelReplay u;
        u.take({}, true, 0, true, 10000);
        check(u.take({C{10700, K::Back, true}, C{10780, K::Back, false}}, false, 0, true, 11500).empty(),
              "untimed changes are not played back");
    }
    {
        // A key held through slow iterations, its press read in the first.
        PanelReplay r;
        r.take({}, true, 0, true, 10000);
        auto got = r.take({C{10300, K::Back, true}}, true, back, true, 11500);
        check(got.size() == 1 && got[0].key == K::Back, "a press held through a slow iteration acts");
        got = r.take({}, true, back, true, 13000);
        check(got.empty(), "Back does not repeat while held");
        // A held arrow's repeats over a gap come out as one.
        r.take({C{13100, K::Back, false}}, true, 0, true, 14000);
        got = r.take({C{14100, K::Left, true}}, true, left, true, 15500);
        check(got.size() == 2 && got[0].key == K::Left && !got[0].repeat && got[1].repeat, "piled up repeats are one");
    }
    {
        // Two keys at once are none; a tap older than the 2 s played back is lost.
        PanelReplay r;
        r.take({}, true, 0, true, 10000);
        auto got = r.take({C{10100, K::Back, true}, C{10110, K::Left, true}, C{10300, K::Back, false},
                           C{10300, K::Left, false}}, true, 0, true, 11000);
        check(got.empty(), "two keys at once are no key");
        got = r.take({C{11500, K::Back, true}, C{11600, K::Back, false}}, true, 0, true, 15000);
        check(got.empty(), "a tap more than 2 s back is not played back");
    }
    // Gnd401 (CX10): eight ADC keys on I2C-1; ESC (600 mV) is Back and
    // MATCH (1800 mV) is Link, never Back.
    namespace g401 = bsp::ascent_panel::gnd401;
    check(g401::decode(31 << 4) == K::Rec, "Gnd401 400mV REC");
    check(g401::decode(47 << 4) == K::Back, "Gnd401 606mV BACK");
    check(g401::decode(62 << 4) == K::Up, "Gnd401 799mV UP");
    check(g401::decode(78 << 4) == K::Left, "Gnd401 1005mV LEFT");
    check(g401::decode(93 << 4) == K::Right, "Gnd401 1199mV RIGHT");
    check(g401::decode(109 << 4) == K::Ok, "Gnd401 1405mV OK");
    check(g401::decode(124 << 4) == K::Down, "Gnd401 1598mV DOWN");
    check(g401::decode(140 << 4) == K::Link, "Gnd401 1805mV LINK");
    check(g401::decode(0) == K::None, "Gnd401 idle");
    for (unsigned word = 0; word < 65536; ++word)
        check(g401::decode(uint16_t(word)) != K::OkBack, "no Gnd401 reading is the tap/hold key");
    // Back held 8 s: Screen, once a hold (display/screen_rescue.hpp).
    for (const K back : {K::Back, K::OkBack}) {
        Samples hold;
        hold.sample(K::None, 3);
        hold.sample(back, 399);   // held samples at 0..7960 ms
        for (const auto& e : hold.events) check(e.key != K::Screen, "Back under 8 s leaves the screen mode alone");
        hold.sample(back, 2);
        check(hold.events.back().key == K::Screen && !hold.events.back().repeat, "Back held 8 s is Screen");
        const size_t n = hold.events.size();
        hold.sample(back, 1000);
        check(hold.events.size() == n, "nothing more until it is let go");
        hold.sample(K::None, 5);
        check(hold.events.size() == n, "its release is not OK");
        hold.sample(back, 401);
        check(hold.events.size() > n && hold.events.back().key == K::Screen, "held again: Screen again");
    }
    {
        // A stall while Back is held (what its press did, on the keys' own
        // thread) does not end the hold; a long one does, and so does a
        // release seen after it.
        Samples stall;
        stall.sample(K::None, 3);
        stall.sample(K::Back, 5);
        stall.now += 700;
        stall.sample(K::Back, 400);
        check(stall.events.size() == 2 && stall.events.back().key == K::Screen, "a 700 ms stall keeps the hold");
        stall.sample(K::None, 5);
        stall.sample(K::Back, 5);
        stall.now += 3000;
        stall.sample(K::Back, 500);
        check(stall.events.size() == 3, "a 3 s one ends it");
    }
    {
        Samples ok;
        ok.sample(K::None, 3);
        ok.sample(K::Ok, 600);
        check(ok.events.size() == 1, "no other key has the hold");
    }
    puts("panel debounce, recovery, repeats, LINK, OkBack, the 8 s Back and per-board key map tests passed");
}
