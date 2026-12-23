#pragma once
#include <string>
// DISPLAY > Refresh Sync, only what this screen was seen to take. Calibrate
// Screen (hud/osd_calibrate.cpp) tries FOLLOW's timing changes on it and
// asks whoever wears it whether the picture stayed on; the answer is kept per
// screen (display::setting::screen_cal_sync), and the menu offers FOLLOW only
// where seen - with LEAD, which changes nothing of the screen's timing, where
// a mode of the screen is in step with the camera, and AUTO, which picks
// between them (docs/screen-calibration.md).
namespace display {
namespace sync_verified {

// screen_cal_sync_<ID>'s bits. NUDGE's are from calibrations before it was
// removed (LEAD does its job by moving the camera instead), and read no more.
constexpr int kNudgeTried = 1, kNudgeOk = 2, kFollowTried = 4, kFollowOk = 8;

// Refresh Sync's values as saved (display::setting::display_lock): 0 OFF,
// 1 NUDGE (removed: read as AUTO), 2 FOLLOW, 3 LEAD, 4 AUTO - FOLLOW where
// calibration saw the screen take it, else LEAD, which holds wherever a mode
// is in step with the camera and does nothing elsewhere. The display lock
// runs 0, 2 or 3 (effective).
constexpr int kOff = 0, kNudge = 1, kFollow = 2, kLead = 3, kAuto = 4;

// What the display lock runs for the saved value on a screen whose
// calibration answers are `bits`: AUTO (and a NUDGE saved before) as above;
// FOLLOW not seen on this screen, OFF (a screen that blanks on it would
// start dark); LEAD and OFF as they are.
inline int effective(int saved, int bits) {
    switch (saved) {
    case kNudge:
    case kAuto: return (bits & kFollowOk) ? kFollow : kLead;
    case kFollow: return (bits & kFollowOk) ? kFollow : kOff;
    case kLead: return kLead;
    default: return kOff;
    }
}

// Whether an AR9311's FOLLOW, which trims the pixel clock, can hold a screen of
// refresh_us to a camera's frames: one refresh a picture, or two pictures a
// refresh. Not several refreshes a picture (50 fps on 100 Hz, 60 on 120):
// there AUTO runs LEAD, where LEAD can hold.
inline bool trim_fits(double refresh_us, double frame_us) {
    return !(refresh_us > 0 && frame_us >= 1.5 * refresh_us);
}

// The menu's value for the saved one: NUDGE saved before reads AUTO.
inline int menu_value(int saved) { return saved == kNudge ? kAuto : saved < 0 || saved > kAuto ? kOff : saved; }

// Whether the menu offers value `mode` on this screen. LEAD always: it never
// touches the screen's timing, so it is the pilot's to pick even where it
// cannot hold (its help says why; the newest picture is then shown at each refresh).
// lead_in_step (a mode in step with the camera) no longer decides it.
inline bool allowed(int mode, int bits, bool lead_in_step) {
    (void)lead_in_step;
    switch (mode) {
    case kOff:
    case kAuto:
    case kLead: return true;
    case kFollow: return (bits & kFollowOk) != 0;
    default: return false;
    }
}

// The value a run starts with (the display lock's) from the saved one.
inline int start_mode(int saved, int bits) { return effective(saved, bits); }

// Why a value is not offered, for the row's help; nullptr: it is.
inline const char* why_not(int mode, int bits, bool lead_in_step) {
    if (allowed(mode, bits, lead_in_step)) return nullptr;
    switch (mode) {
    case kFollow:
        if (!(bits & kFollowTried)) return "not tried on this screen: Calibrate Screen";
        return "this screen blanked on it in calibration";
    default: return "";
    }
}

}  // namespace sync_verified
}  // namespace display
