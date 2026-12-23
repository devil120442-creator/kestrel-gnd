// Host test of display/sync_verified.hpp: DISPLAY > Refresh Sync offers only
// what Calibrate Screen saw the screen take, AUTO picks FOLLOW where seen and
// LEAD otherwise, and NUDGE is gone.
//   g++ -std=c++17 -I. -o sync_verified_test tools/test/sync_verified_test.cpp
#include <cstdio>
#include <cstring>
#include "display/screen_profile.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main() {
    using namespace display::sync_verified;
    // Never calibrated: OFF, AUTO and LEAD, LEAD whether or not a mode is in step.
    CHECK(allowed(kOff, 0, false) && allowed(kAuto, 0, false));
    CHECK(!allowed(kFollow, 0, true));
    CHECK(allowed(kLead, 0, true) && allowed(kLead, 0, false));
    // NUDGE is gone: never offered, even where an old calibration saw it.
    CHECK(!allowed(kNudge, kNudgeTried | kNudgeOk, true));
    CHECK(allowed(kFollow, kFollowTried | kFollowOk, false));
    CHECK(!allowed(5, ~0, true) && !allowed(-1, ~0, true));
    // What runs: AUTO is FOLLOW where seen, else LEAD; a NUDGE saved before is
    // AUTO; FOLLOW not seen starts OFF; LEAD and OFF as they are; junk OFF.
    CHECK(effective(kAuto, 0) == kLead && effective(kAuto, kFollowTried | kFollowOk) == kFollow);
    CHECK(effective(kAuto, kFollowTried) == kLead);
    CHECK(effective(kNudge, 0) == kLead && effective(kNudge, kNudgeOk | kFollowOk) == kFollow);
    CHECK(effective(kFollow, kNudgeOk) == kOff && effective(kFollow, kFollowOk) == kFollow);
    CHECK(effective(kLead, 0) == kLead && effective(kOff, ~0) == kOff && effective(7, ~0) == kOff);
    CHECK(start_mode(kAuto, 0) == kLead);
    // The AR9311s' clock trim: a refresh a picture, or two pictures a refresh;
    // not two refreshes a picture. Nothing known: it may.
    CHECK(trim_fits(16667, 16667) && trim_fits(16667, 8333) && trim_fits(10000, 10000) && trim_fits(8333, 10000));
    CHECK(!trim_fits(10000, 20000) && !trim_fits(8333, 16667));
    CHECK(trim_fits(0, 20000) && trim_fits(10000, 0));
    // The menu: a saved NUDGE reads AUTO, junk OFF.
    CHECK(menu_value(kNudge) == kAuto && menu_value(kAuto) == kAuto && menu_value(kLead) == kLead && menu_value(9) == kOff);
    // Why not: untried, blanked, nothing in step.
    CHECK(why_not(kOff, 0, false) == nullptr && why_not(kAuto, 0, false) == nullptr);
    CHECK(std::strstr(why_not(kFollow, 0, false), "Calibrate Screen"));
    CHECK(std::strstr(why_not(kFollow, kFollowTried, false), "blanked"));
    CHECK(why_not(kLead, 0, false) == nullptr);
    // Screen Mode (ScreenProfile::usable): listed unless seen black, the
    // rest only once seen; native: usable and not seen converted.
    auto prof = [](const char* ok, const char* no, const char* conv = "") {
        display::ScreenProfile p;
        p.id = "X";
        p.ok = display::ScreenProfile::split(ok);
        p.no = display::ScreenProfile::split(no);
        p.conv = display::ScreenProfile::split(conv);
        return p;
    };
    CHECK(prof("", "").usable(""));
    CHECK(prof("", "").usable("1920x1080@120"));
    CHECK(!prof("", "1920x1080@60,1920x1080@120").usable("1920x1080@120"));
    CHECK(!prof("", "").usable("1920x1080@100!"));
    CHECK(!prof("1920x1080@100!", "").usable("1920x1080@100F"));
    CHECK(prof("1920x1080@100!,1920x1080@100F", "").usable("1920x1080@100F"));
    CHECK(!prof("1920x1080@100F", "").usable("1920x1080@10F"));   // whole keys only
    CHECK(!prof("1920x1080@100F", "").usable("1920x1080@100F120"));
    CHECK(prof("1920x1080@100F,1920x1080@100F120", "").usable("1920x1080@100F120"));
    CHECK(prof("1920x1080@100F", "", "1920x1080@100F").usable("1920x1080@100F"));
    CHECK(!prof("1920x1080@100F", "", "1920x1080@100F").native("1920x1080@100F"));
    CHECK(prof("", "", "").native("1920x1080@120") && !prof("", "", "1920x1080@120").native("1920x1080@120"));
    CHECK(!prof("", "").calibrated() && prof("", "1920x1080@60").calibrated());
    // In step: a whole multiple of the camera's rate, to 1%.
    CHECK(display::in_step(120, 60) && display::in_step(100, 100) && display::in_step(120.19, 60));
    CHECK(!display::in_step(120, 100) && !display::in_step(90, 60) && !display::in_step(0, 60));
    // Offered bits, a rate each.
    CHECK(display::ScreenProfile::offered_bit(100) != display::ScreenProfile::offered_bit(120));
    std::printf("%s (%d failures)\n", fails ? "FAILED" : "sync_verified: all passed", fails);
    return fails ? 1 : 0;
}
