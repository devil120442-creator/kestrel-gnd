#pragma once
// The menu's VIDEO, RADIO, HUD, DISPLAY, DVR, ALERTS and SYSTEM tabs, once for every receiver: their rows in
// order, their names, help and choices, and what each choice sets in the UI's
// preferences. A receiver says what it can offer (VideoCaps, RadioCaps,
// HudCaps, DisplayCaps, DvrCaps, SystemCaps); the rows it makes itself (the air unit's
// and the radio's controls, the trick score and library, the screen's own,
// the build and the region's) are listed here only for their place, name
// and help.
#include "ui/model.hpp"
#include "ui/menu_caps.hpp"
#include <string>
#include <vector>

namespace kestrel_ui {

// DISPLAY > Screen Mode: a new mode is tried and kept only if confirmed (the
// AR9311s: app/ascent_controls; the VRX Pro: begin_screen_mode_confirm).
inline constexpr const char* kScreenModeHelp =
    "Select the HDMI output resolution and refresh rate. Confirm the new picture within 15 seconds or it will revert.";
// DISPLAY > Calibrate Screen on a screen that sends no EDID ID.
inline constexpr const char* kNoScreenIdWarning = "This screen sends no EDID ID, so nothing found could be kept for it.";

// The styles each HUD has.
std::vector<HudStyleChoice> canopy_styles();         // OFF, CANOPY
std::vector<HudStyleChoice> vector_styles();         // OFF, VECTOR
std::vector<HudStyleChoice> canopy_arena_styles();   // OFF, CANOPY, ARENA, ARENA FULL (every canopy receiver)

// The tab's rows for these preferences. Each row of ours has its choices and
// value; an external one (trick_mode, trick_library) only its place.
std::vector<MenuRow> hud_rows(const UiPreferences& p, const HudCaps& caps);
// The choice a row of ours is on (-1: not ours).
int hud_choice(const UiPreferences& p, const std::string& id, const HudCaps& caps);
// Puts a row of ours on a choice (false: not ours, or no such choice).
bool set_hud_choice(UiPreferences& p, const std::string& id, int choice, const HudCaps& caps);

// The DISPLAY tab's rows: Theme, UI Scaling, HUD Height and HUD Inset are
// ours (the UI's preferences); Background Video, Picture Size, No Signal, Screen
// Mode, Refresh Sync, Sync Margin and Frame Mode are the screen's, made by the
// receiver (external). ADVANCED is a heading.
std::vector<MenuRow> display_rows(const UiPreferences& p, const DisplayCaps& caps);
int display_choice(const UiPreferences& p, const std::string& id);
// The ALERTS tab's rows, all ours, each where this receiver has it, under
// headings for the side each is about:
//  AIR UNIT     Battery: the flight controller's low-battery warning, BEEP,
//               and SCREEN on a canopy (hud_warnings)
//  GROUND UNIT  Battery: its own supply (receiver_battery), BEEP and SCREEN
//               (the supply in amber and red, supply_warning), then its pack:
//               Battery Type, Battery Cells, Voltage Offset
//  OTHER        Link, the edge warning (link_edge_warning); Recording, BEEP
//               and SCREEN (REC on the HUD, rec_indicator); with a beeper,
//               Key Press, Pairing Tones and Startup Tone (startup_beep),
//               OFF or BEEP
// A row that can warn both ways reads OFF, BEEP, SCREEN or BOTH; one way
// only, OFF or that way.
std::vector<MenuRow> alerts_rows(const UiPreferences& p, const HudCaps& caps, bool beeper);
int alerts_choice(const UiPreferences& p, const std::string& id, const HudCaps& caps, bool beeper);
bool set_alerts_choice(UiPreferences& p, const std::string& id, int choice, const HudCaps& caps, bool beeper);
bool set_display_choice(UiPreferences& p, const std::string& id, int choice);

// The SYSTEM tab's rows, for the zone the menu shows (-1: none chosen): WiFi
// AP, RC Stick control (ours too), Debug (the card's logs where HudCaps::card_logs, and the receiver's
// figures top left where HudCaps::fps_counter: one toggle), then WHERE YOU FLY (a
// heading) with Amateur Licence, Area, Country, and Timezone where the country
// has more than one zone (region_timezone_listed), then INFO (a heading) with
// what can only be read: Build, Version, Decoder. Debug is
// ours (hud_choice); the rest external: the receiver gives the values, the
// region's from region_choices (ui/region_controls.hpp).
std::vector<MenuRow> system_rows(int zone, const SystemCaps& caps, const UiPreferences& p = {}, const HudCaps& hud = {});

// VIDEO: Video Mode, [Aspect Ratio, Field of View], Max Bitrate, [Strips, Max Exposure, Anti-Flicker], then
// the camera's: Rotate, [Scene], EV, White Balance, Saturation, Contrast,
// Sharpness, 3D DNR, Focus Mode. All external; their ids are their names.
std::vector<MenuRow> video_rows(const VideoCaps& caps);

// RADIO: [Receiver]; unlinked Bind, VRX Radio Firmware; linked
// Channel, TX Power Mode, TX Power, [Max MCS], [Max Bandwidth], VRX Radio
// Firmware, [Link Profile], Auto Standby. All external.
std::vector<MenuRow> radio_rows(const RadioCaps& caps);

// DVR: Source, [Recording], Record on Arm, [Audio Record], [Gallery], Folder,
// Space Left, then Format SD Card or Format DVR, [When Signal Lost]. All
// external but Record on Arm (a UI
// preference, rec_on_arm): the recorder gives the values. Source is editable
// only with screen_source.
std::vector<MenuRow> dvr_rows(const DvrCaps& caps, const UiPreferences& p = {});

// The analog receiver's tabs while it is on (AnalogCaps::on), on the air
// unit's blade: VIDEO (tab 0) its picture - Video Standard, Brightness,
// Contrast, Saturation, [Hue], Gamma, Black Level, White Level, Highlights,
// Colour Temperature, Tint, Level Colour Fix, Sharpness, Noise Reduction,
// Colour, Flip, Aspect Ratio, Display, Preset, Save Preset, Load Preset,
// Reset Picture; RADIO (1) its radio - Receiver, Channel, Frequency, Fine Tune,
// [Antenna], [Diversity], [Antennas], Gain, Narrow Filter, Weak Signal
// Assist, Fade Hold; INFO (6) its signal -
// Signal, Antenna Use, Drops, Colour Burst. All external: the receiver makes
// them (the VRX Pro's hud/analog_rows). Ids: analog_rx, analog_channel,
// analog_freq, analog_ant, analog_std, analog_sharp, analog_nr,
// analog_colour, analog_preset_save, analog_preset_load, analog_reset, the
// readings analog_signal,
// analog_ant_use, analog_drops, analog_burst, and each further setting by
// its key in system/gnd/analog_options.hpp ("analog_brightness"...).
std::vector<MenuRow> analog_rows(int tab, const AnalogCaps& caps);
inline bool analog_tab(const AnalogCaps& caps, int tab) { return caps.on && (tab == 0 || tab == 1 || tab == 6); }

} // namespace kestrel_ui
