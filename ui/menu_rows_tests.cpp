// The HUD tab every receiver lists (ui/menu_rows.hpp): each receiver's rows in
// order, the VRX Pro's as its own menu had them (plus Link Edge Warning), and
// every choice of every row set and read back.
#include "ui/menu_rows.hpp"
#include "ui/region_controls.hpp"
#include "region/zones.hpp"
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>
using namespace kestrel_ui;
namespace {
void check(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
    std::printf("ok: %s\n", why.c_str());
}
std::string names(const std::vector<MenuRow>& rows) {
    std::string out;
    for (const auto& r : rows) out += (out.empty() ? "" : ", ") + r.name;
    return out;
}
const MenuRow* find(const std::vector<MenuRow>& rows, const std::string& id) {
    for (const auto& r : rows) if (r.id == id) return &r;
    return nullptr;
}
// Every choice of every row of ours: set, then read back as that choice.
void walk(UiPreferences p, const HudCaps& caps, const char* who) {
    for (const auto& row : hud_rows(p, caps)) {
        if (row.external || !row.editable) continue;
        for (int c = 0; c < int(row.options.size()); ++c) {
            UiPreferences q = p;
            check(set_hud_choice(q, row.id, c, caps) && hud_choice(q, row.id, caps) == c,
                  std::string(who) + ": " + row.name + " = " + row.options[size_t(c)]);
            const std::vector<MenuRow> after = hud_rows(q, caps);   // kept: `again` points into it
            const MenuRow* again = find(after, row.id);
            check(again && again->value == row.options[size_t(c)], std::string(who) + ": " + row.name + " reads it back");
        }
        check(!set_hud_choice(p, row.id, int(row.options.size()), caps), std::string(who) + ": " + row.name + " has no choice past its last");
    }
}
}  // namespace

int main() {
    try {
        HudCaps vrx;
        vrx.styles = canopy_arena_styles();
        vrx.link_edge_warning = vrx.receiver_battery = true;
        UiPreferences p;
        p.hud = 1;
        auto rows = hud_rows(p, vrx);
        check(names(rows) == "HUD Style, Betaflight OSD, Canopy Voltage, Clock, Dynamic HUD, Trick Score, Trick Library",
              "The VRX Pro's HUD tab, in its order: " + names(rows));
        check(find(rows, "hud")->options == std::vector<std::string>{"OFF", "CANOPY", "ARENA", "ARENA FULL"},
              "The VRX Pro's styles");
        check(find(rows, "trick_mode")->external && find(rows, "trick_library")->external,
              "The trick rows are the receiver's own");
        p.hud = 2;
        check(!find(hud_rows(p, vrx), "per_cell"), "Canopy Voltage only with the canopy up");
        check(find(hud_rows(p, vrx), "hud")->value == "ARENA", "ARENA reads as ARENA");
        p.hud = 1;
        walk(p, vrx, "VRX Pro");

        HudCaps ar;
        ar.styles = canopy_styles();
        ar.receiver_battery = ar.link_edge_warning = ar.fps_counter = true;
        ar.supply_mv = 12000;
        rows = hud_rows(p, ar);
        check(names(rows) == "HUD Style, Betaflight OSD, Canopy Voltage, Clock, Dynamic HUD, Trick Score, Trick Library",
              "The AR9311s' HUD tab, in its order: " + names(rows));
        check(names(system_rows(-1, SystemCaps{}, p, ar)) == "WiFi AP, RC Stick control, Debug, WHERE YOU FLY, Amateur Licence, "
                                                             "Area, Country, INFO, Build, Version, Decoder",
              "SYSTEM: Debug (no Resources row of its own), the read-only rows under INFO");
        {
            const auto sys = system_rows(-1, SystemCaps{}, p, ar);
            const MenuRow* res = find(sys, "debug");
            check(!find(sys, "fps_counter") && res && res->name == "Debug" && res->help.rfind("Show what", 0) == 0 &&
                      res->help.find("top left") != std::string::npos,
                  "SYSTEM > Debug shows the figures top left (no card logs here: its help says only that)");
            UiPreferences on = p;
            check(set_hud_choice(on, "debug", 1, ar) && on.debug && on.fps_counter && hud_choice(on, "debug", ar) == 1,
                  "SYSTEM > Debug ON sets debug and fps_counter together");
            check(set_hud_choice(on, "debug", 0, ar) && !on.debug && !on.fps_counter, "and OFF clears both");
            UiPreferences old = p; old.fps_counter = true;
            check(hud_choice(old, "debug", ar) == 1 && set_hud_choice(old, "debug", 0, ar) && !old.fps_counter,
                  "Whoever had only the counter on reads ON, and OFF turns it off");
        }
        HudCaps logs; logs.card_logs = true;
        check(names(system_rows(-1, SystemCaps{}, p, logs)).rfind("WiFi AP, RC Stick control, Debug, WHERE YOU FLY", 0) == 0,
              "SYSTEM: Debug where it keeps logs on the card");
        {
            HudCaps both = logs; both.fps_counter = true;
            const auto sys = system_rows(-1, SystemCaps{}, p, both);
            const MenuRow* d = find(sys, "debug");
            check(d && d->help.rfind("Keep logs", 0) == 0 && d->help.find("Also show") != std::string::npos &&
                      names(sys).rfind("WiFi AP, RC Stick control, Debug, WHERE YOU FLY", 0) == 0,
                  "SYSTEM > Debug where there are both: one row, the logs and the figures");
        }
        UiPreferences w = p;
        w.hud_warnings = true;
        check(set_hud_choice(w, "hud", 0, ar) && w.hud == 0 && w.hud_warnings, "HUD Style leaves the craft's warning as it was");
        walk(p, ar, "AR9311");

        HudCaps vec = ar;
        vec.styles = vector_styles();
        check(!find(hud_rows(p, vec), "per_cell") && find(hud_rows(p, vec), "hud")->value == "VECTOR",
              "The vector HUD: no canopy voltage");
        vec.betaflight_assets = false;
        const std::vector<MenuRow> no_glyphs = hud_rows(p, vec);   // kept: `bf` points into it
        const MenuRow* bf = find(no_glyphs, "bf_osd");
        check(bf && !bf->editable && bf->value == "ASSETS MISSING", "Betaflight OSD without its glyphs");

        UiPreferences arena = p;
        arena.hud = 3;
        check(hud_choice(arena, "hud", ar) == 1, "ARENA where there is none: the HUD on");
        // DISPLAY: the VRX Pro's rows as its menu had them, the AR9311s' as theirs.
        DisplayCaps vrx_screen{true, true, true};
        check(names(display_rows(p, vrx_screen)) == "Theme, Background Video, Picture Size, UI Scaling, "
                                                    "HUD Height, HUD Inset, No Signal, ADVANCED, Screen Mode, Refresh Sync, Sync Margin, Frame Mode",
              "The VRX Pro's DISPLAY tab, in its order");
        vrx_screen.sync_margin = false;
        check(!find(display_rows(p, vrx_screen), "sync_margin"), "Sync Margin only with Refresh Sync on");
        const auto screen = display_rows(p, DisplayCaps{});
        check(names(screen) == "Theme, Background Video, Picture Size, UI Scaling, HUD Height, HUD Inset, ADVANCED, "
                               "Screen Mode, Frame Mode",
              "The AR9311s' DISPLAY tab, in its order");
        check(find(screen, "ADVANCED")->heading && find(screen, "screen_mode")->external, "A heading, and the screen's own rows");
        check(find(screen, "ui_scale")->value == "1.0x" && find(screen, "ui_scale")->options.size() == 16, "UI Scaling 0.5x .. 2.0x");
        // HUD Height and HUD Inset (ui/hud_place.hpp): in steps of 2%, none by default.
        check(find(screen, "hud_height")->value == "0%" && find(screen, "hud_height")->options.size() == 21 &&
              find(screen, "hud_height")->options.front() == "DOWN 20%" && find(screen, "hud_height")->options.back() == "UP 20%",
              "HUD Height DOWN 20% .. UP 20%, at 0%");
        check(find(screen, "hud_inset")->value == "OFF" && find(screen, "hud_inset")->options.size() == 11 &&
              find(screen, "hud_inset")->options.back() == "20%", "HUD Inset OFF .. 20%, OFF");
        {
            UiPreferences q = p;
            check(set_display_choice(q, "hud_height", 13) && q.hud_height == 6, "HUD Height's 14th choice: up 6%");
            check(set_display_choice(q, "hud_inset", 5) && q.hud_inset == 10, "HUD Inset's 6th choice: 10%");
            check(!set_display_choice(q, "hud_height", -1) && q.hud_height == 6, "HUD Height has no choice before its first");
        }
        for (const char* id : {"theme", "ui_scale", "hud_height", "hud_inset"}) {
            const MenuRow* row = find(screen, id);
            for (int c = 0; c < int(row->options.size()); ++c) {
                UiPreferences q = p;
                check(set_display_choice(q, id, c) && find(display_rows(q, DisplayCaps{}), id)->value == row->options[size_t(c)],
                      row->name + " = " + row->options[size_t(c)]);
            }
            check(!set_display_choice(p, id, int(row->options.size())), row->name + " has no choice past its last");
        }
        // ALERTS: each warning where the receiver has it, BEEP only with a beeper.
        {
            UiPreferences b;
            auto all = alerts_rows(b, ar, true);
            check(names(all) == "AIR UNIT, Battery, GROUND UNIT, Battery, Battery Type, Battery Cells, Voltage Offset, "
                                "OTHER, Link, Recording, Key Press, Pairing Tones, Startup Tone",
                  "ALERTS with a beeper, in its order: " + names(all));
            check(find(all, "voltage_offset")->value == "0.00 (12.00V)", "Voltage Offset shows the reading it gives");
            check(find(all, "alert_craft_battery")->options == std::vector<std::string>{"OFF", "BEEP", "SCREEN", "BOTH"} &&
                  find(all, "alert_craft_battery")->value == "BEEP", "Craft Battery by default: the alarm, no blink");
            check(find(all, "alert_receiver_battery")->value == "BOTH", "Receiver Battery by default: the alarm and its colour");
            check(find(all, "link_edge_warning")->value == "SCREEN" && find(all, "AIR UNIT")->heading && find(all, "GROUND UNIT")->heading && find(all, "OTHER")->heading, "Link on, three headings");
            check(find(all, "beep_keys")->value == "OFF" && find(all, "alert_recording")->value == "BOTH" &&
                  find(all, "beep_link")->value == "BEEP" && find(all, "startup_beep")->value == "BEEP",
                  "The clicks off by default, the rest on (the start-up tone too)");
            check(set_alerts_choice(b, "startup_beep", 0, ar, true) && !b.startup_beep && b.beeps == UiPreferences{}.beeps,
                  "Startup Tone OFF: its own preference, no beeps bit");
            b.startup_beep = true;
            check(find(all, "alert_recording")->options == std::vector<std::string>{"OFF", "BEEP", "SCREEN", "BOTH"} &&
                  find(all, "beep_keys")->options == std::vector<std::string>{"OFF", "BEEP"}, "Recording both ways, the clicks a beep");
            check(set_alerts_choice(b, "alert_recording", 1, ar, true) && !b.rec_indicator && beep_on(b.beeps, kBeepRecording),
                  "Recording BEEP: no REC on the HUD");
            b.rec_indicator = true;
            check(set_alerts_choice(b, "alert_craft_battery", 3, ar, true) && b.hud_warnings &&
                  beep_on(b.beeps, kBeepCraftBattery), "Craft Battery BOTH: the canopy warns and the alarm sounds");
            check(set_alerts_choice(b, "alert_receiver_battery", 2, ar, true) && b.supply_warning &&
                  !beep_on(b.beeps, kBeepReceiverBattery) && beep_on(b.beeps, kBeepCraftBattery),
                  "Receiver Battery SCREEN: its own bit only");
            check(set_alerts_choice(b, "beep_keys", 1, ar, true) && beep_on(b.beeps, kBeepKeys), "Key Press on");
            check(!set_alerts_choice(b, "beep_link", 2, ar, true) && !set_alerts_choice(b, "theme", 0, ar, true) &&
                  !set_alerts_choice(b, "alert_craft_battery", 4, ar, true), "ALERTS takes only its own choices");
            // No beeper: no BEEP and no sounds; a sound that is on reads as the screen it has.
            UiPreferences q;
            const auto quiet = alerts_rows(q, ar, false);
            check(names(quiet) == "AIR UNIT, Battery, GROUND UNIT, Battery, Battery Type, Battery Cells, Voltage Offset, OTHER, Link, Recording",
                  "ALERTS with no beeper: " + names(quiet));
            check(find(quiet, "alert_craft_battery")->options == std::vector<std::string>{"OFF", "SCREEN"} &&
                  find(quiet, "alert_craft_battery")->value == "OFF", "No beeper: Craft Battery OFF or SCREEN");
            check(find(quiet, "alert_receiver_battery")->value == "SCREEN", "No beeper: Receiver Battery SCREEN");
            check(find(quiet, "alert_recording")->options == std::vector<std::string>{"OFF", "SCREEN"}, "No beeper: Recording OFF or SCREEN");
            // The vector HUD has no canopy to warn on: with no beeper, no Craft Battery at all.
            HudCaps vec_only; vec_only.styles = vector_styles();
            check(!find(alerts_rows(q, vec_only, false), "alert_craft_battery") &&
                  find(alerts_rows(q, vec_only, true), "alert_craft_battery")->options.size() == 2,
                  "The vector HUD: Craft Battery is the alarm only");
            // Every choice of every row, set and read back.
            for (bool beeper : {false, true})
                for (const auto& row : alerts_rows(q, ar, beeper)) {
                    if (row.heading) continue;
                    for (int c = 0; c < int(row.options.size()); ++c) {
                        UiPreferences r = q;
                        check(set_alerts_choice(r, row.id, c, ar, beeper) && alerts_choice(r, row.id, ar, beeper) == c &&
                              find(alerts_rows(r, ar, beeper), row.id)->value == row.options[size_t(c)],
                              "ALERTS: " + row.name + " = " + row.options[size_t(c)]);
                    }
                }
            Model m;
            const auto tabs = m.side_tabs();
            check(tabs.size() == 5 && tabs[3] == 8 && tabs[4] == 5 && std::string(Model::tab_name(8)) == "ALERTS",
                  "ALERTS before SYSTEM, beeper or not");
            // ANALOG: the same tabs with a picture or without, on the blade asked for.
            Model an;
            an.menu.analog.on = true;
            for (bool up : {false, true}) {
                an.backend.vrx.connected = up;
                check(an.side_tabs(1) == std::vector<int>{0, 1, 6} && an.side_tabs(0) == tabs, "ANALOG's tabs stay");
            }
            an.menu.analog.on = false;
            check(an.side_tabs(1).size() == 4, "HD, linked: VIDEO too");
            an.backend.vrx.connected = false;
            check(an.side_tabs(1) == std::vector<int>{1, 7, 6}, "HD, no link: no VIDEO");
            m.tab = 8;
            check(names(m.rows(0)) == "AIR UNIT, Battery, GROUND UNIT, Battery, Battery Type, Battery Cells, Voltage Offset, OTHER, Link, Recording",
                  "The AR9311s' ALERTS tab with no beeper: " + names(m.rows(0)));
            m.menu.beeper = true;
            auto mp = m.preferences();
            check(set_alerts_choice(mp, "alert_receiver_battery", 1, ar, true), "Receiver Battery BEEP");
            m.set_preferences(mp);
            const auto mrows = m.rows(0);
            check(names(mrows).find("OTHER, Link, Recording") != std::string::npos &&
                  find(mrows, "alert_receiver_battery")->value == "BEEP" && !m.supply_warning &&
                  beep_on(m.beeps, kBeepReceiverBattery), "The model keeps ALERTS' choices: " + names(mrows));
        }
        // SYSTEM: the same rows on both, Timezone only where the country has more than one.
        check(names(system_rows(-1, SystemCaps{})) == "WiFi AP, RC Stick control, WHERE YOU FLY, Amateur Licence, Area, Country, "
                                                      "INFO, Build, Version, Decoder",
              "SYSTEM with no area chosen: no Timezone");
        const int toronto = zones::find("America/Toronto");
        check(toronto >= 0 && find(system_rows(toronto, SystemCaps{}), "timezone"), "Canada: Timezone listed");
        int single = -1;
        for (int z = 0; z < zones::zone_count() && single < 0; ++z) if (!region_timezone_listed(z)) single = z;
        check(single >= 0 && !find(system_rows(single, SystemCaps{}), "timezone"), "A country of one zone: no Timezone");
        SystemCaps analog; analog.analog_diag = true;
        check(names(system_rows(-1, analog)).find("Decoder, ANALOG RECEIVER, Version, Diagnostic Capture") != std::string::npos &&
                  find(system_rows(-1, analog), "analog_version")->help.find("Analog Ascention") != std::string::npos,
              "ANALOG: the analog receiver's engine, by name, before Diagnostic Capture");
        SystemCaps web; web.web_region = true;
        check(find(system_rows(-1, web), "area")->help.find("web page") != std::string::npos, "The VRX Pro's web page in Area's help");
        DisplayCaps cal; cal.calibrate_screen = true;
        check(names(display_rows(p, cal)).find("ADVANCED, Calibrate Screen, Screen Mode") != std::string::npos,
              "The VRX Pro: Calibrate Screen under ADVANCED, above Screen Mode");
        // The region's steps, as the VRX Pro's menu took them.
        const auto at = region_choices(-1, false);
        check(!at.at("country").enabled && at.at("area").choices.front().label == "NOT SET", "No area: Country waits for one");
        const int area = zones::zone(toronto).area, canada = zones::zone(toronto).country;
        const int first = region_pick("area", area, -1);
        check(first >= 0 && zones::zone(first).area == area, "A new area lands on its first country's first zone");
        check(region_pick("area", area, toronto) == toronto, "The same area keeps the zone");
        const int in_canada = region_pick("country", canada, first);
        check(zones::zone(in_canada).country == canada && zones::zones_in(area, canada).front() == in_canada,
              "A new country lands on its first zone");
        check(region_pick("area", -1, toronto) == -1, "NOT SET clears it");
        bool refused = false;
        try { region_pick("country", canada, -1); } catch (const std::exception&) { refused = true; }
        check(refused, "No country without an area");
        // VIDEO: the format block, then the camera's rows; Scene only where the camera has scenes.
        VideoCaps all_video{true, true, true, true};
        check(names(video_rows(all_video)) == "Video Mode, Max Bitrate, Strips, Max Exposure, Anti-Flicker, Rotate, Scene, EV, "
                                             "White Balance, Saturation, Contrast, Sharpness, 3D DNR, Focus Mode",
              "VIDEO with everything an air unit can have");
        check(names(video_rows(VideoCaps{false, true, false, false})) == "Video Mode, Max Bitrate, Max Exposure, Rotate, EV, "
              "White Balance, Saturation, Contrast, Sharpness, 3D DNR, Focus Mode", "VIDEO on a P1 Air without strips: no Scene");
        VideoCaps with_4x3; with_4x3.aspect = true;
        check(names(video_rows(with_4x3)).rfind("Video Mode, Aspect Ratio, Max Bitrate, Rotate", 0) == 0, "Aspect Ratio under Video Mode, where the camera has 4:3");
        with_4x3.field_of_view = true;
        check(names(video_rows(with_4x3)).rfind("Video Mode, Aspect Ratio, Field of View, Max Bitrate", 0) == 0, "Field of View under them, where the air unit says it");
        // RADIO: the VRX Pro's order on both.
        RadioCaps radio;
        check(names(radio_rows(radio)) == "Bind, VRX Radio Firmware", "RADIO unlinked: Bind and the firmware");
        radio.analog = true;
        check(names(radio_rows(radio)) == "Receiver, Bind, VRX Radio Firmware", "Receiver first, linked or not");
        radio.analog = false; radio.linked = true; radio.max_mcs = radio.link_profile = radio.open8030 = true;
        check(names(radio_rows(radio)) == "Channel, Channel Hop, TX Power Mode, TX Power, Max MCS, Max Bandwidth, VRX Radio Firmware, "
                                          "Link Profile, Auto Standby", "RADIO linked on Open8030");
        check(find(radio_rows(radio), "max_bw")->help.find("no restart") != std::string::npos, "Max Bandwidth's help on Open8030");
        radio.max_mcs = radio.link_profile = radio.open8030 = false; radio.channel = false;
        check(names(radio_rows(radio)) == "TX Power Mode, TX Power, Max Bandwidth, VRX Radio Firmware, Auto Standby",
              "RADIO linked on stock firmware, no channel choice");
        // DVR: the VRX Pro's four rows; the AR9311s add Recording and Gallery
        // and format the whole card.
        DvrCaps dvr;
        check(names(dvr_rows(dvr)) == "Source, Record on Arm, Folder, Space Left, USB Storage, Format DVR", "DVR on a VRX Pro without a screen encoder");
        check(!find(dvr_rows(dvr), "dvr_source")->editable, "Source a reading without the screen");
        dvr.screen_source = true;
        check(find(dvr_rows(dvr), "dvr_source")->editable, "Source a choice with the screen");
        DvrCaps ascent{false, true, true, true};
        ascent.audio_record = true;
        check(names(dvr_rows(ascent)) == "Source, Recording, Record on Arm, Audio Record, Gallery, Folder, Space Left, USB Storage, Format SD Card", "DVR on the AR9311s");
        check(!find(dvr_rows(dvr), "dvr_audio_record"), "no Audio Record where the receiver cannot record audio");
        {
            UiPreferences on; on.rec_on_arm = true;
            const std::vector<MenuRow> armed_rows = dvr_rows(ascent, on);   // kept: `row` points into it
            const auto* row = find(armed_rows, "rec_on_arm");
            check(row && row->editable && row->value == "ON" && find(dvr_rows(ascent), "rec_on_arm")->value == "OFF",
                  "Record on Arm: OFF by default, ON as the preference has it");
            UiPreferences q; HudCaps none;
            check(set_hud_choice(q, "rec_on_arm", 1, none) && q.rec_on_arm && hud_choice(q, "rec_on_arm", none) == 1,
                  "Record on Arm takes its choice into the preferences");
        }
        std::puts("PASS: every receiver's VIDEO, RADIO, HUD, DISPLAY, DVR and SYSTEM tabs from one list");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
