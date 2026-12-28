#include "ui/stick_keys.hpp"

namespace kestrel_ui {
namespace {
bool centred(int v) { return v >= StickKeys::kCentreLo && v <= StickKeys::kCentreHi; }
int thrown(int v) { return v > StickKeys::kHigh ? 1 : v < StickKeys::kLow ? -1 : 0; }
}  // namespace

StickKeys::Action StickKeys::update(const StickSample& s, bool enabled, bool ui_open, uint64_t now_ms) {
    on_ = enabled || (ui_open && on_);
    if (!on_ || !s.usable()) {
        reset();
        hinted_ = false;
        return {};
    }
    const bool rest = centred(s.roll) && centred(s.pitch) && centred(s.yaw);
    if (rest) hinted_ = false;
    // With STICK COMMANDS DISABLE on the throttle may be anywhere: one that
    // springs to its middle goes up with every push of the yaw beside it.
    if (s.throttle > kThrottleDown && !s.commands_off) {
        reset();
        if (!ui_open || hinted_ || (!thrown(s.roll) && !thrown(s.pitch) && !thrown(s.yaw))) return {};
        hinted_ = true;
        return {What::ThrottleUp, Key::Menu, false};
    }
    if (rest) {
        held_ = Gesture::None;
        need_centre_ = false;
        ui_at_rest_ = ui_open;
        return {};
    }
    // One axis thrown with the other two centred, or the corner.
    const int r = thrown(s.roll), p = thrown(s.pitch), y = thrown(s.yaw);
    Gesture g = Gesture::None;
    if (y < 0 && p < 0 && r > 0) g = s.commands_off ? Gesture::Corner : Gesture::None;
    else if (p && centred(s.roll) && centred(s.yaw)) g = p > 0 ? Gesture::Up : Gesture::Down;
    else if (r && centred(s.pitch) && centred(s.yaw)) g = r > 0 ? Gesture::Right : Gesture::Left;
    else if (y && centred(s.roll) && centred(s.pitch)) g = y > 0 ? Gesture::YawRight : Gesture::YawLeft;
    if (need_centre_) return {};
    if (g == Gesture::None) {   // on the way, or two axes at once: a hold starts again
        held_ = g;
        return {};
    }

    Key key = Key::Menu;
    switch (g) {
    case Gesture::Up: key = Key::Up; break;
    case Gesture::Down: key = Key::Down; break;
    case Gesture::Left: key = Key::Left; break;
    case Gesture::Right: key = Key::Right; break;
    case Gesture::YawRight: key = Key::Enter; break;
    case Gesture::YawLeft: key = Key::Back; break;
    case Gesture::Corner: case Gesture::None: break;
    }
    if (g != held_) {
        held_ = g;
        since_ms_ = repeat_ms_ = now_ms;
        return ui_open && g != Gesture::Corner ? Action{What::Press, key, false} : Action{};
    }
    if (g == Gesture::Corner) {
        if (now_ms - since_ms_ < kOpenHoldMs) return {};
        reset();
        // One stick there before the other is a key (Back, Down) on the way: where
        // that closed the menu, the corner does not open it again.
        if (ui_open != ui_at_rest_) return {};
        return {What::Press, Key::Menu, false};
    }
    if (!ui_open || g == Gesture::YawLeft || g == Gesture::YawRight) return {};   // Enter and Back: once a push
    if (now_ms - since_ms_ < kRepeatAfterMs || now_ms - repeat_ms_ < kRepeatEveryMs) return {};
    repeat_ms_ = now_ms;
    return {What::Press, key, true};
}

}  // namespace kestrel_ui
