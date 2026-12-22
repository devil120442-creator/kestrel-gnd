#pragma once
// Back held 8 s on a receiver's front panel (platform/panel_logic.hpp), as on
// stock: the way out of a screen that shows nothing, with no menu to be seen.
// The HDMI output goes to 720p60, and held again to 1080p60, and so on: the
// two modes nearly every screen or goggle takes one of. Their standard timing,
// whatever the screen's EDID lists - it is the EDID, or what was picked from
// it, that left the screen black. Kept at once as the screen's Screen Mode:
// there is no prompt to answer on a black screen, and the other mode is one
// more hold away. DISPLAY > Screen Mode > Auto undoes it.
#include <string>

#include "display/ascent_mode.hpp"

namespace display {

inline constexpr AscentMode screen_rescue_mode(int height, int hz) {
    return height == 720 && hz == 60 ? AscentMode{1080, 60} : AscentMode{720, 60};
}

// Its Screen Mode key: "1280x720@60!" (display/mode_key.h's standard timing).
inline std::string screen_rescue_key(AscentMode m) { return m.name() + "!"; }

// A key such a hold saves. Taken at a start without calibration having seen
// it, unlike any other mode the screen does not list.
inline bool is_screen_rescue_key(const std::string& key) {
    return key == screen_rescue_key({720, 60}) || key == screen_rescue_key({1080, 60});
}

}  // namespace display
