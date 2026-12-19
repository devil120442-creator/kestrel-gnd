// A recorded flight through the receiver's own MSP decoder and HUD model, at
// the screen's 60 frames a second, counting what the AR9311s pay for: each
// change of the HUD's data is a blade redrawn by kestrel-hud and, while
// recording, captured again into the recording's overlay track; each change
// of Betaflight's canvas is its layer captured again. In a 12-18 flight's
// tricks the canopy's figures changed 15-20 times a second and kestrel-gnd
// went past a core (canopy::FigureHold).
//
//   flight_replay_test SCRIPT...   a script from tools/flight_script.py
//
// Each script twice, without the hold and with it: the HUD's changes each
// second and what changed (hud_changes, as HUD > Debug logs it), and
// Betaflight's canvas. Fails if, with the hold, more than a tenth of the
// seconds change more than kLimit times, or the hold changes nothing.
#include "msp/msp_osd.hpp"
#include "ui/controller.hpp"
#include "ui/flight_script.hpp"
#include "ui/model.hpp"
#include "ui_lvgl/hud_protocol.hpp"
#include "ui_lvgl/hud_changes.hpp"

#include <algorithm>
#include <cstdio>
#include <map>
#include <vector>

using namespace kestrel_ui;

namespace {
// HUD changes a second with the hold, in 9 seconds of 10: its 4 a second, REC's
// dot (2) and what it does not hold (the VIDEO bar, the link's row). The arm
// wipe's second (60 frames of animation) and the first are the tenth. The
// 11:29 flight's first minute measured 8 (7.0 on average; 16 and 13.0 with
// no hold): at the limit, so what changes the HUD more often fails here.
constexpr double kLimit = 8.0;
constexpr uint64_t kFrameUs = 16667;  // 60 Hz

struct Counts {
    std::vector<int> hud, bf;   // a second each
    std::map<std::string, uint32_t> why;   // what changed, all flight (hud_changes)
    double busiest(const std::vector<int>& per_s, size_t window = 5) const {
        double best = 0;
        for (size_t i = 0; i + window <= per_s.size(); ++i) {
            int sum = 0; for (size_t k = i; k < i + window; ++k) sum += per_s[k];
            best = std::max(best, double(sum) / window);
        }
        return best;
    }
    double p90(std::vector<int> per_s) const {
        if (per_s.empty()) return 0;
        std::sort(per_s.begin(), per_s.end());
        return per_s[std::min(per_s.size() - 1, per_s.size() * 9 / 10)];
    }
    double average(const std::vector<int>& per_s) const {
        if (per_s.empty()) return 0;
        long sum = 0; for (int v : per_s) sum += v;
        return double(sum) / per_s.size();
    }
};

Counts replay(const FlightScript& script, uint64_t hold_us) {
    Counts out;
    MspOsd fc;
    Model m;
    Controller c(m);
    c.set_figure_hold_us(hold_us);
    FlightReplay r(script);
    // As in flight: recording all along (REC's dot blinks with it).
    m.backend.media.recording_known = m.backend.media.recording = true;
    m.backend.vrx.freshness_us = 6000000;   // the AR9311s' (app/ascent_main.cpp)
    const uint64_t t0 = 10000000;           // the receiver's clock at the script's start
    bool heard_fc = false;
    std::vector<uint8_t> last;
    HudData last_data; bool have_last = false;
    uint32_t last_bf = 0;
    for (uint64_t t = 0; t <= r.length_us(); t += kFrameUs) {
        const uint64_t now = t0 + t;
        r.step(t, now, [&](uint16_t f, const uint8_t* p, size_t n) { fc.handle_msp_frame(f, p, n); heard_fc = true; }, m.backend);
        if (heard_fc) {
            m.backend.flight = fc.get_telem();
            m.backend.flight.stamp_us = now;   // heard now, on this clock
            m.backend.flight_version = fc.content_version();
            m.backend.serial.stamp_us = now;
        }
        c.tick(now);
        // As the HUD client sends it to the canopy renderer: without the
        // vector HUD's metrics (hud_source.cpp).
        auto data = c.hud_data(now); data.metrics.clear();
        const auto bytes = hud_ipc::encode(data);
        const size_t second = t / 1000000;
        if (out.hud.size() <= second) { out.hud.resize(second + 1); out.bf.resize(second + 1); }
        if (bytes != last) {
            ++out.hud[second];
            auto d = hud_ipc::decode_data(bytes);
            if (have_last) hud_changes(last_data, d, out.why);
            last_data = std::move(d); have_last = true; last = bytes;
        }
        if (m.backend.flight_version != last_bf) { ++out.bf[second]; last_bf = m.backend.flight_version; }
    }
    return out;
}

void print_seconds(const char* what, const std::vector<int>& v) {
    std::printf("  %-22s", what);
    for (size_t i = 0; i < v.size(); ++i) std::printf("%s%d", i % 10 ? " " : (i ? " | " : ""), v[i]);
    std::printf("\n");
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: %s SCRIPT...\n", argv[0]); return 2; }
    int failed = 0;
    for (int i = 1; i < argc; ++i) {
        FlightScript script; std::string error;
        if (!script.load(argv[i], error)) { std::fprintf(stderr, "FAIL: %s\n", error.c_str()); return 1; }
        std::printf("== %s (%.0f s, %zu events)\n%s", argv[i], (script.end_us() - script.start_us()) / 1e6,
                    script.events.size(), script.source.c_str());
        const Counts before = replay(script, 0), after = replay(script, canopy::kFigureHoldUs);
        print_seconds("HUD a second, no hold", before.hud);
        print_seconds("HUD a second, held", after.hud);
        print_seconds("Betaflight a second", after.bf);
        std::printf("  HUD changes a second: no hold avg %.1f, 9 seconds of 10 under %.0f | held avg %.1f, under %.0f | Betaflight's canvas avg %.1f\n",
                    before.average(before.hud), before.p90(before.hud), after.average(after.hud), after.p90(after.hud), after.average(after.bf));
        for (const auto* run : {&before, &after}) {
            std::vector<std::pair<uint32_t, std::string>> top;
            for (const auto& kv : run->why) top.push_back({kv.second, kv.first});
            std::sort(top.rbegin(), top.rend());
            std::printf("  why, %s:", run == &before ? "no hold" : "held");
            for (size_t k = 0; k < top.size() && k < 10; ++k) std::printf(" %s %.1f/s,", top[k].second.c_str(), top[k].first / (run->hud.size() ? double(run->hud.size()) : 1.0));
            std::printf("\n");
        }
        if (after.p90(after.hud) > kLimit) {
            std::printf("FAIL: %s: with the hold the HUD changed over %.0f times a second in more than a tenth of the flight's seconds (limit %.0f)\n",
                        argv[i], kLimit, kLimit);
            ++failed;
        }
        if (after.average(after.hud) >= before.average(before.hud)) {
            std::printf("FAIL: %s: the hold changed nothing (%.1f a second either way)\n", argv[i], after.average(after.hud));
            ++failed;
        }
    }
    return failed ? 1 : 0;
}
