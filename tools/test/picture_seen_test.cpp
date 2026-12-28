// analog/picture_seen.hpp: which of the engine's locks count as a picture.
#include "analog/picture_seen.hpp"
#include <cstdio>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

struct Run {
    analog::PictureSeen seen;
    uint64_t now = 5000000;
    // ms of polls, 50 ms apart; how many of them counted as a picture.
    int polls(int ms, bool locked, double cn) {
        int n = 0;
        for (int t = 0; t < ms; t += 50) { now += 50000; n += seen.update(locked, cn, now); }
        return n;
    }
};

int main() {
    {   // An empty channel: short locks on noise, every few seconds, for minutes.
        Run r;
        int n = 0;
        for (int i = 0; i < 60; i++) n += r.polls(3000, false, 7) + r.polls(200 + i % 5 * 150, true, 7.5);
        CHECK(n == 0);
        // Noise that reads strong, shorter than a clear picture's third of a second
        for (int i = 0; i < 60; i++) n += r.polls(3000, false, 7) + r.polls(250, true, 20);
        CHECK(n == 0);
    }
    {   // A clear picture comes up in a third of a second, a weak one in one.
        Run r;
        r.polls(5000, false, 7);
        CHECK(r.polls(1000, true, 25) >= 14);
        Run w;
        w.polls(5000, false, 7);
        CHECK(w.polls(1000, true, 9) <= 1);
        CHECK(w.polls(1000, true, 9) == 20);
        Run f;                                  // its lock coming and going
        f.polls(5000, false, 7);
        for (int i = 0; i < 10; i++) { f.polls(300, true, 9); f.polls(100, false, 8); }
        CHECK(f.polls(300, true, 9) == 6);
    }
    {   // In flight: dropouts pass the engine's lock on as it is, and a picture
        // lost for longer is back at its first lock.
        Run r;
        r.polls(5000, true, 25);
        r.polls(1000, false, 7);
        CHECK(r.polls(50, true, 8) == 1);
        r.polls(20000, false, 7);
        CHECK(r.polls(50, true, 8) == 1);
        // Those locks do not hold the half minute open: noise after a landing
        // stops counting.
        int late = 0;
        for (int i = 0; i < 40; i++) { const int n = r.polls(3000, false, 7) + r.polls(200, true, 7.5); if (i >= 5) late += n; }
        CHECK(late == 0);
    }
    {   // Another channel starts from nothing.
        Run r;
        r.polls(5000, true, 25);
        r.seen.reset();
        CHECK(r.polls(200, true, 7.5) == 0);
    }
    if (fails) return 1;
    std::printf("picture_seen_test: ok\n");
    return 0;
}
