#pragma once
// The UI simulator's scenes (tools/ui_sim.sh): states of the receiver as
// plain figures, one list for both HUD engines. hud_shot (tools/test/, the VRX
// Pro's GLES HUD) and kestrel-ui-shot (ui_lvgl/, the AR9311s' LVGL one) each
// put every scene into their own model - the same link, flight, recording and
// menu - and write a picture named after it, so the two can be laid side by
// side (tools/ui_sim_sheet.cpp). No graphics, no engine types here.
//
// How both take a scene (so a difference is the engines', not the run's):
// the flight controller's arm state and the recording are let go for a frame
// first (each scene's ARMED hold, arm wipe and REC dot start afresh), then
// the scene's state is set, its menu tab opened from the picker, and the
// picture taken 2.25 s after the scene began - past the 1.8 s ARMED hold and
// the arm wipe, the REC dot in its lit half (lit 0-0.5 s of each second).
// Each scene starts on a 400 ms step of the monotonic clock (kPhaseUs): what
// blinks on that clock rather than from its own start - the critical
// battery's headline, dimmed every other 200 ms (ui/hud_battery.hpp) - is
// then in the same phase on both at the same time from the start, its
// 2.25 s shot 50 ms into a dim phase.
//
// A scenario is a scene that changes as it runs: its steps, each at a time
// from the scene's start, change the state (the link comes up, the signal
// fades, the battery dips and recovers), and it is taken at each of its shot
// times (sim_<name>_t<ms>). Both engines apply a step at the first frame at
// or past its time, so a picture shows the UI's own reaction to the change -
// its animations and holds - which is what differs if the engines differ.
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "ui/model.hpp"   // UiPreferences

namespace kestrel_ui {
namespace sim {

// Where each scene starts on the monotonic clock: a multiple of this, us.
constexpr unsigned long long kPhaseUs = 400000;

enum class Link {
    None,   // no air unit heard yet: the idle screen
    Up,     // linked, its picture coming
    Lost,   // was linked, the link and the picture gone
};

struct Scene {
    const char* name;      // file name: sim_<name>
    const char* title;     // what the sheet says it shows
    Link link = Link::None;
    // The link, as the HUD writes it.
    int mcs = 8;           // the MCS shown (the radio's index is 2 more: ar_mcs_label)
    int bw_mhz = 20;       // 1.25 is not offered here: 2 (2.5), 5, 10, 20, 40
    float snr_db = 24.0f;
    int dist_m = 42;       // -1: no ranging
    int freq_mhz = 5800;
    int air_mw = 25;
    float video_mbps = 18.0f, link_mbps = 24.0f;
    // Capture to light, ms: the whole picture, and each strip top first
    // (strips 0: not timed strip by strip).
    float latency_ms = 25.0f;
    int strips = 0;
    float strip_ms[4] = {0, 0, 0, 0};
    // The flight controller's.
    int arm = -1;          // -1 unknown, 0 disarmed, 1 armed
    int timer_s = -1;      // flight timer, -1 none
    float cell_v = 0.0f;   // average cell, 0: none
    float amps = 0.0f;     // 0: none
    int batt_alert = 0;    // the FC's own: 0 OK, 1 warning, 2 critical
    // This receiver's.
    float vrx_temp_c = 49.0f, vrx_volts = 8.1f;   // its own temperature and supply
    bool recording = false;
    bool rec_direct = false;   // ...of the stream as it comes: a hollow dot
    bool wifi = false;
    bool debug = false;
    bool usb_storage = false;  // DVR > USB Storage on: the card shared, its panel up
    // The menu: -1 closed; else its tab (Model::tab_name's numbers: 0 VIDEO,
    // 1 RADIO, 2 HUD, 3 DISPLAY, 4 DVR, 5 SYSTEM, 6 INFO, 7 SERIAL, 8 ALERTS),
    // opened from the picker on its side with the cursor on its first row.
    int menu_tab = -1;
    int menu_row = 0;      // Down pressed this many times on the tab (it stops at the last row)
    // The picker alone (menu_tab -1): the menu opened, this side picked
    // (0 GROUND UNIT, 1 AIR UNIT), no tab opened.
    int menu_pick = -1;    // a step setting it back to -1: BACK, the picker closed
    bool standby = false;  // the air unit radiating at standby power (STANDBY on the right blade)
    float vtx_c = 55.0f;   // the air unit's SoC (cmd 0x05 byte 1)
    bool camera_hot = false;   // its camera off for heat (cmd 0x05 byte 29 bit 3): no picture
    // A P1 Air in 720p100 (its info's modes= and fov=): Video Mode reads
    // "720p100 (67%)", the list's modes as sky::kFpvModes.
    bool p1_fov = false;
    // An Ascent Lite+ in 1080p120, 4:3 to be had: Video Mode reads "1080p120",
    // Field of View "97%".
    bool lite_1080p120 = false;
    // The same unit in 1080p50, the whole picture: Video Mode reads "1080p50".
    bool lite_1080p50 = false;
    // The same in 4:3: VIDEO > Aspect Ratio.
    bool aspect_4x3 = false;
    // A GT Pro 4W on this TX Power (stock's encoding), sending at its top; 0: none.
    int gt_pro_mw = 0;
    // The radio's own readings (HUD Style ARENA).
    int gains_cur = 3, gains_max = 7;
    float fec_error = 0.04f;
    // The preferences both engines take whole (prefs()): the rest at
    // UiPreferences' defaults, the clock off, the craft's warnings on.
    int theme = 0;
    int hud = 1;           // 0 hidden, 1 CANOPY, 2 ARENA, 3 ARENA FULL
    bool bf_osd = false;   // HUD > Betaflight OSD, its text below
    std::vector<std::pair<std::pair<int, int>, const char*>> bf_text;   // {row, col}, text
    // SYSTEM > Debug's figures on, its figures as given (ui/resources.hpp).
    bool resources = false;
    // DISPLAY > HUD Height and HUD Inset, percent (ui/hud_place.hpp).
    int hud_height = 0, hud_inset = 0;
    const char* ui_rate = "60 FPS  MAX 4.2 MS";
    Resources res;
    int settle_ms = 2250;  // when the picture is taken, from the scene's start
    // A scenario's: what changes when, and when it is taken (none: once, at
    // settle_ms). Steps in time order; a shot not on a step's time.
    struct Step { int at_ms; std::function<void(Scene&)> change; };
    std::vector<Step> steps;
    std::vector<int> shots_ms;

    // The state at ms from the start: every step up to it applied.
    Scene at(int ms) const;
    // The steps up to ms (a state changes when this does).
    size_t steps_by(int ms) const;
    std::vector<int> shot_times() const { return shots_ms.empty() ? std::vector<int>{settle_ms} : shots_ms; }
    // Its picture's name at shot i: the scene's, or with several <name>_t<ms>.
    std::string shot_name(size_t i) const;

    // bw_mhz as the radio's step (gnd::bw_step_label), the MCS as its index.
    int bw_step() const;
    int mcs_index() const { return mcs + 2; }
    UiPreferences prefs() const;
    bool ground_tab() const { return (menu_tab >= 2 && menu_tab <= 5) || menu_tab == 8; }
};

// Every scene, in the sheet's order.
const std::vector<Scene>& scenes();

// Every picture the scenes give (a scenario one per shot), in order.
struct Picture { std::string name, title; };
const std::vector<Picture>& pictures();

}  // namespace sim
}  // namespace kestrel_ui
