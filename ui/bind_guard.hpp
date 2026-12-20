#pragma once
#include "system/flight_telemetry.hpp"
#include <cstdint>

namespace kestrel_ui {
// The pairing window holds the link off for as long as it is open (two
// minutes, or until bind is pressed again): a known air unit does not link
// meanwhile. The bind button works with the menu shut, so one press in
// flight took the picture away. A window is therefore not opened while the
// quad is armed - the flight controller's last word, kept kBindArmedHoldUs
// past it: a link lost in flight is when a press costs the most (the link
// cannot come back), and a quad that stays out of reach (crashed, its
// battery out) stops refusing the bind to another after that. A window that
// is open can always be closed.
constexpr uint64_t kBindArmedHoldUs = 30000000;
constexpr const char* kBindRefusal = "Disarm first";
inline bool bind_refused(const BfTelem& flight, uint64_t now_us, bool window_open) {
    if (window_open || flight.arm != 1 || !flight.stamp_us) return false;
    return now_us <= flight.stamp_us || now_us - flight.stamp_us < kBindArmedHoldUs;
}
}
