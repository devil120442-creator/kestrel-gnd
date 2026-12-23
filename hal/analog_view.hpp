#pragma once
// How the analog picture sits on the screen (RADIO > Aspect), set by the
// analog receiver while it runs: the display (DrmDevice::video_geometry) places the video
// plane by it. -1: not the analog receiver's picture - the plane's whole
// rectangle, as for HD. Else gnd::kOptAspect's value: 0 4:3 (bars at the
// sides), 1 16:9 (the whole screen), 2 ZOOM (4:3 filling the width, its top
// and bottom cut).
#include <atomic>

namespace hal {
inline std::atomic<int> g_analog_aspect{-1};

// A picture that is 4:3 by its own size, within a percent (an air unit's, VIDEO
// > Aspect Ratio): shown as it is, black at its sides.
inline bool picture_is_4x3(unsigned w, unsigned h) {
    const long long d = 3LL * w - 4LL * h;
    return h && (d < 0 ? -d : d) * 100 <= 4LL * h;
}
}  // namespace hal
