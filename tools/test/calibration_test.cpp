// Host test of display/calibration.hpp: Calibrate Screen's steps, what it
// skips, what it keeps and the Screen Mode it leaves.
#include <cstdio>
#include "display/calibration.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

using display::CalibrationRun;
using display::CalMode;
using Stage = CalibrationRun::Stage;

int main() {
    const std::vector<CalMode> modes = {
        {"1920x1080@100!", "100 standard", 100, false},
        {"1920x1080@100F", "100 FAST", 100, true},
        {"1920x1080@100F90", "100 FAST from 90", 100, true},
        {"1920x1080@120", "120 listed", 120, false},
        {"1920x1080@60", "60 listed", 60, false},
    };
    // The listed modes first (in their order), then the others; a FAST one
    // seen at a rate skips the rest at that rate; then FOLLOW, then done.
    // No home set: a no goes straight on.
    {
        CalibrationRun r(modes, "1920x1080@120");
        CHECK(r.stage() == Stage::Mode && r.showing() == "1920x1080@120" && r.answer_ms() == CalibrationRun::kAnswerMs);
        r.answer(true);
        CHECK(r.showing() == "1920x1080@60");
        r.answer(false);                       // 60 not seen
        CHECK(r.stage() == Stage::Mode && r.showing() == "1920x1080@100!");
        r.answer(false);
        CHECK(r.showing() == "1920x1080@100F" && r.index() == 3);
        {
            // The panel's list: done, the one asked now, those to come, FOLLOW.
            using R = CalibrationRun::Result;
            const auto it = r.items();
            CHECK(it.size() == 6 && it[0].result == R::Pass && it[1].result == R::Fail && it[2].result == R::Fail);
            CHECK(it[3].result == R::Now && it[3].label == "100 FAST" && it[4].result == R::Waiting);
            CHECK(it[5].label == "120 listed, FOLLOW" && it[5].result == R::Waiting);
        }
        r.answer(true);                        // FAST seen at 100: @100F90 skipped
        CHECK(r.stage() == Stage::Follow && r.showing() == "1920x1080@120");
        CHECK(r.items()[4].result == CalibrationRun::Result::Skipped);
        CHECK(r.answer_ms() == CalibrationRun::kFollowSettleMs + CalibrationRun::kFollowMs);
        r.answer(true);
        CHECK(r.stage() == Stage::Done && r.showing().empty());
        r.set_follow_fps(100);
        CHECK(r.items()[5].label == "120 listed, FOLLOW 100 fps");
        CHECK(r.items()[1].result == CalibrationRun::Result::Fail && r.items()[5].result == CalibrationRun::Result::Pass);
        display::ScreenProfile p;
        p.id = "X";
        p.conv = {"1920x1080@120"};
        r.apply(p);
        CHECK(display::ScreenProfile::join(p.ok) == "1920x1080@120,1920x1080@100F");
        CHECK(display::ScreenProfile::join(p.no) == "1920x1080@60,1920x1080@100!");
        CHECK(p.conv.empty() && p.follow_ok() && p.native("1920x1080@120"));
        // Screen Mode: Auto with one seen at the camera's rate; else the fastest seen.
        CHECK(r.pick(100).empty() && r.pick(120).empty());
        CHECK(r.pick(60) == "1920x1080@120");
        CHECK(r.pick(50) == "1920x1080@100F");            // in step, not the faster 120
        CHECK(r.pick(90) == "1920x1080@120");             // none in step: the fastest
    }
    // No FOLLOW to try: done after the modes; FOLLOW blanked: tried, not ok.
    {
        CalibrationRun r({modes[3]}, "");
        r.answer(false);
        CHECK(r.stage() == Stage::Done && r.pick(100).empty());
        CalibrationRun f({}, "1920x1080@120");
        CHECK(f.stage() == Stage::Follow);
        f.answer(false);
        display::ScreenProfile p;
        f.apply(p);
        CHECK(!p.follow_ok() && (p.sync & display::sync_verified::kFollowTried));
        CalibrationRun none({}, "");
        CHECK(none.stage() == Stage::Done);
    }
    // FAST beats the standard timing at the same rate for a fixed pick.
    {
        CalibrationRun r({{"1920x1080@120!", "", 120, false}, {"1920x1080@100", "", 100, false}}, "");
        r.answer(true);
        r.answer(true);
        CHECK(r.pick(60) == "1920x1080@120!");
        CHECK(CalibrationRun::rate("1920x1080@100F120") == 100);
    }
    // 720p beside 1080p: a FAST one seen at 1080p skips nothing at 720p,
    // and the pick stays at the size it was started at.
    {
        CalibrationRun r({{"1920x1080@100F", "", 100, true}, {"1920x1080@100!", "", 100, false},
                          {"1280x720@100F", "", 100, true}, {"1280x720@120", "", 120, false}}, "");
        CHECK(r.mode().key == "1280x720@120");            // listed: first
        r.answer(true);
        r.answer(true);                                   // 1080p100 FAST seen: 1080p100 standard skipped
        CHECK(r.mode().key == "1280x720@100F");           // ... but not 720p100
        r.answer(true);
        CHECK(r.stage() == Stage::Done);
        CHECK(r.pick(100, "1920x1080").empty());          // Auto: 1080p100 seen
        CHECK(r.pick(60, "1920x1080") == "1920x1080@100F");   // never 720p120, the fastest
        CHECK(r.pick(60) == "1280x720@120");
        CHECK(CalibrationRun::size("1280x720@100F120") == "1280x720");
    }
    // A home set: after a no, the check - home shown and asked about. Yes:
    // on; the no stands. A yes needs no check.
    {
        CalibrationRun r(modes, "1920x1080@120");
        r.set_home("home", "1920x1080 @ 60 Hz");
        r.answer(true);                                   // 120 listed: no check
        CHECK(r.stage() == Stage::Mode && r.showing() == "1920x1080@60");
        r.answer(false);
        CHECK(r.stage() == Stage::Check && r.showing() == "home" && r.answer_ms() == CalibrationRun::kAnswerMs);
        CHECK(r.home_label() == "1920x1080 @ 60 Hz");
        {
            using R = CalibrationRun::Result;
            const auto it = r.items();                    // nothing asked now: the check is not a mode
            CHECK(it[1].result == R::Fail && it[2].result == R::Waiting);
            for (const auto& i : it) CHECK(i.result != R::Now);
        }
        r.answer(true);                                   // the picture is back
        CHECK(r.stage() == Stage::Mode && r.showing() == "1920x1080@100!");
        CHECK(r.skip_after_stuck().empty());
        // A no on the last mode, the check passed: on to FOLLOW.
        CalibrationRun last({modes[3]}, "1920x1080@120");
        last.set_home("home", "");
        last.answer(false);
        CHECK(last.stage() == Stage::Check);
        last.answer(true);
        CHECK(last.stage() == Stage::Follow);
    }
    // The check not passed: stuck - the run over, nothing more asked, the
    // mode before it to skip; never home itself.
    {
        CalibrationRun r(modes, "1920x1080@120");
        r.set_home("home", "1920x1080 @ 60 Hz");
        r.answer(true);
        r.answer(true);
        r.answer(false);                                  // 100 standard: black
        CHECK(r.stage() == Stage::Check);
        r.answer(false);                                  // still nothing back home
        CHECK(r.stage() == Stage::Stuck && r.showing().empty());
        CHECK(r.stuck_key() == "1920x1080@100!" && r.skip_after_stuck() == "1920x1080@100!");
        using R = CalibrationRun::Result;
        const auto it = r.items();
        CHECK(it[2].result == R::Fail && it[3].result == R::Waiting && it[5].result == R::Waiting);
        r.answer(true);                                   // nothing after the end
        CHECK(r.stage() == Stage::Stuck);
        CalibrationRun h({modes[3], modes[4]}, "");
        h.set_home("1920x1080@120", "120");
        h.answer(false);                                  // home itself not seen
        h.answer(false);
        CHECK(h.stage() == Stage::Stuck && h.skip_after_stuck().empty());
    }
    // Modes skipped (a past run stuck there): not asked, SKIPPED on the
    // panel from the start, kept skipped and as no in the profile. set_skip
    // only before the first answer; set again empty, all asked.
    {
        CalibrationRun r(modes, "");
        r.set_skip({"1920x1080@100!", "1920x1080@60"});
        CHECK(r.skipping().size() == 2);
        using R = CalibrationRun::Result;
        CHECK(r.items()[1].result == R::Skipped && r.items()[2].result == R::Skipped);
        r.set_skip({});
        CHECK(r.skipping().empty() && r.items()[1].result == R::Waiting);
        r.set_skip({"1920x1080@100!", "1920x1080@60"});
        CHECK(r.showing() == "1920x1080@120");
        r.answer(true);
        CHECK(r.showing() == "1920x1080@100F");           // 60 and 100 standard skipped
        r.set_skip({});                                   // too late: ignored
        CHECK(r.skipping().size() == 2);
        r.answer(false);
        r.answer(false);
        CHECK(r.stage() == Stage::Done);
        display::ScreenProfile p;
        r.apply(p);
        CHECK(display::ScreenProfile::join(p.skip) == "1920x1080@60,1920x1080@100!");
        CHECK(p.said_no("1920x1080@60") && !p.usable("1920x1080@60") && p.seen("1920x1080@120"));
        // All skipped: straight to FOLLOW.
        CalibrationRun f({modes[3]}, "1920x1080@120");
        f.set_skip({"1920x1080@120"});
        CHECK(f.stage() == Stage::Follow);
        f.set_skip({});
        CHECK(f.stage() == Stage::Mode && f.showing() == "1920x1080@120");
    }
    std::printf(fails ? "calibration_test: %d FAILED\n" : "calibration_test: all passed\n", fails);
    return fails != 0;
}
