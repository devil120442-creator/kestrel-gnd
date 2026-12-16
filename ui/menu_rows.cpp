#include "ui/menu_rows.hpp"
#include "ui/hud_theme.hpp"
#include "ui/region_controls.hpp"
#include "system/gnd/analog_options.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace kestrel_ui {
namespace {
MenuRow choice(const char* id, const char* name, int at, std::vector<std::string> options, std::string help) {
    MenuRow row;
    row.id = id; row.name = name; row.help = std::move(help);
    row.value = at >= 0 && at < int(options.size()) ? options[size_t(at)] : "--";
    row.options = std::move(options);
    row.editable = row.options.size() > 1;
    return row;
}
MenuRow external(const char* id, const char* name, const char* help) {
    MenuRow row;
    row.id = id; row.name = name; row.help = help; row.external = true;
    return row;
}
const char* const kOffOn[] = {"OFF", "ON"};
std::vector<std::string> off_on() { return {kOffOn[0], kOffOn[1]}; }

// Voltage Offset: -1.00 V .. +1.50 V in 50 mV, each with the reading it gives
// when there is one.
std::vector<std::string> offsets(int supply_mv) {
    std::vector<std::string> out;
    out.reserve(51);
    for (int mv = -1000; mv <= 1500; mv += 50) {
        char buf[32];
        const char sign = mv < 0 ? '-' : mv > 0 ? '+' : ' ';
        const int a = mv < 0 ? -mv : mv;
        if (supply_mv > 0) {
            const float shown = std::max(0, supply_mv + mv) / 1000.0f;
            if (mv) std::snprintf(buf, sizeof(buf), "%c%d.%02d (%.2fV)", sign, a / 1000, (a % 1000) / 10, shown);
            else std::snprintf(buf, sizeof(buf), "0.00 (%.2fV)", shown);
        } else {
            if (mv) std::snprintf(buf, sizeof(buf), "%c%d.%02dV", sign, a / 1000, (a % 1000) / 10);
            else std::snprintf(buf, sizeof(buf), "0.00V");
        }
        out.emplace_back(buf);
    }
    return out;
}

int style_at(const UiPreferences& p, const HudCaps& caps) {
    const auto& s = caps.styles;
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i].hud == p.hud) return int(i);
    // An overlay this receiver has not (ARENA where there is none): the HUD on.
    for (size_t i = 0; i < s.size(); ++i)
        if ((s[i].hud != 0) == (p.hud != 0)) return int(i);
    return 0;
}
} // namespace

std::vector<HudStyleChoice> canopy_styles() { return {{"OFF", 0, false}, {"CANOPY", 1, true}}; }
std::vector<HudStyleChoice> vector_styles() { return {{"OFF", 0, false}, {"VECTOR", 1, false}}; }
std::vector<HudStyleChoice> canopy_arena_styles() {
    return {{"OFF", 0, false}, {"CANOPY", 1, true}, {"ARENA", 2, false}, {"ARENA FULL", 3, false}};
}

int hud_choice(const UiPreferences& p, const std::string& id, const HudCaps& caps) {
    if (id == "hud") return style_at(p, caps);
    if (id == "bf_osd") return p.bf_osd;
    if (id == "per_cell") return p.per_cell ? 0 : 1;
    if (id == "clock") return p.clock;
    if (id == "dynamic") return p.dynamic;
    if (id == "debug") return p.debug || p.fps_counter;   // one toggle: either on reads ON
    if (id == "fps_counter") return p.fps_counter;
    if (id == "rec_on_arm") return p.rec_on_arm;
    if (id == "stick_menu") return p.stick_menu;
    return -1;
}

bool set_hud_choice(UiPreferences& p, const std::string& id, int v, const HudCaps& caps) {
    auto in = [&](int n) { return v >= 0 && v < n; };
    if (id == "hud") {
        if (!in(int(caps.styles.size()))) return false;
        p.hud = caps.styles[size_t(v)].hud;
    } else if (id == "bf_osd" && in(2)) p.bf_osd = v;
    else if (id == "per_cell" && in(2)) p.per_cell = v == 0;
    else if (id == "clock" && in(5)) p.clock = v;
    else if (id == "dynamic" && in(4)) p.dynamic = v;
    else if (id == "debug" && in(2)) p.debug = p.fps_counter = v;   // the logs and the figures together
    else if (id == "fps_counter" && in(2)) p.fps_counter = v;
    else if (id == "rec_on_arm" && in(2)) p.rec_on_arm = v;
    else if (id == "stick_menu" && in(2)) p.stick_menu = v;
    else return false;
    return true;
}

std::vector<MenuRow> hud_rows(const UiPreferences& p, const HudCaps& caps) {
    std::vector<MenuRow> rows;
    auto at = [&](const char* id) { return hud_choice(p, id, caps); };
    if (caps.analog) {
        // The analog receiver's HUD: its own style (HD's left as it is) and
        // the clock. The flight's figures are in the picture: Betaflight's
        // OSD, drawn by the camera.
        rows.push_back(external("analog_hud", "HUD Style",
            "ANALOG has its own: CANOPY puts the signal and the channel in panels at the bottom, as HD's; WINGS at "
            "the sides, in the bars beside a 4:3 picture (VIDEO > Aspect Ratio). The flight's figures are in the "
            "picture: Betaflight's OSD, drawn by the camera."));
        rows.push_back(choice("clock", "Clock", at("clock"), {"OFF", "IDLE ONLY 12H", "IDLE ONLY 24H", "ON 12H", "ON 24H"},
            "When the time is shown at the top of the screen, and how it is written."));
        return rows;
    }
    std::vector<std::string> styles;
    for (const auto& s : caps.styles) styles.push_back(s.label);
    const int style = style_at(p, caps);
    // On a canopy: what it reads and where from, said where the style is chosen.
    const bool canopy = style >= 0 && style < int(caps.styles.size()) && caps.styles[size_t(style)].canopy;
    rows.push_back(choice("hud", "HUD Style", style, std::move(styles), canopy
        ? std::string("Battery, flight mode and GPS come from the flight controller (polled over MSP) and the "
                      "HUD's movement from the camera's IMU.\nLink quality is still read off Betaflight's OSD: "
                      "enable that element there.")
        : std::string("Which overlay is drawn over the video.")));
    if (caps.betaflight_assets)
        rows.push_back(choice("bf_osd", "Betaflight OSD", at("bf_osd"), off_on(), "Draw Betaflight's own OSD across the screen."));
    else {
        MenuRow row; row.id = "bf_osd"; row.name = "Betaflight OSD"; row.value = "ASSETS MISSING";
        row.help = "Install the generated Betaflight glyph atlas.";
        rows.push_back(row);
    }
    if (p.hud != 0 && style < int(caps.styles.size()) && caps.styles[size_t(style)].canopy)
        rows.push_back(choice("per_cell", "Canopy Voltage", at("per_cell"), {"PER CELL", "PACK"},
            "The canopy's headline voltage: per cell reads the same on any pack size."));
    rows.push_back(choice("clock", "Clock", at("clock"), {"OFF", "IDLE ONLY 12H", "IDLE ONLY 24H", "ON 12H", "ON 24H"},
        "When the time is shown at the top of the screen, and how it is written."));
    rows.push_back(choice("dynamic", "Dynamic HUD", at("dynamic"), {"OFF", "SMALL", "MEDIUM", "EXTREME"},
        "Move the panels horizontally and vertically with the aircraft's camera IMU or flight-controller "
        "attitude, while keeping them level."));
    rows.push_back(external("trick_mode", "Trick Score",
        "Flips, rolls, spins and loops, read from the camera's IMU or the flight controller's, scored over the "
        "picture: tricks within 2.5 s of each other make a combo. AUTO scores only while armed; ON scores "
        "disarmed too, for the bench."));
    rows.push_back(external("trick_library", "Trick Library",
        "Every trick the score reads: a quad flying it, how it is flown, its points, and how often you have "
        "landed it."));
    return rows;
}

int display_choice(const UiPreferences& p, const std::string& id) {
    if (id == "theme") return p.theme;
    if (id == "ui_scale") return p.ui_scale - 5;
    if (id == "hud_height") return (p.hud_height - hud_place::kHeightMin) / hud_place::kStep;
    if (id == "hud_inset") return (p.hud_inset - hud_place::kInsetMin) / hud_place::kStep;
    return -1;
}

bool set_display_choice(UiPreferences& p, const std::string& id, int v) {
    if (id == "theme" && v >= 0 && v < hud_theme_count()) p.theme = v;
    else if (id == "ui_scale" && v >= 0 && v <= 15) p.ui_scale = v + 5;
    else if (id == "hud_height" && v >= 0 && hud_place::valid_height(hud_place::kHeightMin + v * hud_place::kStep))
        p.hud_height = hud_place::kHeightMin + v * hud_place::kStep;
    else if (id == "hud_inset" && v >= 0 && hud_place::valid_inset(hud_place::kInsetMin + v * hud_place::kStep))
        p.hud_inset = hud_place::kInsetMin + v * hud_place::kStep;
    else return false;
    return true;
}

namespace {
// ALERTS: a warning that can sound, show, or both. Its choices are the ways
// this receiver has (OFF first), each as (beep, screen).
struct Ways { bool beep, screen; };
std::vector<Ways> ways(bool can_beep, bool can_show) {
    std::vector<Ways> w{{false, false}};
    if (can_beep) w.push_back({true, false});
    if (can_show) w.push_back({false, true});
    if (can_beep && can_show) w.push_back({true, true});
    return w;
}
std::vector<std::string> way_names(const std::vector<Ways>& w) {
    std::vector<std::string> out;
    for (const Ways& x : w) out.push_back(!x.beep && !x.screen ? "OFF" : x.beep && x.screen ? "BOTH" : x.beep ? "BEEP" : "SCREEN");
    return out;
}
int way_at(const std::vector<Ways>& w, bool beep, bool screen) {
    for (size_t i = 0; i < w.size(); ++i) if (w[i].beep == beep && w[i].screen == screen) return int(i);
    // A way this receiver has not (a sound with no beeper): what it has of it.
    for (size_t i = 0; i < w.size(); ++i) if ((w[i].beep && beep) || (w[i].screen && screen)) return int(i);
    return 0;
}
bool any_canopy(const HudCaps& caps) {
    for (const auto& s : caps.styles) if (s.canopy) return true;
    return false;
}
std::vector<Ways> craft_ways(const HudCaps& caps, bool beeper) { return ways(beeper, any_canopy(caps)); }
std::vector<Ways> receiver_ways(bool beeper) { return ways(beeper, true); }
std::vector<Ways> recording_ways(bool beeper) { return ways(beeper, true); }
void set_bit(int& bits, int bit, bool on) { bits = on ? bits | bit : bits & ~bit; }

struct BeepRow { const char* id; const char* name; int bit; const char* help; };
// Sounds only (OFF or BEEP), with a beeper.
const BeepRow kBeepRows[] = {
    {"beep_keys", "Key Press", kBeepKeys, "A click for each key pressed, BIND's too."},
    {"beep_link", "Pairing Tones", kBeepPairing, "The pairing window's tones: binding, bound, and failed."},
};
}  // namespace

int alerts_choice(const UiPreferences& p, const std::string& id, const HudCaps& caps, bool beeper) {
    if (id == "alert_craft_battery")
        return way_at(craft_ways(caps, beeper), beep_on(p.beeps, kBeepCraftBattery), p.hud_warnings);
    if (id == "alert_receiver_battery")
        return way_at(receiver_ways(beeper), beep_on(p.beeps, kBeepReceiverBattery), p.supply_warning);
    if (id == "alert_recording")
        return way_at(recording_ways(beeper), beep_on(p.beeps, kBeepRecording), p.rec_indicator);
    if (id == "battery") return p.battery;
    if (id == "battery_cells") return p.battery_cells;
    if (id == "voltage_offset") return (p.voltage_offset_mv + 1000) / 50;
    if (id == "link_edge_warning") return p.link_edge_warning;
    if (id == "startup_beep") return p.startup_beep ? 1 : 0;
    for (const BeepRow& r : kBeepRows) if (id == r.id) return beep_on(p.beeps, r.bit) ? 1 : 0;
    return -1;
}

bool set_alerts_choice(UiPreferences& p, const std::string& id, int v, const HudCaps& caps, bool beeper) {
    auto in = [&](int n) { return v >= 0 && v < n; };
    if (id == "alert_craft_battery" || id == "alert_receiver_battery" || id == "alert_recording") {
        const bool craft = id == "alert_craft_battery", rec = id == "alert_recording";
        const auto w = craft ? craft_ways(caps, beeper) : rec ? recording_ways(beeper) : receiver_ways(beeper);
        if (!in(int(w.size()))) return false;
        set_bit(p.beeps, craft ? kBeepCraftBattery : rec ? kBeepRecording : kBeepReceiverBattery, w[size_t(v)].beep);
        (craft ? p.hud_warnings : rec ? p.rec_indicator : p.supply_warning) = w[size_t(v)].screen;
        return true;
    }
    if (id == "battery" && in(2)) p.battery = v;
    else if (id == "battery_cells" && in(7)) p.battery_cells = v;
    else if (id == "voltage_offset" && in(51)) p.voltage_offset_mv = v * 50 - 1000;
    else if (id == "link_edge_warning" && in(2)) p.link_edge_warning = v;
    else if (id == "startup_beep" && in(2)) p.startup_beep = v != 0;
    else {
        for (const BeepRow& r : kBeepRows)
            if (id == r.id && in(2)) { set_bit(p.beeps, r.bit, v != 0); return true; }
        return false;
    }
    return true;
}

std::vector<MenuRow> alerts_rows(const UiPreferences& p, const HudCaps& caps, bool beeper) {
    std::vector<MenuRow> rows;
    auto at = [&](const char* id) { return alerts_choice(p, id, caps, beeper); };
    auto heading = [&](const char* name) {
        MenuRow h; h.id = h.name = name; h.heading = true;
        rows.push_back(h);
    };
    // Each warning under the side it is about: the air unit's (the quad's
    // flight pack, which it runs off), the ground unit's own, and the rest.
    if (const auto w = craft_ways(caps, beeper); w.size() > 1) {
        heading("AIR UNIT");
        rows.push_back(choice("alert_craft_battery", "Battery", at("alert_craft_battery"), way_names(w),
            "When the quad's flight pack runs low, and again when critical, as its flight controller says: set in "
            "Betaflight (its warning cell voltages), read from its OSD's battery warning or over MSP. BEEP sounds the alarm; "
            "SCREEN turns the canopy's voltage and CELL track amber, then red and blinking, with LOW BATT or "
            "LAND NOW."));
    }
    if (caps.receiver_battery) {
        heading("GROUND UNIT");
        rows.push_back(choice("alert_receiver_battery", "Battery", at("alert_receiver_battery"),
            way_names(receiver_ways(beeper)),
            "When this receiver's own pack runs low (amber) and critical (red), as judged from Battery Type and "
            "Battery Cells below. BEEP sounds the alarm; SCREEN colours its supply on the HUD."));
        rows.push_back(choice("battery", "Battery Type", at("battery"), {"LIPO", "LI-ION"},
            "This ground unit's own pack, for its low-battery warning: LiPo amber at 3.5 V a cell, red at 3.3 V; "
            "Li-ion amber at 3.3 V, red at 3.1 V."));
        rows.push_back(choice("battery_cells", "Battery Cells", at("battery_cells"), {"AUTO", "1S", "2S", "3S", "4S", "5S", "6S"},
            "Cells in this ground unit's pack. AUTO guesses from the voltage, which a low Li-ion pack can fool "
            "(a flat 4S reads as a healthy 3S): set it for Li-ion."));
        std::string help = "Offset added to the receiver's supply voltage reading to match a multimeter.";
        if (caps.supply_mv > 0) {
            char h[80];
            std::snprintf(h, sizeof(h), "Supply calibration offset (raw %.2fV -> %.2fV).", caps.supply_mv / 1000.0f,
                          std::max(0, caps.supply_mv + p.voltage_offset_mv) / 1000.0f);
            help = h;
        }
        rows.push_back(choice("voltage_offset", "Voltage Offset", at("voltage_offset"), offsets(caps.supply_mv), help));
    }
    heading("OTHER");
    if (caps.link_edge_warning)
        rows.push_back(choice("link_edge_warning", "Link", at("link_edge_warning"), {"OFF", "SCREEN"},
            "The screen's edge amber for a weak link, red for a very weak link or stalled video."));
    rows.push_back(choice("alert_recording", "Recording", at("alert_recording"), way_names(recording_ways(beeper)),
        "BEEP: one beep when a recording starts, two when it ends, three when one would not start. SCREEN: REC "
        "on the HUD's left panel while recording. Its dot is hollow when the air unit's video is saved as it "
        "comes, whole when it is encoded here."));
    if (beeper) {
        for (const BeepRow& r : kBeepRows) rows.push_back(choice(r.id, r.name, at(r.id), {"OFF", "BEEP"}, r.help));
        rows.push_back(choice("startup_beep", "Startup Tone", at("startup_beep"), {"OFF", "BEEP"},
            "A short chirp as the receiver comes up, ready to link."));
    }
    return rows;
}

std::vector<MenuRow> display_rows(const UiPreferences& p, const DisplayCaps& caps) {
    std::vector<MenuRow> rows;
    std::vector<std::string> themes, scales;
    for (int i = 0; i < hud_theme_count(); ++i) themes.push_back(hud_theme_at(i).name);
    for (int i = 5; i <= 20; ++i) scales.push_back(std::to_string(i / 10) + "." + std::to_string(i % 10) + "x");
    rows.push_back(choice("theme", "Theme", display_choice(p, "theme"), std::move(themes), "Which hues carry which meaning."));
    rows.push_back(external("bg_video", "Background Video", "Play the idle scene when nothing is linked."));
    rows.push_back(external("picture_size", "Picture Size", "Shrink the whole picture if your optics clip the edges."));
    rows.push_back(choice("ui_scale", "UI Scaling", display_choice(p, "ui_scale"), std::move(scales),
        "Size of the HUD's type and the menu's contents. The panels stay put."));
    std::vector<std::string> heights, insets;
    for (int v = hud_place::kHeightMin; v <= hud_place::kHeightMax; v += hud_place::kStep)
        heights.push_back(v == 0 ? "0%" : (v > 0 ? "UP " : "DOWN ") + std::to_string(std::abs(v)) + "%");
    for (int v = hud_place::kInsetMin; v <= hud_place::kInsetMax; v += hud_place::kStep)
        insets.push_back(v == 0 ? "OFF" : std::to_string(v) + "%");
    rows.push_back(choice("hud_height", "HUD Height", display_choice(p, "hud_height"), std::move(heights),
        "Move the HUD up or down the screen, in steps of 2% of its height. What is at the top stays on the screen."));
    rows.push_back(choice("hud_inset", "HUD Inset", display_choice(p, "hud_inset"), std::move(insets),
        "Bring the HUD in from the screen's edges, towards the centre, for optics that cut the edges off. "
        "Nothing changes size: Picture Size shrinks the whole picture instead."));
    if (caps.no_signal) rows.push_back(external("no_signal", "No Signal", "What the screen shows when the video stops."));
    MenuRow advanced; advanced.id = advanced.name = "ADVANCED"; advanced.heading = true;
    rows.push_back(advanced);
    // Runs over the picture (hud/osd_calibrate.cpp); Screen Mode Auto and Refresh
    // Sync then use what it confirmed.
    if (caps.calibrate_screen)
        rows.push_back(external("calibrate_screen", "Calibrate Screen",
            "Finds the refresh rates this screen shows, so the video can be in step with the camera."));
    rows.push_back(external("screen_mode", "Screen Mode", "The screen's resolution and refresh rate."));
    if (caps.refresh_sync) rows.push_back(external("refresh_sync", "Refresh Sync", "The screen's refresh timed to the camera's pictures."));
    if (caps.refresh_sync && caps.sync_margin)
        rows.push_back(external("sync_margin", "Sync Margin", "Refresh Sync's refresh this much later."));
    rows.push_back(external("frame_mode", "Frame Mode", "How pictures go from the radio to the screen."));
    return rows;
}

std::vector<MenuRow> system_rows(int zone, const SystemCaps& caps, const UiPreferences& p, const HudCaps& hud) {
    std::vector<MenuRow> rows;
    auto heading = [&](const char* name) { MenuRow h; h.id = h.name = name; h.heading = true; rows.push_back(h); };
    auto at = [&](const char* id) { return hud_choice(p, id, hud); };
    rows.push_back(external("wifi", "WiFi AP", "The VRX's own WiFi access point, for the phone view."));
    rows.push_back(choice("stick_menu", "RC Stick control", at("stick_menu"), off_on(),
        "Your radio's sticks work this menu while disarmed. Turn on Betaflight's STICK COMMANDS DISABLE mode, then hold "
        "both sticks in their outer bottom corners for 1 s to open or close it; right stick moves, yaw right is OK, yaw "
        "left is Back. Without the mode: no opening, and the throttle all the way down. Needs an arm switch and an fpvOS air unit."));
    // One toggle for both: the logs on the card (where it keeps them) and
    // what the receiver is spending, top left (ui/resources.hpp).
    if (hud.card_logs || hud.fps_counter) {
        std::string help;
        if (hud.card_logs)
            help = "Keep logs on the card beside the recordings: this receiver's, the radio's frame by frame, "
                   "and the air unit's flight logs.";
        if (hud.fps_counter)
            help += std::string(help.empty() ? "Show" : " Also show") +
                " what this receiver is spending in the top left corner, menu open or not, each second: the "
                "screen's frame rate and its slowest frame, each CPU core, memory in use, "
                "and where it counts them, pictures decoded and dropped and, while recording, pictures recorded. "
                "Each core and memory turn amber from 75% and red from 90%.";
        rows.push_back(choice("debug", "Debug", at("debug"), off_on(), help));
    }
    heading("WHERE YOU FLY");
    rows.push_back(external("licence", "Amateur Licence",
        "Whether you hold an amateur radio licence. With it, the amateur band of your country's ITU region "
        "reads OK on the channel page; your licence sets the power."));
    MenuRow area = external("area", "Area",
        "Where you fly, starting with the part of the world. Sets the clock and which channels the channel "
        "page allows.");
    if (caps.web_region) area.help += " Or set it from a phone, on the VRX's web page.";
    rows.push_back(area);
    rows.push_back(external("country", "Country", "The country you fly in: its rules for the radio's channels."));
    if (region_timezone_listed(zone))
        rows.push_back(external("timezone", "Timezone",
            "Which of the country's time zones the clock shows. The channel rules are the country's either way."));
    // What can only be read.
    heading("INFO");
    rows.push_back(external("build", "Build", "When this receiver application was built."));
    rows.push_back(external("version", "Version", "The receiver application version and source revision."));
    rows.push_back(external("decoder", "Decoder", "The hardware video decoder."));
    // ANALOG: what the receiver is, and a tool for AnalogAscention's bug
    // reports, last.
    if (caps.analog_diag) {
        heading("ANALOG RECEIVER");
        rows.push_back(external("analog_version", "Version",
            "The analog receiver's engine, Analog Ascention, and its version."));
        rows.push_back(external("analog_diag", "Diagnostic Capture",
            "Saves 1 s of the raw radio signal and the receiver's state to the recordings folder as one .zip, for "
            "a bug report to Analog Ascention."));
    }
    return rows;
}

std::vector<MenuRow> video_rows(const VideoCaps& caps) {
    std::vector<MenuRow> rows;
    rows.push_back(external("Video Mode", "Video Mode", "The size of the picture the air unit sends, and how many it sends a second. 50 is for a 100 Hz screen, which "
        "shows each picture twice."));
    if (caps.aspect)
        rows.push_back(external("Aspect Ratio", "Aspect Ratio",
            "16:9: the camera's whole width. 4:3: the middle of it at full height, with black bars at the sides: fewer "
            "pixels to send each picture. The camera restarts, about a second without video, and Video Mode "
            "then lists the modes of the shape picked."));
    if (caps.field_of_view)
        rows.push_back(external("Field of View", "Field of View",
            "How much of the camera's view the Video Mode above keeps. 100%: all of it. Less: the middle of it, "
            "so things look closer. The sides 4:3 leaves out are not counted."));
    rows.push_back(external("Max Bitrate", "Max Bitrate",
        "Cap on the video bitrate. AUTO follows the link. A cap below it gives a steadier picture and less time "
        "on the air per frame. fpvOS air units only."));
    if (caps.strips)
        rows.push_back(external("Strips", "Strips",
            "Each picture sent as strips of rows, the top one out of the air unit's encoder sooner: lower latency. "
            "More strips: lower still, but less detail in each and more joins where they meet. OFF: whole pictures."));
    if (caps.max_exposure)
        rows.push_back(external("Max Exposure", "Max Exposure",
            "Longest exposure the camera's auto exposure may use. Shorter: less motion blur and a fresher picture, "
            "the gain making up the light, so more grain when dark. OFF: the camera's own (the P1 Air: 10 ms indoors)."));
    if (caps.anti_flicker)
        rows.push_back(external("Anti-Flicker", "Anti-Flicker",
            "Stops mains lighting from flickering or banding in the picture by holding the camera's exposure at "
            "whole mains half-cycles. Pick your mains frequency (50 Hz: Europe, most of Asia; 60 Hz: the Americas). "
            "Latency: none on the P1 Air and AIO, which only shorten the exposure; the Ascent Lite lengthens a short "
            "one to a half-cycle indoors: up to 4 ms more at 60 Hz, 5 ms at 50 Hz, and more motion blur. No effect "
            "in bright light, or with Max Exposure under 10 ms (50 Hz) or 8 ms (60 Hz)."));
    for (const char* name : {"Rotate", "Scene", "EV", "White Balance", "Saturation", "Contrast", "Sharpness",
                             "3D DNR", "Focus Mode"})
        if (caps.scene || std::string(name) != "Scene")
            rows.push_back(external(name, name, std::string(name) == "Focus Mode"
                ? "ON: the middle of the picture gets more of the bitrate, its sides coded coarser. AUTO: only "
                  "while the link is at its lowest MCS. OFF: never."
                : "Changes the air unit's camera."));
    return rows;
}

namespace {
const char* const kAnalogReceiverHelp =
    "HD: the digital link to an air unit. ANALOG: this VRX's own radio receives analog 5.8 GHz video "
    "(Analog Ascention), shown with this HUD, DISPLAY's settings and the screen recording. OK switches: the radio "
    "restarts on the other, the picture is back in a few seconds; a recording goes on in a new file. The radio's "
    "firmware is not changed (the analog one runs from RAM), and the VRX starts in the receiver it was last set to.";
}  // namespace

std::vector<MenuRow> radio_rows(const RadioCaps& caps) {
    std::vector<MenuRow> rows;
    if (caps.analog) rows.push_back(external("analog_rx", "Receiver", kAnalogReceiverHelp));
    const MenuRow firmware = external("radio_firmware", "VRX Radio Firmware", caps.firmware_switch
        ? "This VRX's own radio firmware: STOCK, or OPEN8030 (open source) when it is installed. The air unit's is "
          "not changed. Enter applies it: the radio restarts, the picture is back in ~10 s."
        : "This VRX's own radio firmware. The air unit's is not changed.");
    if (!caps.linked) {
        // Binding is how an air unit becomes associated in the first place;
        // a firmware that does not link is the time to switch.
        rows.push_back(external("bind", "Bind",
            "Pairs this VRX with an air unit. Put the air unit in its pairing mode first: hold its bind button "
            "until the LED turns red."));
        rows.push_back(firmware);
        return rows;
    }
    if (caps.channel)
        rows.push_back(external("channel", "Channel",
            "Where the link sits, what is on every channel and what your country allows. With SYSTEM > Time Zone "
            "set: AUTO takes the quietest allowed channel when the link connects."));
    if (caps.channel)
        rows.push_back(external("channel_hop", "Channel Hop",
            "ON: the air unit hops by itself on the channels your country allows (SYSTEM > Time Zone). Picking a "
            "channel on RADIO > Channel turns it off."));
    if (caps.power) {
        rows.push_back(external("power_mode", "TX Power Mode",
            "FIXED holds the TX Power level. AUTO lets the link ask the air unit for what it needs, up to that level."));
        rows.push_back(external("power", "TX Power",
            "Radio output. More reaches further and runs hotter. In AUTO, the most it may use: the air unit asks "
            "for no more than this."));
    }
    if (caps.max_mcs)
        rows.push_back(external("max_mcs", "Max MCS", "The highest receive MCS allowed by Open8030."));
    if (caps.max_bw)
        rows.push_back(external("max_bw", "Max Bandwidth", caps.open8030
            ? "How wide the video link may go; below it the link picks its width from the signal. 40 on a strong "
              "link: more bitrate, a shorter radio frame, less range. Narrower reaches further. Enter applies it, "
              "no restart."
            : "How wide the video link may go. 40 widens it on a strong link: more bitrate, a shorter radio frame, "
              "less range. 20 reaches further. Enter applies it: the radio restarts, the picture is back in ~10 s."));
    rows.push_back(firmware);
    if (caps.link_profile)
        rows.push_back(external("link_profile", "Link Profile",
            "LOW LATENCY drops the rate at the first errored frames: steady latency, a softer picture indoors. "
            "QUALITY follows the signal and lets resends repair what is lost: the most picture, latency varies "
            "more. BALANCED, the default: as QUALITY, at most MCS 8 at 40 MHz. Applied at once, no restart."));
    rows.push_back(external("standby", "Auto Standby", "Force the air unit's low-power standby on or off for now."));
    return rows;
}

std::vector<MenuRow> dvr_rows(const DvrCaps& caps, const UiPreferences& p) {
    std::vector<MenuRow> rows;
    // Not a choice where the screen is no source: a reading, nothing to explain.
    MenuRow source = external("dvr_source", "Source", caps.screen_source
        ? "What REC captures: the FPV stream, or the screen."
        : "");
    source.editable = caps.screen_source;
    rows.push_back(source);
    if (caps.record)
        rows.push_back(external("record", "Recording", "Start or stop recording; the REC button does the same."));
    rows.push_back(choice("rec_on_arm", "Record on Arm", p.rec_on_arm ? 1 : 0, off_on(),
        "REC starts when the aircraft arms, and stops 3 s after it disarms (unless it arms again by then). "
        "A recording started or stopped with REC is left as it is."));
    if (caps.audio_record)
        rows.push_back(external("dvr_audio_record", "Audio Record",
            "Record the air unit's microphone with the video. Takes effect at the next recording."));
    if (caps.gallery)
        rows.push_back(external("gallery", "Gallery", "Browse and play recordings."));
    rows.push_back(external("folder", "Folder", "Where recordings are written."));
    rows.push_back(external("space", "Space Left", "Room remaining on the recordings partition."));
    rows.push_back(external("usb_storage", "USB Storage", caps.whole_card
        ? "The SD card as a USB drive on your computer: copy or delete recordings there. Nothing records "
          "while it is on. Eject it on the computer, then turn it off. Off again after a restart."
        : "The recordings partition as a USB drive on your computer: copy or delete recordings there. Nothing "
          "records while it is on. Eject it on the computer, then turn it off. Off again after a restart."));
    rows.push_back(caps.whole_card
        ? external("format_card", "Format SD Card", "Erases the whole SD card and makes it one exFAT partition for recordings. Settings and pairing "
                                                        "are kept. Enter, then Enter again within 5 s.")
        : external("format_card", "Format DVR",
              "Erases the recordings partition and formats it again (exFAT). The system, settings and pairing on "
              "the card are not touched. Enter, then Enter again within 5 s. The VRX restarts when it is done."));
    if (caps.on_loss)
        rows.push_back(external("dvr_on_loss", "When Signal Lost",
            "ANALOG: KEEP records the snow or the idle screen too; PAUSE stops taking it in until the picture is "
            "back, in the same file."));
    return rows;
}

std::vector<MenuRow> analog_rows(int tab, const AnalogCaps& caps) {
    std::vector<MenuRow> rows;
    auto opt = [&](int id) {
        const gnd::AnalogOptInfo& o = gnd::kAnalogOpts[id];
        rows.push_back(external(o.key, o.label, o.help));
    };
    if (tab == 1) {
        rows.push_back(external("analog_rx", "Receiver", kAnalogReceiverHelp));
        rows.push_back(external("analog_channel", "Channel",
            "Every analog channel, 11 bands of 8: OK tunes the one under the cursor. SCAN, above band A, measures "
            "them all and marks where a picture is; LEFT there picks ALL 88 or the COMMON 48."));
        rows.push_back(external("analog_freq", "Frequency",
            "Tunes any frequency, 1 MHz a step, for a VTX that is on none of the standard channels. Hold UP or "
            "DOWN to run."));
        opt(gnd::kOptFineTune);
        if (caps.hold_antenna)
            rows.push_back(external("analog_ant", "Antenna",
                "AUTO: the radio takes the better of its two antennas, picture by picture. A or B keeps to one, to "
                "compare them or to find a broken one."));
        if (caps.diversity) opt(gnd::kOptDiversity);
        if (caps.fusion) opt(gnd::kOptAntennas);
        opt(gnd::kOptGain);
        for (int id : {gnd::kOptNarrow, gnd::kOptWeakAssist, gnd::kOptFadeHold}) opt(id);
    } else if (tab == 0) {
        rows.push_back(external("analog_std", "Video Standard",
            "The camera's TV standard. AUTO detects NTSC or PAL; set it by hand if the picture rolls, or to lock "
            "faster on a weak signal."));
        for (int id : {gnd::kOptBrightness, gnd::kOptContrast, gnd::kOptSaturation}) opt(id);
        // Last of the colour rows, so its going moves only the ones after it.
        if (caps.hue) opt(gnd::kOptHue);
        for (int id : {gnd::kOptGamma, gnd::kOptBlackLevel, gnd::kOptWhiteLevel, gnd::kOptHighlights,
                       gnd::kOptColourTemp, gnd::kOptTint, gnd::kOptLevelFix})
            opt(id);
        rows.push_back(external("analog_sharp", "Sharpness",
            "How much the picture's edges are sharpened, from SOFT to CRISP. Sharper shows more detail, and more "
            "of a weak signal's noise."));
        rows.push_back(external("analog_nr", "Noise Reduction",
            "Smooths the grain of a weak signal, at the cost of a little detail. OFF: every picture exactly as "
            "received."));
        rows.push_back(external("analog_colour", "Colour", "OFF shows black and white, which can look cleaner on a weak signal."));
        for (int id : {gnd::kOptFlip, gnd::kOptAspect, gnd::kOptDisplay}) opt(id);
        opt(gnd::kOptPreset);
        rows.push_back(external("analog_preset_save", "Save Preset",
            "Keeps the picture - Brightness to Level Colour Fix, Sharpness, Noise Reduction and Colour - in the "
            "preset chosen above, in place of what it held."));
        rows.push_back(external("analog_preset_load", "Load Preset",
            "Sets the picture from the preset chosen above. Flip and Aspect Ratio stay as they are."));
        rows.push_back(external("analog_reset", "Reset Picture",
            "Puts every row of this tab back to how it started. The presets keep what they hold."));
    } else if (tab == 6) {
        rows.push_back(external("analog_signal", "Signal", "The signal's carrier to noise, and the radio's gain in use."));
        rows.push_back(external("analog_ant_use", "Antenna Use",
            "How much of the picture each antenna brought, over the last few seconds."));
        rows.push_back(external("analog_drops", "Drops",
            "Since ANALOG started: stream frames the radio sent that never came, the picture's locks lost, and "
            "blocks the box did not keep up with."));
        rows.push_back(external("analog_burst", "Colour Burst",
            "Whether the colour decoder holds the camera's colour burst, and how far the camera's subcarrier is "
            "off its standard."));
    }
    return rows;
}

} // namespace kestrel_ui
