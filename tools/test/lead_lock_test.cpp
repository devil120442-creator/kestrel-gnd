// Host test of display/lead_lock.hpp: DISPLAY > Refresh Sync LEAD, the grid the
// air unit's camera is asked to hold, against a simulated link - a screen that
// refreshes on its own clock, an air unit on another (some ppm off, its count
// anywhere), a camera that follows the grid it is told the way kestrel-air's
// does (camera/camlock_step.h: its low 32 bits, a few us a frame to catch up
// by, 60 to fall back), and pictures that take a few jittery ms to get here.
//   g++ -std=c++17 -I. -o lead_lock_test tools/test/lead_lock_test.cpp && ./lead_lock_test
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include "display/lead_lock.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

using display::lock_mod;
using display::lock_wrap;

// The air unit's side, as kestrel-air has it.
static double air_phase(uint64_t pts, uint64_t anchor, double T) {
    double ph = std::fmod((double)(int64_t)(pts - anchor), T);
    if (ph < 0) ph += T;
    if (ph >= T / 2) ph -= T;
    return ph;
}
static uint64_t air_anchor(uint32_t low, uint64_t ref) { return ref + (uint64_t)(int64_t)(int32_t)(low - (uint32_t)ref); }

struct Sim {
    double P = 1e6 / 120.0;         // our refresh, our clock
    int k = 1;                       // refreshes a camera frame
    double ppm = 40;                 // the air clock runs this much fast
    double air0 = 4294967296.0 - 3e6;   // its count at our 0: the low 32 bits wrap 3 s in
    double cam_period = 1e6 / 120.16;   // the camera's own frame, its clock
    double up = 5;                   // the most a frame is made shorter than the grid's, us
    double base_ms = 14, jitter_ms = 3.5, tail_ms = 4;   // capture -> ready here
    double cutoff = 1300;
    bool follows = true;             // the air unit takes the lock
    double step_at = -1, step_ms = 0;        // the way here gets longer at this time (s)
    double reboot_at = -1;                   // the air unit's clock starts over at this time (s)
    // Results, over the last third.
    double late = 0, wait_ms = 0, err_us = 0, T_err_ppm = 0;
    int says = 0, says_late = 0;
    bool held = false;
};

static void run(Sim &s, double secs, unsigned seed = 1) {
    display::LeadLock::Config cfg;
    cfg.cutoff_us = s.cutoff;
    display::LeadLock lock(cfg);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> uni(0, 1);
    const double rate = 1 + s.ppm * 1e-6;
    double air_off = s.air0;         // air = ours * rate + air_off
    double cap_air = air_off + 123456.0, T_air = 0;
    uint64_t anchor = 0;
    bool locked_cmd = false, rebooted = false;
    const double end = secs * 1e6, third = end * 2 / 3;
    int n = 0, n_late = 0, n_seen = 0, n_err = 0;
    double wait = 0, err = 0;
    for (;;) {
        const double cap_ours = (cap_air - air_off) / rate;
        if (cap_ours >= end) break;
        if (s.reboot_at >= 0 && !rebooted && cap_ours >= s.reboot_at * 1e6) {
            rebooted = true;
            air_off -= 2.5e9;        // its clock starts over
            cap_air -= 2.5e9;
            locked_cmd = false;      // and it has forgotten the grid
            continue;
        }
        double lat = s.base_ms + s.jitter_ms * uni(rng);
        if (uni(rng) < 0.03) lat += s.tail_ms * uni(rng);
        if (s.step_at >= 0 && cap_ours >= s.step_at * 1e6) lat += s.step_ms;
        const double ready = cap_ours + lat * 1000;
        const double x = lock_mod(ready, s.P);           // our vblanks at whole refreshes
        const uint64_t cap = (uint64_t)std::llround(cap_air);
        lock.add((uint64_t)ready, cap, x);
        if (cap_ours >= third) {
            n_seen++;
            const bool l = x > s.P - s.cutoff;
            n_late += l;
            wait += l ? 2 * s.P - x : s.P - x;
            if (locked_cmd) { err += std::fabs(air_phase(cap, anchor, T_air)); n_err++; }
        }
        if (++n % 10 == 0 && lock.update((uint64_t)ready, s.P, s.k, 0, s.up)) {
            s.says++;
            if (cap_ours >= third) s.says_late++;
            if (s.follows) {
                const display::LeadLock::Request r = lock.request();
                T_air = r.period_q8 / 256.0;
                anchor = air_anchor(r.anchor, cap);
                locked_cmd = true;
            }
        }
        // The camera's next frame: its own, or toward the grid.
        double period = s.cam_period;
        if (locked_cmd) {
            double e = air_phase(cap, anchor, T_air);
            if (e > std::max(T_air * s.up / (s.up + 60), T_air / 8)) e -= T_air;
            period = T_air + std::clamp(-0.04 * e, -s.up, 60.0);
        }
        cap_air += period;
    }
    s.late = n_seen ? (double)n_late / n_seen : 1;
    s.wait_ms = n_seen ? wait / n_seen / 1000 : 0;
    s.err_us = n_err ? err / n_err : 1e9;
    s.T_err_ppm = (lock.frame_us() / (s.k * s.P * rate) - 1) * 1e6;
    s.held = lock.held();
}

int main() {
    // lock_target: the deadline just after the pictures. Arrivals 1.0-3.0 ms
    // into an 8 ms refresh, a picture due 1 ms before the vblank: the vblank
    // belongs 1 ms after the last of them - a shift of 3.0 + 1.0 - 8.0.
    {
        std::vector<double> u;
        for (int i = 0; i <= 100; i++) u.push_back(1000 + 20.0 * i);
        double w = 0, l = 0;
        const double g = display::lock_target(u, 8000, 1000, 0, &w, &l);
        CHECK(std::fabs(lock_wrap(g - 4000, 8000)) < 1);
        CHECK(l == 0 && std::fabs(w - 6000) < 1);                    // where it was: all in time, 6 ms to wait
        display::lock_target(u, 8000, 1000, g, &w, &l);
        CHECK(l == 0 && std::fabs(w - 2000) < 1);                    // there: 1 to 3 ms
        CHECK(display::lock_target(u, 8000, 1000, g + 20, &w, &l) == g + 20);   // near enough: it stays
        CHECK(display::lock_target({}, 8000, 1000, 77, &w, &l) == 77);
    }
    // The sorted cost (lock_target's candidates) is lock_cost's, wherever g is
    // and however the pictures fall - wrapped, bunched, on the candidates.
    {
        std::mt19937 rng(11);
        std::uniform_real_distribution<double> uni(0, 1);
        double worst = 0;
        for (int t = 0; t < 200; t++) {
            const double P = t % 2 ? 8320 : 16666.7, cut = 300 + 3000 * uni(rng);
            std::vector<double> u;
            const int n = 1 + (int)(400 * uni(rng));
            const double c0 = P * uni(rng), spread = P * uni(rng);
            for (int i = 0; i < n; i++) u.push_back(display::lock_mod(c0 + spread * uni(rng) * uni(rng), P));
            const display::LockCostSorted cs(u, P, cut);
            for (int j = 0; j < 40; j++) {
                const double g = j < 20 ? P * uni(rng) : display::lock_mod(u[j % n] + cut, P);
                worst = std::max(worst, std::fabs(cs(g) - display::lock_cost(u, P, cut, g, nullptr, nullptr)));
            }
        }
        CHECK(worst < 1e-3);
    }

    // The camera held: from a free-running 120.16 fps against a 120 Hz screen,
    // an air clock 40 ppm fast whose count wraps 32 bits on the way.
    {
        Sim s;
        run(s, 90);
        std::printf("120 Hz: late %.1f%%, wait %.2f ms, camera %.0f us from the grid, frame %+.1f ppm, %d said (%d in the last 30 s)\n",
                    s.late * 100, s.wait_ms, s.err_us, s.T_err_ppm, s.says, s.says_late);
        CHECK(s.held);
        CHECK(s.late < 0.03);               // the tail's share, no more
        CHECK(s.wait_ms < 4.2);             // the jitter's spread and the cutoff: not half a refresh on top
        CHECK(s.err_us < 150);
        CHECK(std::fabs(s.T_err_ppm) < 15);
        CHECK(s.says_late <= 60);           // some keep-alives and moves: not a stream
    }
    // Left alone (an air unit that takes no lock) the same pictures sweep the
    // refresh: a good share past the deadline. What LEAD is for.
    {
        Sim s;
        s.follows = false;
        run(s, 60);
        CHECK(s.late > 0.08);
        CHECK(!s.held);
    }
    // Other clocks, a slower screen (119.88 Hz), the least room to catch up
    // that LEAD is turned on with (300 ppm of a frame: 2.5 us).
    for (double ppm : {-120.0, 0.0, 90.0}) {
        Sim s;
        s.ppm = ppm;
        s.P = 1e6 / 119.88;
        s.up = 2.5;
        run(s, 90, 7);
        if (!(s.late < 0.03 && s.held)) std::printf("ppm %.0f: late %.1f%%, frame %+.1f ppm\n", ppm, s.late * 100, s.T_err_ppm);
        CHECK(s.held);
        CHECK(s.late < 0.03);
        CHECK(std::fabs(s.T_err_ppm) < 15);
    }
    // A 60 fps camera on the 120 Hz screen: two refreshes a frame.
    {
        Sim s;
        s.k = 2;
        s.cam_period = 1e6 / 60.03;
        run(s, 90, 3);
        CHECK(s.held);
        CHECK(s.late < 0.03);
        CHECK(std::fabs(s.T_err_ppm) < 20);
    }
    // A 50 fps camera on a 100 Hz screen, a little off 100 as they are: every
    // picture twice.
    for (double hz : {99.95, 100.0, 100.04}) {
        Sim s;
        s.P = 1e6 / hz;
        s.k = 2;
        s.cam_period = 1e6 / 50.1;
        run(s, 90, 4);
        std::printf("50 fps on %.2f Hz: late %.1f%%, wait %.2f ms, camera %.0f us from the grid, frame %+.1f ppm\n",
                    hz, s.late * 100, s.wait_ms, s.err_us, s.T_err_ppm);
        CHECK(s.held);
        CHECK(s.late < 0.03);
        CHECK(std::fabs(s.T_err_ppm) < 20);
    }
    // The way here gets 2.5 ms longer (a lower MCS): the grid moves with it.
    {
        Sim s;
        s.step_at = 30;
        s.step_ms = 2.5;
        run(s, 90, 5);
        CHECK(s.held);
        CHECK(s.late < 0.03);
        CHECK(s.wait_ms < 4.2);
    }
    // The air unit starts again (its clock from zero, the grid forgotten).
    {
        Sim s;
        s.reboot_at = 30;
        run(s, 90, 9);
        CHECK(s.held);
        CHECK(s.late < 0.03);
    }
    // Nothing to say before there are pictures, or of a screen with no refresh.
    {
        display::LeadLock l;
        CHECK(!l.update(1000, 8333, 1, 0, 5));
        CHECK(!l.update(1000, 0, 1, 0, 5));
        CHECK(l.request().period_q8 == 0 && !l.held() && !l.started());
        l.add(1, 0, 5);                     // no capture stamp: not a sample
        CHECK(l.pictures() == 0);
    }
    std::printf("%s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
