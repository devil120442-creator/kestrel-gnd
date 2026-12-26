#include "ui/sim_scenes.hpp"

#include <cstdio>
#include <deque>
#include <string>

#include "ui/hud_theme.hpp"

namespace kestrel_ui {
namespace sim {

int Scene::bw_step() const {
    switch (bw_mhz) {
    case 2: return 1;
    case 5: return 2;
    case 10: return 3;
    case 20: return 4;
    case 40: return 5;
    default: return 0;
    }
}

UiPreferences Scene::prefs() const {
    UiPreferences p;
    p.clock = 0;
    p.hud_warnings = true;
    p.theme = theme;
    p.hud = hud;
    p.bf_osd = bf_osd;
    p.debug = debug;
    p.fps_counter = resources;
    p.hud_height = hud_height;
    p.hud_inset = hud_inset;
    return p;
}

Scene Scene::at(int ms) const {
    Scene s = *this;
    for (const auto& st : steps)
        if (st.at_ms <= ms) st.change(s);
    return s;
}

size_t Scene::steps_by(int ms) const {
    size_t n = 0;
    for (const auto& st : steps) n += st.at_ms <= ms;
    return n;
}

std::string Scene::shot_name(size_t i) const {
    const auto t = shot_times();
    if (t.size() <= 1) return name;
    char b[16];
    snprintf(b, sizeof(b), "_t%04d", t[i]);
    return name + std::string(b);
}

namespace {

// A linked scene's figures: MCS 8 on 20 MHz, disarmed, nothing else on.
Scene linked(const char* name, const char* title) {
    Scene s{name, title};
    s.link = Link::Up;
    s.arm = 0;
    s.cell_v = 4.05f;
    s.amps = 1.2f;
    return s;
}

std::vector<Scene> make() {
    std::vector<Scene> v;
    v.push_back(Scene{"idle", "No air unit: the idle screen"});
    {
        Scene s = linked("disarmed", "Linked, disarmed: MCS 8 at 20 MHz, 42 m");
        v.push_back(s);
    }
    {
        Scene s = linked("armed_timer", "Armed, flight timer 1'15\"");
        s.arm = 1; s.timer_s = 75; s.cell_v = 3.92f; s.amps = 12.4f;
        v.push_back(s);
    }
    {
        Scene s = linked("recording", "Armed and recording: REC and its dot");
        s.arm = 1; s.timer_s = 75; s.cell_v = 3.92f; s.amps = 12.4f; s.recording = true;
        v.push_back(s);
    }
    {
        Scene s = linked("recording_direct", "Armed and recording the stream as it comes: a hollow dot");
        s.arm = 1; s.timer_s = 75; s.cell_v = 3.92f; s.amps = 12.4f; s.recording = true; s.rec_direct = true;
        v.push_back(s);
    }
    {
        Scene s = linked("status_icons", "Recording with the WiFi and Debug icons");
        s.recording = true; s.wifi = true; s.debug = true;
        v.push_back(s);
    }
    {
        Scene s = linked("icons_no_rec", "WiFi and Debug icons, not recording");
        s.wifi = true; s.debug = true;
        v.push_back(s);
    }
    {
        Scene s = linked("mcs10_40", "Strong link: MCS 10 at 40 MHz, SNR 31 dB, 18 m");
        s.mcs = 10; s.bw_mhz = 40; s.snr_db = 31.0f; s.dist_m = 18;
        s.video_mbps = 32.0f; s.link_mbps = 48.0f;
        v.push_back(s);
    }
    {
        Scene s = linked("mcs3_5", "Weak link: MCS 3 at 5 MHz, SNR 6 dB, 1.24 km");
        s.mcs = 3; s.bw_mhz = 5; s.snr_db = 6.0f; s.dist_m = 1240;
        s.video_mbps = 2.1f; s.link_mbps = 3.0f;
        v.push_back(s);
    }
    {
        Scene s = linked("link_lost", "Link lost: no link, no picture");
        s.link = Link::Lost;
        v.push_back(s);
    }
    {
        Scene s = linked("snr_dist", "SNR 18 dB, 312 m");
        s.snr_db = 18.0f; s.dist_m = 312;
        v.push_back(s);
    }
    {
        Scene s = linked("strip_latency", "Latency strip by strip: 25|23ms");
        s.strips = 2; s.strip_ms[0] = 25.0f; s.strip_ms[1] = 23.0f; s.latency_ms = 24.0f;
        v.push_back(s);
    }
    {
        Scene s = linked("battery_warning", "Battery warning: 3.42 V a cell, the FC's warning");
        s.arm = 1; s.timer_s = 192; s.cell_v = 3.42f; s.amps = 18.0f; s.batt_alert = 1;
        v.push_back(s);
    }
    {
        Scene s = linked("battery_critical", "Battery critical: 3.21 V a cell");
        s.arm = 1; s.timer_s = 241; s.cell_v = 3.21f; s.amps = 21.0f; s.batt_alert = 2;
        v.push_back(s);
    }
    // SYSTEM > Debug's figures, top left, with fixed figures (both engines take
    // them as given, not measured): a CPU core red while
    // recording; amber CPU and memory over the menu; CPU and memory alone, with no
    // decoder or encoder counts, as the VRX Pro reads.
    {
        Scene s = linked("resources", "Resources, recording: one core at 96% red, decoder and encoder rates");
        s.arm = 1; s.timer_s = 75; s.cell_v = 3.92f; s.amps = 12.4f; s.recording = true;
        s.resources = true;
        s.res.cpu_pct = 62; s.res.core_pct = {96, 28}; s.res.mem_used_mb = 98; s.res.mem_total_mb = 137;
        s.res.decoded_ps = 60; s.res.dropped_ps = 0; s.res.encoded_ps = 60;
        v.push_back(s);
    }
    {
        Scene s = linked("menu_system_resources", "Resources over GOGGLE > SYSTEM: a core at 81% and MEM 82% amber, 2 drops a second");
        s.menu_tab = 5;
        s.resources = true; s.ui_rate = "58 FPS  MAX 21.4 MS";
        s.res.cpu_pct = 48; s.res.core_pct = {81, 15}; s.res.mem_used_mb = 112; s.res.mem_total_mb = 137;
        s.res.decoded_ps = 58; s.res.dropped_ps = 2;
        v.push_back(s);
    }
    {
        Scene s = linked("resources_cpu_mem", "Resources with CPU and memory only (no decoder or encoder counts, as the VRX Pro)");
        s.resources = true; s.ui_rate = "30 FPS  MAX 6.1 MS";
        s.res.cpu_pct = 12; s.res.core_pct = {20, 9, 12, 7}; s.res.mem_used_mb = 412; s.res.mem_total_mb = 1983;
        v.push_back(s);
    }
    static const struct { int tab; const char* name; const char* title; } tabs[] = {
        {0, "menu_video", "Menu: AIR UNIT > VIDEO"},
        {1, "menu_radio", "Menu: AIR UNIT > RADIO"},
        {7, "menu_serial", "Menu: AIR UNIT > SERIAL"},
        {6, "menu_info", "Menu: AIR UNIT > INFO"},
        {2, "menu_hud", "Menu: GOGGLE > HUD"},
        {3, "menu_display", "Menu: GOGGLE > DISPLAY"},
        {4, "menu_dvr", "Menu: GOGGLE > DVR"},
        {8, "menu_alerts", "Menu: GOGGLE > ALERTS"},
        {5, "menu_system", "Menu: GOGGLE > SYSTEM"},
    };
    for (const auto& t : tabs) {
        Scene s = linked(t.name, t.title);
        s.menu_tab = t.tab;
        v.push_back(s);
    }
    {
        // A P1 Air in 720p100, saying each mode's field of view (fov=):
        // Video Mode, the tab's first row, reads "720p100", Field of View under it.
        Scene s = linked("menu_video_fov", "Menu: AIR UNIT > VIDEO, a P1 Air in 720p100 with its field of view");
        s.menu_tab = 0;
        s.p1_fov = true;
        v.push_back(s);
    }
    {
        Scene s = linked("menu_video_1080p120", "Menu: AIR UNIT > VIDEO, an Ascent Lite+ in 1080p120");
        s.menu_tab = 0;
        s.lite_1080p120 = true;
        v.push_back(s);
    }
    {
        Scene s = linked("menu_video_1080p50", "Menu: AIR UNIT > VIDEO, an Ascent Lite+ in 1080p50");
        s.menu_tab = 0;
        s.lite_1080p50 = true;
        v.push_back(s);
    }
    {
        // The same in 4:3: Aspect Ratio under Video Mode.
        Scene s = linked("menu_video_4x3", "Menu: AIR UNIT > VIDEO, an Ascent Lite+ in 4:3 at 120, on Aspect Ratio");
        s.menu_tab = 0;
        s.menu_row = 1;
        s.aspect_4x3 = true;
        v.push_back(s);
    }
    {
        // A GT Pro 4W: its levels go on to 4 W, in watts from 1 W.
        Scene s = linked("menu_radio_gt_pro", "Menu: AIR UNIT > RADIO, a GT Pro 4W on 4 W AUTO");
        s.menu_tab = 1;
        s.gt_pro_mw = 4001;
        v.push_back(s);
    }
    {
        Scene s = linked("gt_pro_2w5", "Armed, a GT Pro 4W on 2.5 W");
        s.arm = 1; s.timer_s = 75;
        s.gt_pro_mw = 2000;
        v.push_back(s);
    }
    {
        // The picker, before a tab: the picked blade's name in the accent.
        Scene s = linked("menu_pick_ground", "Menu: the picker, GOGGLE picked");
        s.menu_pick = 0;
        v.push_back(s);
    }
    {
        // BACK on the picker: its names fade out with the canopy's wake, seen
        // through as they go (the VRX Pro's set_fade), never darkened.
        Scene s = linked("menu_pick_close", "Scenario: the picker, BACK at 0.6 s, its names fading out");
        s.menu_pick = 0;
        s.steps = {{600, [](Scene& x) { x.menu_pick = -1; }}};
        s.shots_ms = {500, 700, 800, 1000};
        v.push_back(s);
    }
    {
        Scene s = linked("standby", "Air unit in standby: STANDBY on the right blade");
        s.standby = true;
        v.push_back(s);
    }
    {
        // The air unit's heat protection (ui/canopy.hpp vtx_heat_warning):
        // the words turn every 1.2 s from the warning's start, VTX HOT first.
        Scene s = linked("vtx_hot", "Scenario: VTX at 92 C, disarmed: VTX HOT, then CAM OFF SOON");
        s.arm = 0; s.vtx_c = 92.0f;
        s.shots_ms = {600, 1800};
        v.push_back(s);
    }
    {
        Scene s = linked("vtx_hot_armed", "VTX at 92 C, armed: VTX HOT alone (no camera cut while armed)");
        s.arm = 1; s.timer_s = 75; s.vtx_c = 92.0f;
        v.push_back(s);
    }
    {
        // Past the idle screen's coming in (no picture from the start): CAM
        // OFF's turn at 3 s, VTX HOT's at 4.2 s.
        Scene s = linked("vtx_camera_off", "Scenario: the camera off for heat, no picture: CAM OFF, then VTX HOT");
        s.arm = 0; s.vtx_c = 96.0f; s.camera_hot = true;
        s.shots_ms = {3000, 4200};
        v.push_back(s);
    }
    // Every theme over the armed HUD.
    for (int th = 1; th < hud_theme_count(); th++) {
        static char names[8][24], titles[8][48];
        if (th >= 8) break;
        snprintf(names[th], sizeof(names[th]), "theme_%d", th);
        snprintf(titles[th], sizeof(titles[th]), "Theme %d (%s), armed and recording", th, hud_theme_at(th).name);
        Scene s = linked(names[th], titles[th]);
        s.arm = 1; s.timer_s = 75; s.cell_v = 3.92f; s.amps = 12.4f; s.recording = true;
        s.theme = th;
        v.push_back(s);
    }
    {
        Scene s = linked("arena", "HUD Style ARENA");
        s.hud = 2; s.arm = 1; s.timer_s = 75; s.cell_v = 3.92f; s.amps = 12.4f;
        v.push_back(s);
    }
    {
        Scene s = linked("arena_full", "HUD Style ARENA FULL");
        s.hud = 3; s.arm = 1; s.timer_s = 75; s.cell_v = 3.92f; s.amps = 12.4f;
        v.push_back(s);
    }
    {
        Scene s = linked("arena_full_lost", "HUD Style ARENA FULL, link lost");
        s.hud = 3; s.link = Link::Lost;
        v.push_back(s);
    }
    {
        Scene s = linked("hud_off", "HUD style OFF, recording");
        s.hud = 0; s.recording = true;
        v.push_back(s);
    }
    // DISPLAY > HUD Height and HUD Inset (ui/hud_place.hpp): the canopy's
    // blades moved with them, and nothing else, on both engines.
    {
        Scene s = linked("place_up", "HUD Height UP 10%: the blades raised, armed and recording");
        s.arm = 1; s.timer_s = 75; s.cell_v = 3.92f; s.amps = 12.4f; s.recording = true; s.wifi = true;
        s.hud_height = 10;
        v.push_back(s);
    }
    {
        Scene s = linked("place_inset", "HUD Inset 10%: the blades in from the edges, Resources where they were");
        s.arm = 1; s.timer_s = 75; s.cell_v = 3.92f; s.amps = 12.4f; s.recording = true;
        s.resources = true;
        s.res.cpu_pct = 62; s.res.core_pct = {71, 53}; s.res.mem_used_mb = 98; s.res.mem_total_mb = 137;
        s.res.decoded_ps = 60; s.res.dropped_ps = 0; s.res.encoded_ps = 60;
        s.hud_inset = 10;
        v.push_back(s);
    }
    {
        Scene s = linked("place_down_weak", "HUD Height DOWN 8%, inset 4%: weak link, the edge's warning on the screen's edges");
        s.mcs = 3; s.bw_mhz = 5; s.snr_db = 6.0f; s.dist_m = 1240;
        s.video_mbps = 2.1f; s.link_mbps = 3.0f;
        s.resources = true; s.ui_rate = "30 FPS  MAX 6.1 MS";
        s.res.cpu_pct = 12; s.res.core_pct = {20, 9, 12, 7}; s.res.mem_used_mb = 412; s.res.mem_total_mb = 1983;
        s.hud_height = -8; s.hud_inset = 4;
        v.push_back(s);
    }
    {
        Scene s = linked("place_arena", "HUD Style ARENA, HUD Inset 8% and Height UP 6%");
        s.hud = 2; s.arm = 1; s.timer_s = 75; s.cell_v = 3.92f; s.amps = 12.4f;
        s.hud_inset = 8; s.hud_height = 6;
        v.push_back(s);
    }
    {
        Scene s = linked("place_pick", "The picker over blades at the most: Inset 20%, Height UP 20%");
        s.menu_pick = 0;
        s.hud_inset = 20; s.hud_height = 20;
        v.push_back(s);
    }
    {
        Scene s = linked("place_betaflight", "HUD Inset 10%, Height UP 10%: the Betaflight OSD where it was");
        s.hud_inset = 10; s.hud_height = 10;
        s.bf_osd = true;
        s.bf_text = {{{1, 24}, "ACRO"}, {{1, 46}, "16.4V"}, {{9, 21}, "LOW BATTERY"},
                     {{17, 1}, "WWW MMM 0123456789"}, {{18, 22}, "DISARMED"}, {{18, 46}, "02:37"}};
        v.push_back(s);
    }
    {
        Scene s = linked("betaflight_osd", "HUD > Betaflight OSD: the flight controller's text");
        s.bf_osd = true;
        s.bf_text = {{{1, 24}, "ACRO"}, {{1, 46}, "16.4V"}, {{9, 21}, "LOW BATTERY"},
                     {{17, 1}, "WWW MMM 0123456789"}, {{18, 22}, "DISARMED"}, {{18, 46}, "02:37"}};
        v.push_back(s);
    }
    // Scenarios: the state changing as the pilot would see it.
    {
        // The idle screen, then the air unit heard: the HUD comes in.
        // From the scene before (linked), the aircraft is let go after 3 s
        // without the radio and 1.5 s of hold (canopy::AircraftPresence):
        // idle by 5 s, then the link and the rebuild sweep.
        Scene s{"link_up", "Scenario: no air unit, the panels idle, then the link comes up at 6 s"};
        s.arm = 0; s.cell_v = 4.05f; s.amps = 1.2f;
        s.steps = {{6000, [](Scene& x) { x.link = Link::Up; }}};
        s.shots_ms = {5800, 6200, 7500};
        v.push_back(s);
    }
    {
        // Held 3 s + 1.5 s after the loss (canopy::AircraftPresence), then
        // IDLE; back at 7 s with the rebuild sweep.
        Scene s = linked("link_drop", "Scenario: linked, the link lost at 1 s (idle by 5.5 s), back at 7 s");
        s.steps = {{1000, [](Scene& x) { x.link = Link::Lost; }},
                   {7000, [](Scene& x) { x.link = Link::Up; }}};
        s.shots_ms = {800, 1400, 3000, 6400, 7200, 8500};
        v.push_back(s);
    }
    {
        // Flying away: the SNR and the MCS fall, the range grows.
        Scene s = linked("signal_fade", "Scenario: the signal fades - SNR 24, 14, then 5 dB; MCS 8, 5, 1");
        s.arm = 1; s.timer_s = 40; s.cell_v = 3.9f; s.amps = 14.0f;
        s.steps = {{800, [](Scene& x) { x.snr_db = 14; x.mcs = 5; x.dist_m = 420; x.video_mbps = 9; x.link_mbps = 12; }},
                   {1800, [](Scene& x) { x.snr_db = 5; x.mcs = 1; x.dist_m = 1480; x.video_mbps = 2.4f; x.link_mbps = 3.2f; x.fec_error = 0.3f; }}};
        s.shots_ms = {600, 1500, 2600};
        v.push_back(s);
    }
    {
        // A punch-out sags the pack under the warning, then it recovers.
        Scene s = linked("battery_dip", "Scenario: battery dips to 3.38 V a cell at 0.8 s, back to 3.82 V at 1.6 s");
        s.arm = 1; s.timer_s = 120; s.cell_v = 3.85f; s.amps = 15.0f;
        s.steps = {{800, [](Scene& x) { x.cell_v = 3.38f; x.amps = 62.0f; x.batt_alert = 1; }},
                   {1600, [](Scene& x) { x.cell_v = 3.82f; x.amps = 14.0f; x.batt_alert = 0; }}};
        s.shots_ms = {600, 1200, 1900, 3200};
        v.push_back(s);
    }
    {
        Scene s = linked("arm_disarm", "Scenario: armed at 0.5 s, the timer runs, disarmed at 3.5 s");
        s.steps = {{500, [](Scene& x) { x.arm = 1; x.timer_s = 0; x.amps = 9.0f; }},
                   {2500, [](Scene& x) { x.timer_s = 2; }},
                   {3500, [](Scene& x) { x.arm = 0; x.amps = 1.2f; }}};
        s.shots_ms = {300, 1000, 3000, 4000, 5800};
        v.push_back(s);
    }
    {
        // The REC dot from its start: lit for 0-0.5 s of each second.
        Scene s = linked("recording_start", "Scenario: recording starts at 1 s, stops at 3.5 s");
        s.arm = 1; s.timer_s = 30; s.cell_v = 3.95f; s.amps = 10.0f;
        s.steps = {{1000, [](Scene& x) { x.recording = true; }},
                   {3500, [](Scene& x) { x.recording = false; }}};
        s.shots_ms = {800, 1250, 1750, 2250, 4200};
        v.push_back(s);
    }
    {
        // DVR > USB Storage on: its panel over the picture.
        Scene s = linked("usb_storage", "DVR > USB Storage on: the card on the computer");
        s.usb_storage = true;
        v.push_back(s);
    }
    {
        Scene s = linked("latency_spike", "Scenario: latency 25 ms, 48 ms at 0.8 s, back at 1.8 s");
        s.steps = {{800, [](Scene& x) { x.latency_ms = 48; }},
                   {1800, [](Scene& x) { x.latency_ms = 25; }}};
        s.shots_ms = {600, 1500, 3000};
        v.push_back(s);
    }
    // Each tab's rows, the cursor walked down them (the help text follows it).
    static const struct { int tab; const char* tname; int rows; } walk[] = {
        {0, "video", 12}, {1, "radio", 8}, {7, "serial", 6}, {6, "info", 6},
        {2, "hud", 14}, {3, "display", 10}, {4, "dvr", 8}, {8, "alerts", 14}, {5, "system", 12},
    };
    static std::deque<std::pair<std::string, std::string>> labels;   // names and titles live here (a deque: they never move)
    for (const auto& w : walk)
        for (int row = 1; row < w.rows; row++) {
            labels.push_back({std::string("row_") + w.tname + "_" + (row < 10 ? "0" : "") + std::to_string(row),
                              std::string("Menu ") + Model::tab_name(w.tab) + ", row " + std::to_string(row + 1)});
            Scene s = linked(labels.back().first.c_str(), labels.back().second.c_str());
            s.menu_tab = w.tab;
            s.menu_row = row;
            s.settle_ms = 1200;
            v.push_back(s);
        }
    return v;
}

}  // namespace

const std::vector<Scene>& scenes() {
    static const std::vector<Scene> v = make();
    return v;
}

const std::vector<Picture>& pictures() {
    static const std::vector<Picture> v = [] {
        std::vector<Picture> p;
        for (const auto& sc : scenes()) {
            const auto t = sc.shot_times();
            for (size_t i = 0; i < t.size(); i++) {
                std::string title = sc.title;
                if (t.size() > 1) {
                    char b[32];
                    snprintf(b, sizeof(b), " - at %d ms", t[i]);
                    title += b;
                }
                p.push_back({sc.shot_name(i), title});
            }
        }
        return p;
    }();
    return v;
}

}  // namespace sim
}  // namespace kestrel_ui
