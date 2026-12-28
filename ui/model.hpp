#pragma once
#include "ui/beeps.hpp"
#include "ui/canopy.hpp"
#include "ui/canopy_slots.hpp"
#include "ui/backend_state.hpp"
#include "ui/hud_data.hpp"
#include "ui/hud_place.hpp"
#include "ui/hud_battery.hpp"
#include "ui/clock.hpp"
#include "ui/idle_screen.hpp"
#include "ui/video_reveal.hpp"
#include "ui/menu_caps.hpp"
#include "ui/prompt.hpp"
#include "ui/gallery_strip.hpp"
#include "system/gnd/link_range.hpp"
#include <string>
#include <vector>
#include <functional>
#include <map>
#include <algorithm>
#include <ctime>

namespace kestrel_ui {

enum class RcSource { Unavailable, LinkQuality, Rssi };
struct RcSignal {
    RcSource source = RcSource::Unavailable;
    int percent = 0;
    const char* label() const {
        return source == RcSource::LinkQuality ? "RC LQ" : source == RcSource::Rssi ? "RC RSSI" : "RC --";
    }
    float level() const { return percent / 100.0f; }
};

enum class Key { Menu, Up, Down, Left, Right, Enter, Back, Quit, Record };
enum class MenuStage { Pick, Browse, Edit };
enum class SceneMode { Live, Menu, GalleryBrowse, GalleryPlayback };
struct UiPreferences {
    int theme = 0, fps = 60;
    bool repeat = true;
    int hud = 1;            // hud_overlay: 0 OFF, 1 CANOPY (VECTOR), 2 ARENA, 3 ARENA FULL (the VRX Pro's)
    bool per_cell = true;
    int clock = 2;          // IDLE ONLY 24H, as the VRX Pro has always started
    bool bf_osd = false, debug = false;
    int dynamic = 0;
    int ui_scale = 10;
    bool link_edge_warning = true;
    bool fps_counter = false;
    int battery = 0;        // the receiver's own pack: 0 LiPo, 1 Li-ion
    int battery_cells = 0;  // 0 inferred from the voltage, else 1-6
    int voltage_offset_mv = 0;
    bool hud_warnings = false;
    // ALERTS: which of the beeper's sounds play (kBeep* bits, ui/beeps.hpp),
    // and whether the receiver's supply is coloured when low (hud_warnings is
    // the craft's).
    int beeps = kBeepDefault;
    bool supply_warning = true;
    bool rec_indicator = true;   // REC on the HUD while recording
    bool rec_on_arm = false;     // DVR > Record on Arm (ui/record_on_arm.hpp)
    bool startup_beep = true;    // ALERTS > Startup Tone: the beep as the receiver comes up
    // What each of the canopy's spots shows (ui/canopy_slots.hpp): set from
    // the fpvOS configurator, not the menu.
    canopy::Layout canopy_layout = canopy::default_layout();
    // DISPLAY > HUD Height and HUD Inset, percent (ui/hud_place.hpp); the
    // configurator sets them too.
    int hud_height = 0, hud_inset = 0;
    bool stick_menu = false;     // SYSTEM > RC Stick control (ui/stick_keys.hpp)
    hud_place::Placement hud_placement() const { return {hud_inset, hud_height}; }
    // The clock's one row (OFF, IDLE 12H, IDLE 24H, ON 12H, ON 24H) as its two
    // questions: when (0 never, 1 idle only, 2 always) and how (24 hours or 12).
    int clock_when() const { return clock <= 0 ? 0 : clock <= 2 ? 1 : 2; }
    bool clock_24h() const { return clock % 2 == 0; }
    bool operator==(const UiPreferences& o) const {
        return theme == o.theme && fps == o.fps && repeat == o.repeat && hud == o.hud &&
               per_cell == o.per_cell && clock == o.clock && bf_osd == o.bf_osd && debug == o.debug &&
               dynamic == o.dynamic && ui_scale == o.ui_scale && link_edge_warning == o.link_edge_warning &&
               fps_counter == o.fps_counter && battery == o.battery && battery_cells == o.battery_cells &&
               voltage_offset_mv == o.voltage_offset_mv && hud_warnings == o.hud_warnings &&
               beeps == o.beeps && supply_warning == o.supply_warning && rec_indicator == o.rec_indicator &&
               rec_on_arm == o.rec_on_arm && startup_beep == o.startup_beep && canopy_layout == o.canopy_layout &&
               hud_height == o.hud_height && hud_inset == o.hud_inset && stick_menu == o.stick_menu;
    }
};
struct MenuRow {
    std::string name, value;
    bool editable = false;
    std::string id, help;
    std::vector<std::string> options;
    bool disabled = false, heading = false, action = false;
    // A row in a shared list (ui/menu_rows.hpp) that each receiver makes
    // itself: only its place, id, name and help are given.
    bool external = false;
    // Takes effect as it is stepped: nothing for OK to apply, never pending.
    bool live = false;
    // An amber line under the help, whatever the value (ReceiverControl::warning).
    std::string warning;
    // An action's words while selected (ReceiverControl::hint); empty: value.
    std::string hint;
};

// The menu as one frame draws it: what any engine (the VRX Pro's GLES
// canopy, the AR9311's LVGL screens) needs, taken in one go under the lock
// its keys take, so the drawing itself needs no lock.
struct MenuView {
    std::vector<MenuRow> rows;
    std::vector<bool> pending;            // per row: stepped, OK not pressed
    int tab = 0, selected = 0, option = 0;
    bool editing = false;
    std::string help;
};

// Graphics-independent menu state. Rows follow the VRX Pro UI; unsupported
// controls remain disabled until the platform provides a working backend.

class Model {
public:
    BackendState backend;
    // What this receiver's menu offers and how its rows take a change.
    MenuCaps menu;
    SceneMode scene = SceneMode::Live;
    bool menu_open = false, quit = false;
    bool channel_open = false;
    // HUD > Trick Library: open, the trick chosen, and when its animation began.
    // A frame asked for over the control socket ("screenshot"): the app dumps its next one.
    bool screenshot_requested = false;
    bool library_open = false;
    int library_selected = 0;
    uint64_t library_since_us = 0;
    // HUD > Stats (view_stats.cpp): open, and its window (0..4: 2 s, 5 s, 10 s,
    // 1 min, 3 min - the VRX Pro's), 10 s at first.
    bool stats_open = false;
    int stats_window = 2;
    // The channel page's cursor: a channel's MHz, or kChannelAuto.
    static constexpr int kChannelAuto = 0;
    int channel_mhz = 0;
    uint64_t channel_refused_us = 0;   // AUTO asked for where not offered (said for 3 s)
    // The gallery (Back on the live picture): ui/gallery_strip's strip, as
    // the VRX Pro's, without its motion. Its tiles: the recordings oldest to newest (0 .. n-1;
    // backend.recordings holds them newest first), the live picture (n), STATS
    // (n+1). The selection is kept by what it is on, so a new listing of the
    // card (a recording saved, one deleted) leaves it there.
    enum class GalleryTile { Recording, Live, Stats };
    GalleryTile gallery_tile = GalleryTile::Live;
    std::string gallery_selected_name;   // the recording selected (GalleryTile::Recording)
    int gallery_selected=0;              // its tile
    int gallery_live() const { return int(backend.recordings.size()); }
    int gallery_tiles() const { return gallery_live() + 2; }
    // The recording on tile `tile`, or none (the live or STATS tile).
    const BackendState::Recording* gallery_clip(int tile) const {
        const int n = gallery_live();
        return tile >= 0 && tile < n ? &backend.recordings[size_t(n - 1 - tile)] : nullptr;
    }
    // Where the strip is: always at rest on the selection. These receivers
    // draw the UI on the CPU, where the VRX Pro's eased motion redrew the
    // whole screen every frame; each key goes straight to its view.
    gallery::Place gallery_place() const {
        gallery::Place p; p.scroll = float(gallery_selected); p.k = 1; p.sel = gallery_selected;
        return p;
    }
    std::string gallery_delete_name; // pinned when Down or REC asks to delete a recording
    bool gallery_delete_chosen=false;
    int tab = 0, selected = 0, theme = 0;
    int side = 0, fps = 60;
    int clock = 2;
    bool bf_osd = false, debug = false;
    int dynamic = 0;
    int ui_scale = 10;
    int hud_height = 0, hud_inset = 0;   // UiPreferences::hud_height, hud_inset
    hud_place::Placement hud_placement() const { return {hud_inset, hud_height}; }
    bool link_edge_warning = true;
    bool fps_counter = false;
    int battery = 0, battery_cells = 0, voltage_offset_mv = 0;
    int beeps = kBeepDefault;
    bool supply_warning = true, rec_indicator = true, rec_on_arm = false, startup_beep = true, stick_menu = false;
    bool playback_hud_enabled = true;
    bool playback_controls_visible = true;
    bool key_repeat = true, show_hud = true, hud_warnings = false, per_cell = true;
    canopy::Layout canopy_layout = canopy::default_layout();   // UiPreferences::canopy_layout
    MenuStage stage = MenuStage::Pick;
    uint64_t menu_version = 0, key_count = 0, rejected_inputs = 0;
    std::string last_key = "--", input_sources = "stdin", control_path;
    std::string feedback;
    // A question in the middle of the screen (ui/prompt.hpp), set by the
    // receiver: while it shows, Enter and Back answer it (prompt_answer,
    // taken by the receiver) and every other key does nothing.
    Prompt prompt;
    bool prompt_answered = false;
    Key prompt_answer = Key::Enter;
    // Binding progress for the over-video bind overlay (gnd::BindState; 0 = idle).
    // The idle screen giving way to the picture (ui/video_reveal.hpp): fed
    // the pictures and ticked by the receiver's loop.
    VideoReveal reveal;
    int bind_state = 0;
    int bind_secs_left = 0;
    unsigned bind_peer = 0;
    std::string build = "--", version = "--", decoder = "--", screen_mode = "--";
    int display_width = 1920, display_height = 1080;
    int hud_pid = -1;
    uint64_t hud_restarts = 0;
    bool simulated = false;
    std::string hud_style = "canopy";
    // HUD Style with the HUD on (show_hud): 1 CANOPY (VECTOR), 2 ARENA, 3 ARENA FULL.
    int hud_overlay = 1;
    // ARENA (1) or ARENA FULL (2) in force, else 0: HudData::arena_style.
    int arena_style() const { return show_hud && hud_style != "vector" && hud_overlay >= 2 ? hud_overlay - 1 : 0; }
    canopy::LinkVisual visual;
    int calibrated_voltage_mv() const { return supply_calibrated_mv(backend.vrx.voltage_mv, voltage_offset_mv); }
    UiPreferences preferences() const { return {theme, fps, key_repeat, show_hud ? hud_overlay : 0, per_cell, clock, bf_osd, debug, dynamic, ui_scale, link_edge_warning, fps_counter, battery, battery_cells, voltage_offset_mv, hud_warnings, beeps, supply_warning, rec_indicator, rec_on_arm, startup_beep, canopy_layout, hud_height, hud_inset, stick_menu}; }
    std::string clock_text(std::time_t wall_time, uint64_t now) const;
    void set_preferences(const UiPreferences& p);
    std::vector<int> side_tabs() const { return side_tabs(side); }
    std::vector<int> side_tabs(int side) const;   // that blade's, whichever is open
    int first_row(uint64_t now) const;
    // Opens the tab holding the row `id` and selects it (false: no such row).
    bool focus_row(const std::string& id, uint64_t now);
    // The video link's range left and its warning, as the VRX Pro shows them.
    gnd::LinkRange link_range(uint64_t now) const;
    // What this receiver's HUD tab offers (ui/menu_rows.hpp); now 0: no
    // supply reading for the choices' labels.
    HudCaps hud_caps(uint64_t now) const;
    int remembered_section() const;
    std::string describe() const;
    std::string selected_help(uint64_t now) const;
    int option_index() const;
    bool pending(const std::string& id) const { return pending_.count(id) != 0; }
    std::string status(uint64_t now) const;
    bool show_status(uint64_t now) const;
    // Screenshots, tests and benches that start on live video: the idle
    // screen gone already (no zoom). The receiver's loop feeds reveal otherwise.
    void assume_live_video(uint64_t now) { reveal.assume_live(now); }
    RcSignal rc_signal(uint64_t now) const;
    SceneMode scene_mode() const;
    bool hud_visible() const;
    std::vector<MenuRow> rows(uint64_t now) const;
    MenuView view(uint64_t now) const;
    static const char* tab_name(int tab);
private:
    friend class Controller;
    int remembered_tab_[2] = {-1, -1}, edit_original_ = 0;
    int edit_tab_ = -1;
    std::string edit_id_;
    std::map<std::string, int> pending_;
    std::map<std::string, int> receiver_preview_;
    int setting(const std::string& id) const;
    void set_setting(const std::string& id, int value);
    bool edit_intact() const;
};
const char* key_name(Key key);
bool parse_key(const std::string& text, Key& key);
} // namespace kestrel_ui
