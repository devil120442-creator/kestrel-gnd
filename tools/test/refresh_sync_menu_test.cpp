// Host test of screen/refresh_sync_menu.hpp: DISPLAY > Refresh Sync's row as
// both receivers make it - what is offered, AUTO's meaning, the advice.
#include <cstdio>
#include "screen/refresh_sync_menu.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

namespace sv = display::sync_verified;

static bool offers(const screen::SyncRow& r, int v) {
    for (const auto& c : r.choices) if (c.value == v) return true;
    return false;
}

int main() {
    // A VRX Pro screen never calibrated, a 1080p60 one, a LEAD air unit at 60.
    screen::SyncFacts f;
    f.lead_capable = true;
    f.camera_fps = 60;
    f.modes = {{"1920x1080 @ 60 Hz", 60, true, true, false}};
    f.now.mode_hz = 60;
    f.now.camera_fps = 60;
    f.shown = sv::kAuto;
    screen::SyncRow r = screen::sync_row(f);
    CHECK(offers(r, sv::kOff) && offers(r, sv::kAuto) && offers(r, sv::kLead) && !offers(r, sv::kFollow));
    CHECK(r.value == sv::kAuto);
    CHECK(r.helps[0].find("FOLLOW: not tried") != std::string::npos);
    CHECK(screen::sync_run(sv::kAuto, f) == sv::kLead);
    CHECK(!screen::sync_takes(sv::kFollow, f));

    // The same screen on an AR9311: FOLLOW (the clock trim) not offered
    // either until calibration saw it; then offered, and AUTO runs it.
    f.clock_follow = true;
    r = screen::sync_row(f);
    CHECK(!offers(r, sv::kFollow) && offers(r, sv::kLead));
    CHECK(screen::sync_run(sv::kAuto, f) == sv::kLead);
    CHECK(screen::sync_help(sv::kAuto, f).find("Runs LEAD here") != std::string::npos);
    f.bits = sv::kFollowTried;   // it blanked
    r = screen::sync_row(f);
    CHECK(!offers(r, sv::kFollow) && r.helps[0].find("blanked") != std::string::npos);
    f.bits = sv::kFollowTried | sv::kFollowOk;
    r = screen::sync_row(f);
    CHECK(offers(r, sv::kFollow) && offers(r, sv::kLead));
    CHECK(screen::sync_run(sv::kAuto, f) == sv::kFollow);
    CHECK(screen::sync_help(sv::kFollow, f).find("clock follows the camera's 60.00 fps") != std::string::npos);
    f.now.mode = sv::kFollow;
    f.now.holding = true;
    CHECK(screen::sync_help(sv::kFollow, f).find("Holding now.") != std::string::npos);
    CHECK(screen::sync_help(sv::kAuto, f).find("Runs FOLLOW here") != std::string::npos);

    // A 50 fps camera on a 100 Hz screen: each picture shown twice, which LEAD
    // holds and the clock trim does not.
    {
        screen::SyncFacts g = f;
        g.modes = {{"1920x1080 @ 100 Hz", 100, true, true, false}};
        g.camera_fps = g.now.camera_fps = 50;
        g.now.mode_hz = 100;
        g.now.mode = sv::kLead;
        g.now.holding = true;
        CHECK(screen::sync_help(sv::kFollow, g).find("Cannot hold here: the screen shows each picture 2 times") == 0);
        CHECK(screen::sync_help(sv::kLead, g).find("held to this screen's 100.00 Hz") != std::string::npos);
        CHECK(screen::sync_help(sv::kLead, g).find("Holding now.") != std::string::npos);
        CHECK(screen::sync_help(sv::kAuto, g).find("Runs LEAD here") != std::string::npos);
        CHECK(!screen::needs_calibration(g.modes, 50, false));
        g.clock_follow = false;   // the VRX Pro stretches frames: it can
        CHECK(screen::sync_help(sv::kFollow, g).find("100.00 Hz run at 100.00 Hz") != std::string::npos);
    }

    // A 100 fps camera on that 60 Hz screen: LEAD still offered, and its help
    // asks for calibration (nothing listed in step).
    f.camera_fps = f.now.camera_fps = 100;
    f.now.mode = 0;
    r = screen::sync_row(f);
    CHECK(offers(r, sv::kLead));
    CHECK(screen::sync_help(sv::kLead, f).find("Calibrate Screen") != std::string::npos);
    CHECK(screen::needs_calibration(f.modes, 100, false));
    // A 720p100 calibration found, not listed: the advice names it.
    f.modes.push_back({"1280x720 @ 100 Hz", 100, false, true, false});
    f.has_auto = false;
    CHECK(screen::sync_help(sv::kLead, f).find("Cannot hold here. Pick 1280x720 @ 100 Hz in Screen Mode.") != std::string::npos);
    f.now.mode_hz = 100;
    r = screen::sync_row(f);
    CHECK(offers(r, sv::kLead));
    CHECK(screen::mode_advice(f.modes, 100, true, false) == "Pick 1280x720 @ 100 Hz in Screen Mode.");
    CHECK(screen::lead_rates(f.modes) == "60 or 100 fps");
    // No LEAD air unit: LEAD still offered, and its help says why it cannot hold.
    f.lead_capable = false;
    f.shown = sv::kLead;
    r = screen::sync_row(f);
    CHECK(offers(r, sv::kLead) && r.value == sv::kLead);
    CHECK(screen::sync_help(sv::kLead, f).find("does not hold its camera") != std::string::npos);
    // A built-in panel whose pixel clock is not trimmed (a board fact):
    // FOLLOW is not offered even where an old profile saw it, AUTO runs
    // LEAD, and the row says why instead of asking for calibration.
    f = screen::SyncFacts{};
    f.clock_follow = true;
    f.pixel_clock_trim = false;
    f.bits = sv::kFollowTried | sv::kFollowOk;
    f.lead_capable = true;
    f.camera_fps = 60;
    f.modes = {{"1920x1080 @ 60 Hz", 60, true, true, false}};
    f.now.mode_hz = 60;
    f.now.camera_fps = 60;
    f.shown = sv::kAuto;
    r = screen::sync_row(f);
    CHECK(offers(r, sv::kOff) && offers(r, sv::kAuto) && offers(r, sv::kLead) && !offers(r, sv::kFollow));
    CHECK(r.helps[0].find("FOLLOW: this panel's pixel clock is not trimmed") != std::string::npos);
    CHECK(screen::sync_run(sv::kAuto, f) == sv::kLead);
    CHECK(!screen::sync_takes(sv::kFollow, f) && screen::sync_takes(sv::kLead, f));
    CHECK(screen::sync_help(sv::kAuto, f).find("Runs LEAD here") != std::string::npos);
    if (fails) return 1;
    std::printf("refresh_sync_menu: ok\n");
    return 0;
}
