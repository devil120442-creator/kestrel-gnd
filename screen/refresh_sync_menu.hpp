#pragma once
// DISPLAY > Refresh Sync's row, the same on every receiver: which values it
// offers on this screen and why not the others, each value's help line with
// the screen's refresh and the camera's rate as they are now, and what to do
// where it cannot hold (the Screen Mode in step, or calibrating). The VRX Pro's
// HUD (hud/osd_menu_rows.cpp) and the AR9311s' (app/ascent_main.cpp) both
// make their row from it. On both FOLLOW is offered only once Calibrate
// Screen saw the screen take it - not every screen does - and AUTO runs it
// there, else LEAD. Only how FOLLOW moves the screen differs: the VRX Pro
// changes its frame length, the AR9311s trim its pixel clock (clock_follow),
// and there AUTO also runs LEAD where the trim cannot reach the camera or the
// screen shows each picture several times.
// docs/screen-calibration.md.
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

#include "display/refresh_sync.hpp"
#include "display/screen_profile.hpp"
#include "display/sync_verified.hpp"
#include "ui/backend_state.hpp"

namespace screen {

inline const char* refresh_sync_label(int v) {
    return v == 4 ? "AUTO" : v == 3 ? "LEAD" : v == 2 ? "FOLLOW" : v == 1 ? "NUDGE" : "OFF";
}

inline std::string sync_text(const char* f, ...) __attribute__((format(printf, 1, 2)));
inline std::string sync_text(const char* f, ...) {
    char b[256];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof(b), f, ap);
    va_end(ap);
    return b;
}

// A Screen Mode of this screen, for what the help says to pick: at the size
// the screen is in now, usable (ScreenProfile::usable), and whether its EDID
// lists it or it is shown natively (not converted to another refresh).
struct ModeFact {
    std::string label;   // as Screen Mode names it
    int hz = 0;
    bool listed = true;
    bool native = true;
    bool fast = false;
};

// A mode of these in step with a camera at fps, shown natively.
inline bool mode_in_step(const std::vector<ModeFact>& modes, float fps) {
    if (fps <= 0) return false;
    for (const ModeFact& m : modes)
        if (m.native && display::in_step(m.hz, fps)) return true;
    return false;
}

// The camera rates these modes are in step with: "60 or 120 fps"; "" none.
inline std::string lead_rates(const std::vector<ModeFact>& modes) {
    std::vector<int> at;
    for (int fps : {60, 100, 120})
        if (mode_in_step(modes, (float)fps)) at.push_back(fps);
    std::string r;
    for (size_t i = 0; i < at.size(); i++)
        r += (i == 0 ? "" : i + 1 == at.size() ? " or " : ", ") + std::to_string(at[i]);
    return r.empty() ? r : r + " fps";
}

// What the help says to do when the screen's refresh is not in step with the
// camera: the Screen Mode in step with it - one the screen lists (Auto takes
// it, where there is an Auto), else another (once calibration saw it) - or,
// none at all, calibrating; calibrated and nothing, the camera rates the
// screen is in step at (VIDEO > Video Mode).
inline std::string mode_advice(const std::vector<ModeFact>& modes, float fps, bool calibrated, bool has_auto) {
    const ModeFact* listed = nullptr;
    const ModeFact* other = nullptr;
    for (const ModeFact& m : modes) {
        if (!m.native || !display::in_step(m.hz, fps)) continue;
        if (m.listed && (!listed || m.hz > listed->hz)) listed = &m;
        if (!m.listed && (!other || m.hz > other->hz || (m.hz == other->hz && m.fast))) other = &m;
    }
    if (listed)
        return "Set Screen Mode to " + listed->label + (has_auto ? ", or to Auto, which picks it." : ".");
    if (other)
        return "Pick " + other->label + " in Screen Mode" +
               (has_auto ? ", or Calibrate Screen: Auto then uses it." : ".");
    if (!calibrated) return "Calibrate Screen finds a mode this screen takes at the camera's rate, if there is one.";
    const std::string rates = lead_rates(modes);
    if (rates.empty()) return "Calibration found no mode of this screen in step with a camera rate.";
    return "This screen is in step at " + rates + ": set VIDEO > Video Mode to one of them.";
}

// Whether a Refresh Sync on now has nothing to hold: no mode the screen lists
// is in step with the camera, and the screen has not been calibrated (one it
// does not list, in step, may yet be).
inline bool needs_calibration(const std::vector<ModeFact>& modes, float fps, bool calibrated) {
    if (fps <= 0 || calibrated) return false;
    for (const ModeFact& m : modes)
        if (m.listed && display::in_step(m.hz, fps)) return false;
    return true;
}

// What the row is made from.
struct SyncFacts {
    int bits = 0;                  // the screen's calibration answers (ScreenProfile::sync)
    bool clock_follow = false;     // FOLLOW trims the screen's clock (the AR9311s)
    bool pixel_clock_trim = true;  // this panel's clock may be trimmed at all (a board fact)
    bool lead_capable = false;     // the air unit holds its camera to a screen (its info's camlock=)
    std::vector<ModeFact> modes;   // the screen's, at its size now
    bool calibrated = false;
    bool has_auto = true;          // Screen Mode has an Auto that follows the camera
    float camera_fps = 0;          // its named rate, before the display has measured it
    display::RefreshSync now;      // what the display runs, and how it holds
    int shown = 4;                 // the value the row is on (the saved one, or one on trial)
};

// The calibration answers FOLLOW is offered by. A panel whose clock is
// not trimmed never takes FOLLOW, whatever an old profile says.
inline int sync_bits(const SyncFacts& f) {
    return f.pixel_clock_trim ? f.bits : f.bits & ~display::sync_verified::kFollowOk;
}
// LEAD can hold here: the air unit holds its camera, and a mode is in step.
inline bool lead_in_step(const SyncFacts& f) {
    const float fps = f.now.camera_fps > 0 ? f.now.camera_fps : f.camera_fps;
    return f.lead_capable && mode_in_step(f.modes, fps);
}
// What the display runs for a saved value: AUTO and FOLLOW as calibration saw
// the screen (sync_verified::effective; the AR9311s may still move AUTO to
// LEAD where the trim cannot reach).
inline int sync_run(int value, const SyncFacts& f) { return display::sync_verified::effective(value, sync_bits(f)); }

// Value mode's help, one line: what it does, with the screen's refresh and
// the camera's rate where both are known - and where it cannot hold, why and
// what to do.
inline std::string sync_help(int mode, const SyncFacts& f) {
    namespace sv = display::sync_verified;
    const display::RefreshSync& rs = f.now;
    const float hz = rs.mode_hz, fps = rs.camera_fps > 0 ? rs.camera_fps : f.camera_fps;
    const bool live = hz > 0 && fps > 0;
    const int running = rs.mode;
    std::string now;
    if (live && mode == running && running)
        now = rs.holding ? " Holding now." : rs.why ? sync_text(" Now: %s.", rs.why) : "";
    switch (mode) {
    case sv::kFollow:
        if (!f.pixel_clock_trim)
            return "This panel's pixel clock is not trimmed, so FOLLOW is not offered.";
        if (f.clock_follow) {
            if (live && !display::in_step(hz, fps))
                return "Cannot hold here: the refresh is not the camera's rate or twice it. " +
                       mode_advice(f.modes, fps, f.calibrated, f.has_auto);
            if (live && !sv::trim_fits(1e6 / hz, 1e6 / fps))
                return sync_text("Cannot hold here: the screen shows each picture %.0f times, and its clock follows "
                                 "only one that it shows once. AUTO and LEAD can hold it.", std::round(hz / fps));
            if (live) return sync_text("The screen's clock follows the camera's %.2f fps, by a fraction of a percent.%s",
                                       fps, now.c_str());
            return "The screen's clock follows the camera's, by a fraction of a percent.";
        }
        if (live && fps > hz / 0.995f)
            return sync_text("Cannot hold: the camera's %.2f fps is faster than this screen's %.2f Hz.", fps, hz);
        if (live)
            return sync_text("The screen's frames follow the camera's: %.2f Hz run at %.2f Hz.%s", hz,
                             std::max(1.0f, std::floor(hz / fps + 1e-6f)) * fps, now.c_str());
        return "The screen's frames follow the camera's: the lowest latency, for screens that take it.";
    case sv::kLead:
        if (!f.lead_capable)
            return "Cannot hold: this air unit does not hold its camera to a screen. The newest picture is shown at "
                   "each refresh.";
        if (live && !display::in_step(hz, fps))
            return "Cannot hold here. " + mode_advice(f.modes, fps, f.calibrated, f.has_auto);
        if (live) return sync_text("The camera is held to this screen's %.2f Hz, which is left alone.%s", hz, now.c_str());
        return "The camera is held to the screen, which is left alone.";
    case sv::kAuto: {
        if (!f.pixel_clock_trim)
            return "Runs LEAD here: this panel's pixel clock is not trimmed, so FOLLOW is not offered.";
        const int eff = sv::effective(sv::kAuto, sync_bits(f));
        if (f.clock_follow && eff == sv::kFollow)
            return sync_text("Runs %s here: FOLLOW, seen on this screen, and LEAD where the screen's clock cannot reach "
                             "the camera's rate.", refresh_sync_label(running == sv::kLead ? sv::kLead : sv::kFollow));
        return sync_text("Runs %s here: FOLLOW where calibration saw this screen take it, else LEAD.",
                         refresh_sync_label(eff));
    }
    default: return "The screen keeps its own timing: the pictures land wherever its refresh is.";
    }
}

// The row: OFF, AUTO, FOLLOW, LEAD - those this screen takes (sync_verified:
// LEAD always, FOLLOW once calibration saw it),
// each with its help; OFF's says what is not offered, and why. A value not
// offered reads OFF: it does nothing on this screen.
struct SyncRow {
    std::vector<kestrel_ui::ReceiverChoice> choices;
    std::vector<std::string> helps;
    int value = 0;
};
inline SyncRow sync_row(const SyncFacts& f) {
    namespace sv = display::sync_verified;
    const int bits = sync_bits(f);
    const bool lead = lead_in_step(f);
    SyncRow r;
    std::string missing;
    for (int m : {sv::kOff, sv::kAuto, sv::kFollow, sv::kLead}) {
        if (sv::allowed(m, bits, lead)) {
            r.choices.push_back({m, refresh_sync_label(m)});
            r.helps.push_back(sync_help(m, f));
        } else {
            const char* why = m == sv::kFollow && !f.pixel_clock_trim
                                  ? "this panel's pixel clock is not trimmed"
                                  : sv::why_not(m, bits, lead);
            missing += sync_text("%s%s: %s", missing.empty() ? "" : "; ", refresh_sync_label(m), why);
        }
    }
    if (!missing.empty() && !r.helps.empty()) r.helps[0] = "Not offered here - " + missing + ".";
    r.value = sv::allowed(f.shown, bits, lead) ? f.shown : sv::kOff;
    return r;
}
// Whether the row takes value (only what this screen was seen to take).
inline bool sync_takes(int value, const SyncFacts& f) {
    return display::sync_verified::allowed(value, sync_bits(f), lead_in_step(f));
}

}  // namespace screen
