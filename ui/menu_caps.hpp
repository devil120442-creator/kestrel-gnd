#pragma once
// What each receiver's menu offers, tab by tab (ui/menu_rows.hpp lists the
// rows from these). The Model holds the ones that do not change with the
// link (MenuCaps); VIDEO's and RADIO's follow the air unit and the radio.
#include <vector>

namespace kestrel_ui {

// One of HUD Style's choices: what it reads, the overlay it is (hud_overlay),
// whether it adds the Betaflight battery warnings, and whether it is the
// canopy (which alone has a headline voltage to set).
struct HudStyleChoice {
    const char* label;
    int hud;
    bool canopy;
};

// What a receiver's HUD tab offers.
struct HudCaps {
    std::vector<HudStyleChoice> styles;
    bool betaflight_assets = true;   // the Betaflight OSD's glyphs are installed
    bool receiver_battery = false;   // ALERTS > GROUND UNIT > Battery, its pack and Voltage Offset: its own supply warning
    int supply_mv = 0;               // its supply reading now (0: none), for Voltage Offset's choices
    bool link_edge_warning = false;  // ALERTS > Link (the setting is read either way)
    bool fps_counter = false;
    bool card_logs = false;          // Debug also keeps the logs on the card (base/sd_log.hpp)
    // The analog receiver is on (AnalogCaps::on): HUD Style is its own
    // (analog_hud, the receiver's control) and only the clock is beside it -
    // the rest needs the flight controller's telemetry or the HD radio.
    bool analog = false;
};

// What a receiver's DISPLAY tab offers besides the rows every one has.
struct DisplayCaps {
    bool no_signal = false;      // No Signal: the idle screen or the last picture
    bool refresh_sync = false;   // Refresh Sync: the display controller's frame length can be set
    bool sync_margin = false;    // Sync Margin: with Refresh Sync on
    bool calibrate_screen = false;   // Calibrate Screen: the HDMI screen's timings, asked over it
};

// What a receiver's SYSTEM tab says besides the rows every one has.
struct SystemCaps {
    bool web_region = false;   // the region can also be set from a phone, on the VRX's web page
    bool analog_diag = false;  // ANALOG RECEIVER > Diagnostic Capture (while the analog receiver is on)
};

// What the VIDEO tab lists besides Video Mode, Max Bitrate and the camera's
// rows: each only where both ends can have it.
struct VideoCaps {
    bool strips = false;         // the air unit sends strips and this receiver joins them
    bool max_exposure = false;   // the air unit takes a cap on its exposure while it runs
    bool anti_flicker = false;
    bool scene = true;           // the camera has scenes (not the P1 Air)
    bool aspect = false;         // the camera has a 4:3 picture too
    bool field_of_view = false;  // the air unit says how much of its camera's picture each mode shows
};
// What the RADIO tab lists.
struct RadioCaps {
    bool analog = false;         // an analog receiver is installed (Receiver, HD or ANALOG, first)
    bool linked = false;         // unlinked: Bind and VRX Radio Firmware only
    bool channel = true;         // the radio lets the channel be chosen
    bool power = true;           // ... and the air unit's TX power
    bool max_mcs = false;        // Open8030: the MCS its receive policy may go up to
    bool max_bw = true;
    bool link_profile = false;   // Open8030: which of its radio configs it runs
    bool open8030 = false;       // the radio's firmware is Open8030 (Max Bandwidth's help)
    bool firmware_switch = false;  // VRX Radio Firmware can be switched here
};
// What a receiver's DVR tab offers.
struct DvrCaps {
    bool screen_source = false;  // Source can be the screen (a hardware encoder takes it)
    bool record = false;         // a Recording row (the REC button does the same)
    bool gallery = false;        // a Gallery row, where the gallery is opened from the menu
    bool whole_card = false;     // Format erases the whole SD card, not the recordings partition
    bool on_loss = false;        // When Signal Lost: a screen recording paused while no picture comes
    bool audio_record = false;   // an Audio Record row: this receiver records the air unit's microphone
};
// The analog receiver (the VRX Pro's AnalogAscention), where it is installed.
// While it is on, the air unit's blade holds its tabs: VIDEO its picture,
// RADIO its radio, INFO its signal (analog_rows, ui/menu_rows.hpp).
struct AnalogCaps {
    bool on = false;             // the box is the analog receiver now
    bool hold_antenna = false;   // its radio image can hold one antenna (Antenna)
    bool diversity = false;      // its radio image can switch the antenna per line (Diversity)
    bool fusion = false;         // the pair stream's radio image is installed (Antennas)
    bool hue = true;             // Hue: not on a picture locked as PAL (its phase errors cancel)
};
// The menu one receiver shows: what its tabs offer, and how its rows take a
// change. Each receiver sets it once (the VRX Pro again as its screen's
// rows come and go); the defaults are the AR9311s'.
struct MenuCaps {
    // Styles empty: the HUD's own (Model::hud_style); supply_mv is the
    // reading's, filled in by Model::hud_caps.
    HudCaps hud{{}, true, true, 0, true, true};
    DisplayCaps display;
    DvrCaps dvr{false, true, true, true};
    SystemCaps system;
    // The UI's own rows (HUD, Theme, UI Scaling...) take effect and are saved
    // as they are stepped, as the VRX Pro has always done them; otherwise
    // only when OK applies them.
    bool live_preferences = false;
    int first_tab[2] = {2, 0};   // each blade's section before one is picked
    // VIDEO's and RADIO's lists from these (the receiver keeps them up to
    // date with the link), not from the controls it has (the AR9311s').
    bool own_lists = false;
    bool beeper = false;   // the box has a beeper this run drives: ALERTS' sounds

    VideoCaps video;
    RadioCaps radio;
    AnalogCaps analog;
};

} // namespace kestrel_ui
