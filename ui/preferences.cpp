#include "ui/preferences.hpp"
#include "ui/hud_theme.hpp"
#include "ui/settings.hpp"
#include <cmath>
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace kestrel_ui {
namespace {
// SYSTEM > Debug is one row for two saved settings: the logs (debug, with the
// HUD's icon) and the figures (fps_counter, once the FPS Counter row's own). A
// file from before they were one row can hold one on and the other off, and
// the row then read ON with the logs never started. Either on is both on.
void debug_in_step(UiPreferences& p) { p.debug = p.fps_counter = p.debug || p.fps_counter; }
}  // namespace

UiPreferences read_preferences_file(const std::string& path) {
    UiPreferences result;
    if (path.empty()) return result;
    std::ifstream input(path);
    if (!input) {
        if (errno == ENOENT) return result;
        throw std::runtime_error("Cannot read UI preferences: " + path);
    }
    std::string line;
    if (!std::getline(input, line) || line != "KESTREL_UI_SETTINGS=1") throw std::runtime_error("Unrecognized UI preferences file; left untouched");
    int lines = 0;
    while (std::getline(input, line)) {
        if (++lines > 20 || line.size() > 64) throw std::runtime_error("Invalid UI preferences size");
        const auto equal = line.find('=');
        if (equal == std::string::npos) throw std::runtime_error("Invalid UI preference");
        const auto key = line.substr(0, equal), raw = line.substr(equal + 1);
        size_t used = 0; const int value = std::stoi(raw, &used);
        if (used != raw.size()) throw std::runtime_error("Invalid UI preference value");
        if (key == "theme") result.theme = value;
        else if (key == "fps") result.fps = value;
        else if (key == "clock") result.clock = value;
        else if (key == "dynamic") result.dynamic = value;
        else if (key == "ui_scale") result.ui_scale=value;
        else if (key == "bf_osd" && (value==0 || value==1)) result.bf_osd=value!=0;
        else if (key == "debug" && (value==0 || value==1)) result.debug=value!=0;
        else if (key == "link_edge_warning" && (value==0 || value==1)) result.link_edge_warning=value!=0;
        else if (key == "fps_counter" && (value==0 || value==1)) result.fps_counter=value!=0;
        else if (key == "hud" && (value >= 0 && value <= 2)) { result.hud = value != 0 ? 1 : 0; result.hud_warnings = value == 2; }
        else if (key == "per_cell" && (value == 0 || value == 1)) result.per_cell = value != 0;
        else if (key == "repeat" && (value == 0 || value == 1)) result.repeat = value != 0;
        else if (key == "battery") result.battery = value;
        else if (key == "battery_cells") result.battery_cells = value;
        else if (key == "voltage_offset_mv") result.voltage_offset_mv = value;
        else throw std::runtime_error("Unknown UI preference; file left untouched");
    }
    debug_in_step(result);
    Model validate; validate.set_preferences(result);
    return result;
}
namespace {
template <typename T> bool has(Settings& s, const Setting<T>& key) { return !s.text(key).empty(); }
}

UiPreferences load_preferences(Settings& s, const UiPreferences& defaults) {
    using namespace hud::setting;
    UiPreferences p = defaults;
    if (has(s, hud_theme)) {
        const int t = s.get(hud_theme);
        if (t >= 0 && t < hud_theme_count()) p.theme = t;
    }
    // HUD Style, as the VRX Pro reads it (hud/osd.cpp): hud_overlay, or the
    // older hud_detail and hud_style when it is not set. ARENA (2, 3) is the
    // VRX Pro's own; elsewhere it reads as the HUD on.
    int overlay = has(s, hud_overlay) ? s.get(hud_overlay) : -1;
    if ((overlay < 0 || overlay > 3) && (has(s, hud_detail) || has(s, hud_style))) {
        const int detail = s.get(hud_detail), style = s.get(hud_style);
        overlay = detail == 0 ? 0 : style != 0 ? 1 : detail == 2 ? 3 : 2;
    }
    if (overlay >= 0 && overlay <= 3) p.hud = overlay;
    if (has(s, hud_warnings)) p.hud_warnings = s.get(hud_warnings);
    if (has(s, supply_warning)) p.supply_warning = s.get(supply_warning);
    if (has(s, rec_indicator)) p.rec_indicator = s.get(rec_indicator);
    if (has(s, dvr_on_arm)) p.rec_on_arm = s.get(dvr_on_arm);
    if (has(s, stick_menu)) p.stick_menu = s.get(stick_menu);
    int bf = has(s, bf_osd) ? s.get(bf_osd) : -1;
    if (bf < 0 && has(s, msp_mode)) bf = s.get(msp_mode) != 0;
    if (bf >= 0) p.bf_osd = bf != 0;
    if (has(s, volt_mode)) {
        const int v = s.get(volt_mode);
        if (v == 0 || v == 1) p.per_cell = v == 0;   // 0 per cell, 1 the pack
    }
    // The clock: when (clock_show: 0 off, 1 idle only, 2 always) and how
    // (clock_mode: 1 12H, 2 24H), with the VRX Pro's reading of the older
    // keys; the menu's one row is OFF, IDLE 12H, IDLE 24H, ON 12H, ON 24H.
    if (has(s, clock_show) || has(s, clock_mode) || has(s, show_clock)) {
        int mode = s.get(clock_mode);
        if (mode < 0) mode = s.get(show_clock) ? 2 : 0;
        int show = s.get(clock_show);
        if (show < 0) show = mode == 0 ? 0 : 1;
        if (show > 2) show = 1;
        if (mode != 1) mode = 2;
        p.clock = show == 0 ? 0 : (show == 2 ? 2 : 0) + mode;
    }
    if (has(s, hud_reactivity)) {
        const std::string text = s.text(hud_reactivity);
        const int v = text == "true" ? 2 : text == "false" ? 0 : s.get(hud_reactivity);
        if (v >= 0 && v <= 3) p.dynamic = v;
    }
    if (has(s, hud_debug)) p.debug = s.get(hud_debug);
    if (has(s, link_edge_warning)) p.link_edge_warning = s.get(link_edge_warning);
    if (has(s, ui_scale)) {
        const float v = s.get(ui_scale);
        if (std::isfinite(v)) p.ui_scale = std::clamp(int(std::lround(v * 10)), 5, 20);
    }
    if (has(s, hud_height)) { const int v = s.get(hud_height); if (hud_place::valid_height(v)) p.hud_height = v; }
    if (has(s, hud_inset)) { const int v = s.get(hud_inset); if (hud_place::valid_inset(v)) p.hud_inset = v; }
    if (has(s, fps_counter)) p.fps_counter = s.get(fps_counter);
    static_assert(beeps.def == kBeepDefault, "ALERTS' sounds by default, in the settings as in the model");
    if (has(s, beeps)) { const int v = s.get(beeps); if (v >= 0 && v <= kBeepAll) p.beeps = v; }
    if (has(s, startup_beep)) p.startup_beep = s.get(startup_beep);
    if (has(s, ui_fps)) { const int v = s.get(ui_fps); if (v >= 1 && v <= 60) p.fps = v; }
    if (has(s, key_repeat)) p.repeat = s.get(key_repeat);
    if (has(s, rx_battery)) { const int v = s.get(rx_battery); if (v == 0 || v == 1) p.battery = v; }
    if (has(s, rx_battery_cells)) { const int v = s.get(rx_battery_cells); if (v >= 0 && v <= 6) p.battery_cells = v; }
    if (has(s, rx_voltage_offset_mv)) {
        const int v = s.get(rx_voltage_offset_mv);
        if (v >= -1000 && v <= 1500 && v % 50 == 0) p.voltage_offset_mv = v;
    }
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < canopy::kSlots; ++i) {
            const auto slot = canopy::Slot(i);
            const auto key = canopy_slot(side, slot);
            if (s.text(key).empty()) continue;
            bool ok = false;
            const auto field = canopy::field_from_id(s.get(key), canopy::slot_kind(slot), &ok);
            if (ok) p.canopy_layout.at(side, slot) = field;   // else the receiver's own
        }
    debug_in_step(p);
    Model validate; validate.set_preferences(p);
    return p;
}

void store_preferences(Settings& s, const UiPreferences& p, const UiPreferences& d) {
    using namespace hud::setting;
    Model validate; validate.set_preferences(p);
    // A key is written once it is in the file or the value is not this
    // receiver's default (which load_preferences gives for a missing key), so
    // one receiver's rows leave no keys of the other's in its file.
    auto put = [&s](const auto& key, const auto& value, bool differs) {
        if (differs || !s.text(key).empty()) s.set(key, value);
    };
    put(hud_theme, p.theme, p.theme != d.theme);
    // An older key the load falls back to counts as in the file: without the
    // new key written over it, a choice back to the default would not stick.
    put(hud_overlay, p.hud, p.hud != d.hud || has(s, hud_detail) || has(s, hud_style));
    put(hud_warnings, p.hud_warnings, p.hud_warnings != d.hud_warnings);
    put(supply_warning, p.supply_warning, p.supply_warning != d.supply_warning);
    put(rec_indicator, p.rec_indicator, p.rec_indicator != d.rec_indicator);
    put(dvr_on_arm, p.rec_on_arm, p.rec_on_arm != d.rec_on_arm);
    put(stick_menu, p.stick_menu, p.stick_menu != d.stick_menu);
    put(bf_osd, p.bf_osd ? 1 : 0, p.bf_osd != d.bf_osd || has(s, msp_mode));
    put(volt_mode, p.per_cell ? 0 : 1, p.per_cell != d.per_cell);
    const bool clock = p.clock != d.clock || has(s, clock_show) || has(s, clock_mode) || has(s, show_clock);
    if (clock && p.clock == 0) s.set(clock_show, 0);
    else if (clock) {
        s.set(clock_show, p.clock <= 2 ? 1 : 2);
        s.set(clock_mode, p.clock % 2 ? 1 : 2);
    }
    put(hud_reactivity, p.dynamic, p.dynamic != d.dynamic);
    put(hud_debug, p.debug, p.debug != d.debug);
    put(link_edge_warning, p.link_edge_warning, p.link_edge_warning != d.link_edge_warning);
    put(ui_scale, p.ui_scale / 10.0f, p.ui_scale != d.ui_scale);
    put(hud_height, p.hud_height, p.hud_height != d.hud_height);
    put(hud_inset, p.hud_inset, p.hud_inset != d.hud_inset);
    put(fps_counter, p.fps_counter, p.fps_counter != d.fps_counter);
    put(beeps, p.beeps, p.beeps != d.beeps);
    put(startup_beep, p.startup_beep, p.startup_beep != d.startup_beep);
    put(ui_fps, p.fps, p.fps != d.fps);
    put(key_repeat, p.repeat, p.repeat != d.repeat);
    put(rx_battery, p.battery, p.battery != d.battery);
    put(rx_battery_cells, p.battery_cells, p.battery_cells != d.battery_cells);
    put(rx_voltage_offset_mv, p.voltage_offset_mv, p.voltage_offset_mv != d.voltage_offset_mv);
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < canopy::kSlots; ++i) {
            const auto slot = canopy::Slot(i);
            const auto field = p.canopy_layout.at(side, slot);
            put(canopy_slot(side, slot), std::string(canopy::field_id(field)), field != d.canopy_layout.at(side, slot));
        }
}

bool migrate_preferences_file(const std::string& path, Settings& s, const std::string& settings_path) {
    if (path.empty() || access(path.c_str(), F_OK) != 0) return false;
    const UiPreferences p = read_preferences_file(path);
    store_preferences(s, p);
    s.flush();
    // Set aside only what the settings file is known to hold now.
    Settings written; written.load(settings_path);
    if (!(load_preferences(written) == p)) throw std::runtime_error("The UI preferences did not reach " + settings_path);
    if (rename(path.c_str(), (path + ".migrated").c_str()))
        throw std::runtime_error("Cannot set the old UI preferences aside: " + std::string(std::strerror(errno)));
    return true;
}
} // namespace kestrel_ui
