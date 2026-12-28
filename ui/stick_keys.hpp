#pragma once
// SYSTEM > RC Stick control: the radio's sticks as the menu's keys while the
// aircraft is disarmed, on every receiver: the VRX Pro's button thread
// (app/input.cpp) and the AR9311s' main loop (app/ascent_main.cpp) feed it
// what the flight controller says (system/stick_sample.hpp).
//
// With Betaflight's STICK COMMANDS DISABLE mode on (StickSample::commands_off)
// the throttle may be anywhere, so one that springs to its middle works too;
// without the mode, only at the bottom:
//   both sticks held in their outer bottom corners 1 s
//   (yaw left; right stick down and right)        open the menu, or close it
//   menu open:  right stick up / down             Up / Down
//               right stick left / right          Left / Right
//               yaw right / left                  Enter / Back
//   Up, Down, Left and Right repeat while held.
//
// The sticks go on reaching Betaflight, which has a menu and commands of its
// own on them (its cms.c and rc_controls.c). Those corners are its "save", and
// the way to them can be gyro calibration or PID profile 3: the gesture is
// taken only while its STICK COMMANDS DISABLE mode is on, when it acts on none
// of them, whatever the throttle.
//
// The keys need no such mode, with the throttle at the bottom. Its menu opens with the throttle in the MIDDLE,
// yaw left and pitch up: with the throttle at the bottom nothing opens it. Its
// commands at low throttle take the yaw to one side with the right stick
// thrown too, and each key is one axis alone. One is left, yaw right alone,
// which arms an aircraft that has no arm switch: there the sticks are not
// taken at all (StickSample::arm_switch).
#include "system/stick_sample.hpp"
#include "ui/model.hpp"
#include <cstdint>

namespace kestrel_ui {

class StickKeys {
public:
    enum class What { None, Press, ThrottleUp };
    struct Action {
        What what = What::None;   // ThrottleUp: a stick moved for the menu with the throttle not down, and the mode off
        Key key = Key::Menu;      // Press
        bool repeat = false;
    };

    // enabled: the setting. ui_open: the menu, the gallery or a panel is on
    // screen, so the sticks are its keys. The setting turned off takes effect
    // once that closes: stepping it to OFF with the sticks does not strand
    // whoever is doing it.
    Action update(const StickSample& s, bool enabled, bool ui_open, uint64_t now_ms);

    static constexpr int kLow = 1250, kHigh = 1750;            // thrown past these
    static constexpr int kCentreLo = 1350, kCentreHi = 1650;   // centred between these
    static constexpr int kThrottleDown = 1200;                 // Betaflight's menu needs it above 1250
    static constexpr uint64_t kOpenHoldMs = 1000, kRepeatAfterMs = 500, kRepeatEveryMs = 150;

private:
    enum class Gesture { None, Up, Down, Left, Right, YawLeft, YawRight, Corner };
    // Nothing more until the sticks have been centred.
    void reset() { held_ = Gesture::None; need_centre_ = true; }

    bool on_ = false;
    bool need_centre_ = true;
    bool ui_at_rest_ = false;   // ui_open when the sticks were last centred
    bool hinted_ = false;   // ThrottleUp said since the sticks were last centred
    Gesture held_ = Gesture::None;
    uint64_t since_ms_ = 0, repeat_ms_ = 0;
};

inline constexpr const char* kStickThrottleHint = "Sticks: throttle all the way down, or Betaflight's STICK COMMANDS DISABLE mode on.";

}  // namespace kestrel_ui
