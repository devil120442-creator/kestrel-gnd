#pragma once
// The UI's settings: what the menu's HUD and DISPLAY tabs keep, one key each
// for every receiver (see Setting, base/settings.hpp). The VRX Pro named
// them first, so they keep its names, in its namespace; ui/preferences.cpp
// reads them all into the UI's preferences, and writes them back.

#include "base/settings.hpp"
#include "ui/canopy_slots.hpp"

namespace hud::setting {

// The HUD: OFF, CANOPY, ARENA, ARENA FULL (hud_overlay; -1: not chosen yet,
// then the older hud_detail and hud_style decide it, once).
inline constexpr Setting<int> hud_overlay{"hud_overlay", -1};
inline constexpr Setting<int> hud_detail{"hud_detail", 2};   // older: 0 MINIMAL 1 MEDIUM 2 FULL
inline constexpr Setting<int> hud_style{"hud_style", 1};     // older: 0 LEGACY 1 CANOPY
inline constexpr Setting<int> hud_theme{"hud_theme", 0};
// The Betaflight OSD on or off (-1: not chosen yet, then the older msp_mode).
inline constexpr Setting<int> bf_osd{"bf_osd", -1};
inline constexpr Setting<int> msp_mode{"msp_mode", 1};
inline constexpr Setting<int> volt_mode{"volt_mode", 0};     // 0 per cell, 1 the pack (hud_canopy.cpp)
// HUD > Reactivity, 0 OFF .. 3 EXTREME (it was a bool once: "true"/"false"
// are read as 2 and 0).
inline constexpr Setting<int> hud_reactivity{"hud_reactivity", 2};
inline constexpr Setting<bool> hud_debug{"hud_debug", false};
inline constexpr Setting<bool> link_edge_warning{"link_edge_warning", true};
// The clock: when it shows (clock_show, -1: not chosen yet) and in which
// format (clock_mode); older still, show_clock.
inline constexpr Setting<int> clock_show{"clock_show", -1};
inline constexpr Setting<int> clock_mode{"clock_mode", -1};
inline constexpr Setting<bool> show_clock{"show_clock", true};
// DISPLAY > UI Scale, 0.5 .. 2.0.
inline constexpr Setting<float> ui_scale{"ui_scale", 1.0f};
// DISPLAY > HUD Height and HUD Inset (ui/hud_place.hpp): percent, 0 where
// the HUD always was. Also the fpvOS configurator's (ui/remote_config.hpp).
inline constexpr Setting<int> hud_height{"hud_height", 0};
inline constexpr Setting<int> hud_inset{"hud_inset", 0};

// ALERTS > AIR UNIT > Battery's SCREEN: the canopy's low-battery warning (it was
// HUD Style's CANOPY+WARNINGS, hud_overlay CANOPY with this on).
inline constexpr Setting<bool> hud_warnings{"hud_warnings", false};
// ALERTS > GROUND UNIT > Battery's SCREEN: the receiver's supply in amber and red.
inline constexpr Setting<bool> supply_warning{"supply_warning", true};
// ALERTS > Recording's SCREEN: REC and its time on the HUD while recording.
inline constexpr Setting<bool> rec_indicator{"rec_indicator", true};
// DVR > Record on Arm: REC starts when the aircraft arms, and a recording
// started that way stops 3 s after it disarms (ui/record_on_arm.hpp).
inline constexpr Setting<bool> dvr_on_arm{"dvr_on_arm", false};
// SYSTEM > RC Stick control: the radio's sticks work the menu while disarmed (ui/stick_keys.hpp).
inline constexpr Setting<bool> stick_menu{"stick_menu", false};
inline constexpr Setting<bool> fps_counter{"fps_counter", false};
// ALERTS' sounds on, as ui/beeps.hpp's bits (1 craft battery, 2 key press,
// 4 recording, 8 pairing tones, 16 receiver battery); 29, all but the clicks.
inline constexpr Setting<int> beeps{"beeps", 29};
// ALERTS > Startup Tone: the beep as the receiver comes up. A key of its own,
// not a bit of beeps, so a beeps saved before it existed leaves it on.
inline constexpr Setting<bool> startup_beep{"startup_beep", true};
inline constexpr Setting<int> ui_fps{"ui_fps", 60};
inline constexpr Setting<bool> key_repeat{"key_repeat", true};
// The receiver's own pack, for its low-supply warning: 0 LiPo, 1 Li-ion;
// its cells (0 guessed from the voltage, else 1-6); what to add to its
// supply reading to match a multimeter, mV (-1000 .. 1500, in 50s).
inline constexpr Setting<int> rx_battery{"rx_battery", 0};
inline constexpr Setting<int> rx_battery_cells{"rx_battery_cells", 0};
inline constexpr Setting<int> rx_voltage_offset_mv{"rx_voltage_offset_mv", 0};
// HUD > Trick Score: freestyle tricks read from the air unit's camera IMU, scored on the HUD
// (motion/tricks.hpp); and the best flight's score, kept for the next.
inline constexpr Setting<int> trick_mode{"trick_mode", 1};   // 0 OFF 1 AUTO (armed only) 2 ON (armed or not)
inline constexpr Setting<int> trick_best{"trick_best", 0};
// What each of the canopy's spots shows: canopy_<left|right>_<spot>, a field's
// id or "none" (ui/canopy_slots.hpp), set from the fpvOS configurator.
inline MadeSetting<std::string> canopy_slot(int side, canopy::Slot slot) {
    return {canopy::setting_key(side, slot), canopy::field_id(canopy::default_layout().at(side, slot))};
}
// The trick library's record of each trick (motion::trick_moves()'s ids): times landed, and the most
// turns landed with.
inline MadeSetting<int> trick_landed(const char* id) { return {std::string("trick_landed_") + id, 0}; }
inline MadeSetting<int> trick_turns(const char* id) { return {std::string("trick_turns_") + id, 0}; }

}  // namespace hud::setting
