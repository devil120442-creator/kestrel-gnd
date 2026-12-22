// Host test of display/race_next.hpp with rows_race.hpp: a model of the
// renderer's deadline commit on a 1080p50 screen fed PAL fields, each queued at
// its first row (early) and whole at its last. Where the early field may not go
// up (the screen recorded, Refresh Sync not holding, a margin missed) as many
// fields go up as with WHOLE FIELDS at every phase of the vblank; where it may,
// every one goes up while its rows come.
//   g++ -std=c++17 -I. -o race_next_test tools/test/race_next_test.cpp
#include <cmath>
#include <cstdio>
#include <memory>
#include "display/race_next.hpp"
#include "display/rows_race.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

struct Pic { int n; bool early; double row_us; double last_in; };
using Ptr = std::shared_ptr<Pic>;
struct Up { int fields = 0, raced = 0; double longest = 0; };

// 500 fields 20 ms apart, 286 rows of 64 us; the vblank phase us after a
// field's first row. may: recording off and the lock in step.
static Up run(bool low_delay, bool may, double phase, double margin = 1000) {
    const double P = 20000, row = 64, commit = 1200, slack = 300, top = 700, bottom = 700 + 19180;
    const int rows = 286, fields = 500;
    Up up;
    Ptr latest;
    display::RaceNext<Ptr> next;
    int early_shown = -1, qi = 0, last_up = -1;
    double flip_at = -1, last_t = 0;
    for (double t = 0; t < fields * P; t += 100) {
        // the queue: 2 k = field k's first row, 2 k + 1 = its last
        for (;; qi++) {
            const int k = qi / 2;
            const bool early = !(qi & 1);
            const double last = k * P + (rows - 1) * row;
            if ((early ? k * P : last) > t) break;
            if (early && !low_delay) continue;
            auto du = std::make_shared<Pic>(Pic{k, early, low_delay ? row : 0, last});
            if (!early && early_shown == k) continue;   // adopt_early
            if (next.offer(latest, du)) continue;
            latest = du;
        }
        if (!latest || t < flip_at) continue;
        const double to_next = P - std::fmod(t - phase + 10 * P, P);
        if (to_next > commit || to_next < slack) continue;
        auto safe = [&](const Ptr& p) {
            return may && display::rows_race_ok(t + to_next, top, bottom, p->last_in, row, rows, margin);
        };
        if (latest->early && !safe(latest)) continue;
        next.commit(latest, safe);
        if (latest->early) { early_shown = latest->n; up.raced++; }
        CHECK(latest->n > last_up);   // never back
        last_up = latest->n;
        up.fields++;
        if (t - last_t > up.longest) up.longest = t - last_t;
        last_t = t;
        flip_at = t + to_next;
        latest = nullptr;
        next.reset();
    }
    return up;
}

int main() {
    int frozen = 0, fewer = 0;
    for (int i = 0; i < 200; i++) {
        const Up w = run(false, true, i * 100.0), l = run(true, false, i * 100.0);
        if (l.fields < 400) frozen++;
        if (l.fields < w.fields || l.longest > w.longest) fewer++;
        CHECK(l.raced == 0);
        // allowed, but at this phase the margin may be missed: moving all the same
        const Up r = run(true, true, i * 100.0);
        CHECK(r.fields >= w.fields - 1 && r.longest <= w.longest + 20000);
    }
    CHECK(frozen == 0);
    CHECK(fewer == 0);
    const Up r = run(true, true, 5000);   // the vblank 5 ms after the first row, as on the unit
    CHECK(r.fields >= 499 && r.raced >= r.fields - 1);
    CHECK(run(true, true, 5000, 30000).raced == 0 && run(true, true, 5000, 30000).fields >= 498);   // a margin never met
    std::printf("vblank at 5 ms: raced %d of %d; not allowed: %d up, frozen at %d of 200 phases\n", r.raced, r.fields,
                run(true, false, 5000).fields, frozen);
    if (fails) { std::printf("%d failed\n", fails); return 1; }
    std::printf("race_next_test: OK\n");
    return 0;
}
