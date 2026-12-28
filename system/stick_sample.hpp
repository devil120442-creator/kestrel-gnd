#pragma once
// The radio's sticks as the flight controller last gave them (MSP_RC, asked
// for by the air unit only while disarmed), and what it says that decides
// whether they may work the menu. Filled by MspOsd::sticks(), read by
// ui/stick_keys.hpp.
struct StickSample {
    bool fresh = false;        // the sticks and MSP_STATUS both came in the last half second
    bool betaflight = false;   // its firmware: the stick commands kept clear of are Betaflight's
    bool disarmed = false;
    bool fc_menu = true;       // its own OSD menu is open (or it does not say): the sticks are that menu's
    bool arm_switch = false;   // arming is on a switch. Without one, throttle low and yaw right arms.
    bool commands_off = false; // Betaflight's STICK COMMANDS DISABLE mode is on: no menu, no commands of its own
    int roll = 1500, pitch = 1500, yaw = 1500, throttle = 1500;   // microseconds, 1000-2000

    bool usable() const { return fresh && betaflight && disarmed && !fc_menu && arm_switch; }
};
