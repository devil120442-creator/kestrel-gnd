// Host test of display/rows_race.hpp: an analog field put up while its rows
// are still coming (VIDEO > Display LOW DELAY) only where each of its rows is
// in before the scan-out reaches it, and the time the display lock is told it
// is ready.
//   g++ -std=c++17 -I. -o rows_race_test tools/test/rows_race_test.cpp
#include <cstdio>
#include "display/rows_race.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main() {
    using display::rows_race_ok;
    using display::rows_ready_us;
    // A PAL field, 288 rows 64 us apart, its first row in at 1000 us, its last
    // at 1000 + 287 * 64 = 19368 us; a margin of 1 ms.
    const double row = 64, first = 1000, last = first + 287 * row, m = 1000;
    // 1080p50 (FOLLOW from a 50 Hz mode): the picture's rows reached 0 and
    // 19 200 us after the vblank - slower than the rows come: the top decides.
    CHECK(rows_race_ok(first + m, 0, 19200, last, row, 288, m));
    CHECK(!rows_race_ok(first + m - 1, 0, 19200, last, row, 288, m));
    // 1080 rows of a 60 Hz mode stretched to 50 (FOLLOW): the picture scanned
    // in 16 000 us, faster than its rows come: the bottom decides.
    CHECK(!rows_race_ok(first + m, 0, 16000, last, row, 288, m));
    CHECK(rows_race_ok(last + m - 16000, 0, 16000, last, row, 288, m));
    CHECK(!rows_race_ok(last + m - 16001, 0, 16000, last, row, 288, m));
    // A picture placed lower (a tile, a smaller Picture Size): the same rule
    // from where the scan-out reaches it.
    CHECK(rows_race_ok(first + m - 500, 500, 19700, last, row, 288, m));
    // Not known: never.
    CHECK(!rows_race_ok(first + m, 0, 19200, 0, row, 288, m));
    CHECK(!rows_race_ok(first + m, 0, 19200, last, 0, 288, m));
    CHECK(!rows_race_ok(first + m, 0, 19200, last, row, 0, m));
    // Ready: now where the scan-out is the slower (the commit 1.2 ms before
    // its vblank then makes the top's margin); later by as much as the
    // scan-out would overtake the last row otherwise, and the vblank the lock
    // then aims for (ready + 1.2 ms + 0.1) puts it up in time.
    CHECK(rows_ready_us(first, last, 19200, m, 1200) == first);
    const double r = rows_ready_us(first, last, 16000, m, 1200);
    CHECK(r == last + m - 16000 - 1200);
    CHECK(rows_race_ok(r + 1200 + 100, 0, 16000, last, row, 288, m));
    // Whether it races at all: at a 50 Hz mode (the scan-out no faster than
    // the rows) yes; a 60 Hz mode stretched to 50, or a 100 Hz one, no - the
    // field goes up whole, as without LOW DELAY.
    using display::rows_race_fits;
    CHECK(rows_race_fits(600, 19800, row, 288));
    CHECK(rows_race_fits(0, 287 * row, row, 288));
    CHECK(!rows_race_fits(600, 16600, row, 288));
    CHECK(!rows_race_fits(300, 8300, row, 288));
    CHECK(!rows_race_fits(0, 19200, 0, 288));
    CHECK(!rows_race_fits(0, 19200, row, 1));
    if (fails) { std::printf("%d failed\n", fails); return 1; }
    std::printf("rows_race_test: OK\n");
    return 0;
}
