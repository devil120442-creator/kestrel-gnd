#pragma once
#include "display/ascent_mode.hpp"
#include "display/screen_rescue.hpp"
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

namespace display {
enum class SessionResult { Stopped, Failed, DisplayFailed };
// A trial is never persisted until explicitly confirmed. The application
// recreates its display session when restart is set, including on timeout.
class ModeTrial {
public:
    explicit ModeTrial(AscentMode mode) : current(mode), confirmed(mode) {
        if (!mode.valid()) throw std::invalid_argument("Unsupported screen mode");
    }
    AscentMode current, confirmed;
    bool pending = false, restart = false;
    uint64_t deadline = 0;
    // The screen the mode is for (the ID in its EDID, "" none), once a
    // session has read it; whether confirmed is Auto's (no mode saved for
    // that screen); whether a display failure moved the mode, after which
    // neither Auto nor the start fallback moves it again (they could take
    // it back to the mode that failed, and round again).
    std::string screen;
    bool screen_known = false, automatic = false, recovered = false;
    // The mode Back held 8 s left the screen in (display/screen_rescue.hpp):
    // the start fallback leaves it alone, though the screen does not list it.
    std::optional<AscentMode> rescued;
    // The screen the last session ended for (ScreenWatcher::changed_id), for
    // the next one to go by if it reads no ID itself.
    std::string arrived;
    // A session's screen: a new one (or the first) starts in its saved mode,
    // or Auto with none saved - current kept until Auto has the screen's
    // modes to pick from. False for the screen already in use.
    bool for_screen(const std::string& id, std::optional<AscentMode> saved) {
        if (screen_known && id == screen) return false;
        screen = id; screen_known = true;
        pending = recovered = false; deadline = 0;
        rescued.reset();
        automatic = !(saved && saved->valid());
        if (!automatic) current = confirmed = *saved;
        return true;
    }
    void select(AscentMode mode) {
        if (!mode.valid()) throw std::invalid_argument("Unsupported screen mode");
        if (mode == current) return;
        current = mode; pending = restart = true; deadline = 0;
    }
    // Back held 8 s: 720p60, or 1080p60 from there, kept as it is - over a
    // trial, Auto or a mode a display failure left.
    void rescue() {
        current = confirmed = screen_rescue_mode(current.height, current.hz);
        rescued = current;
        pending = automatic = recovered = false; restart = true; deadline = 0;
    }
    void started(uint64_t now) { if (pending) deadline = now + 15000000; }
    void keep() { confirmed = current; pending = false; deadline = 0; }
    void revert() { current = confirmed; pending = false; restart = true; deadline = 0; }
    // Decoder/radio failures say nothing about the selected HDMI mode.
    bool recover(SessionResult result) {
        if (result != SessionResult::DisplayFailed) return false;
        if (pending) revert();
        else if (current != 1080) { current = confirmed = 1080; restart = true; automatic = false; }
        else return false;
        recovered = true;
        return true;
    }
    bool tick(uint64_t now) {
        if (!pending || !deadline || now < deadline) return false;
        revert(); return true;
    }
};

// The mode a session starts the screen in instead of `current`, if the screen
// cannot be trusted with it: usable(m) says whether this screen may be given
// m (it lists it, or Calibrate Screen saw it show it - as Screen Mode offers
// it - and the firmware drives it). A saved mode, or the default 1080p60, the
// screen does not list would leave it black, with no menu to change it by (a
// goggle that takes only 720p over HDMI, from a P1 Nano VRX). Nothing if
// current is usable, or nothing else is (a screen with no EDID: kept as asked).
// 60 Hz first, 1080p before 720p; the fast 720p modes last, as the decoder
// shrinks the picture there and some screens split at 100 Hz.
template <class Usable>
inline std::optional<AscentMode> screen_start_fallback(AscentMode current, Usable usable) {
    if (usable(current)) return std::nullopt;
    static constexpr AscentMode order[] = {{1080, 60}, {720, 60}, {1080, 50}, {720, 50}, {720, 120}, {720, 100}};
    for (const auto m : order)
        if (m != current && usable(m)) return m;
    return std::nullopt;
}

// Screen Mode Auto on the AR9311s: the first of the display controller's
// modes the screen lists (listed(m): it does, calibration did not see it
// black, and the firmware drives it), in the VRX Pro's Auto order
// (display/kms/mode_follow.h) - 720p above 60 Hz the fastest first, then
// 1080p, then 720p, each the faster first. 1080p above 60 Hz is past the VO.
// Nothing if the screen lists none of them (screen_auto_guess is then asked).
template <class Listed>
inline std::optional<AscentMode> screen_auto_mode(Listed listed) {
    static constexpr AscentMode order[] = {{720, 120}, {720, 100}, {1080, 60}, {1080, 50}, {720, 60}, {720, 50}};
    for (const auto m : order)
        if (listed(m)) return m;
    return std::nullopt;
}

// Auto on a screen that has an EDID but lists none of this receiver's modes by
// their standard timings: near(m), a mode it lists by other timings or showed
// in calibration, the safe ones first; else 1080p60, or 720p60 where the EDID's
// limits rule 1080p60 out. allowed(m): inside those limits, driven by the
// firmware, and not seen black in calibration. Nothing: as it is.
template <class Near, class Allowed>
inline std::optional<AscentMode> screen_auto_guess(Near near, Allowed allowed) {
    static constexpr AscentMode order[] = {{1080, 60}, {720, 60}, {1080, 50}, {720, 50}, {720, 120}, {720, 100}};
    for (const auto m : order)
        if (near(m) && allowed(m)) return m;
    for (const AscentMode m : {AscentMode{1080, 60}, AscentMode{720, 60}})
        if (allowed(m)) return m;
    return std::nullopt;
}
} // namespace display
