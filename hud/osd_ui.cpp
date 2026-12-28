// The VRX Pro's menu on the model every receiver shares (ui/): what fills
// it, what a change to a row does, and the UI's preferences saved.
//
// VIDEO and RADIO are the shared receiver controls (ui/receiver_controls),
// on the same parts the AR9311s drive; Where You Fly is the shared region's
// (ui/region_controls); the HUD's rows, Theme and UI Scaling are the UI's
// preferences. The rest are this receiver's own (its screen, its DVR, its
// build, its trick score): controls made by osd_menu_rows.cpp.
#include "hud/osd_detail.hpp"
#include "ui/bind_guard.hpp"
#include "ui/receiver_controls.hpp"
#include "ui/channel_controls.hpp"
#include "platform/supply.hpp"

#include <cmath>
#include <cstring>

void OSD::ui_update(uint64_t now) {
    auto& m = ui_;
    auto& b = m.backend;
    // The shared controls, made again when the video modes are handed in.
    if (!ui_rc_ || ui_rc_modes_ != video_modes_.size()) {
        ui_rc_ = std::make_unique<kestrel_ui::ReceiverControls>(parts_.camera, parts_.encoder, parts_.air_radio,
                                                                parts_.air_unit, parts_.radio, video_modes_);
        ui_rc_->stock_bandwidth = true;   // this radio takes 20 or 40 MHz on stock firmware
        ui_rc_modes_ = video_modes_.size();
    }
    if (!ui_ctl_.apply_receiver) {
        ui_ctl_.apply_receiver = [this](const std::string& id, int value) { return ui_apply(id, value); };
        ui_ctl_.save_preferences = [this](const kestrel_ui::UiPreferences& p) { ui_save(p); };
    }
    const bool linked = osd_vars.radio_link.state == 2;
    b.service.connected = true;
    // Betaflight's glyphs are drawn in code here (msp/betaflight_glyphs.cpp),
    // never an atlas to install: HUD > Betaflight OSD is always a choice.
    b.bf_available = true;
    b.vrx.stamp_us = now;
    b.vrx.connected = linked;
    b.vrx.mcs = linked ? 0 : -1;
    // The goggle's supply as read (the status row's, once a second): Voltage
    // Offset's choices show what each gives (Model::hud_caps).
    b.vrx.voltage_mv = (int)lroundf(vrx_volts_cached_ * 1000.0f);
    if (b.vrx.voltage_mv > 0) b.vrx.local_stamp_us = now;
    // Its SoC temperature, the status row's reading too.
    b.vrx.cpu_temperature_x100 = vrx_temp_md_ == INT_MIN ? kestrel_ui::Telemetry::unavailable : vrx_temp_md_ / 10;
    if (vrx_temp_md_ != INT_MIN) b.vrx.local_stamp_us = now;
    ui_rc_->update(b, now);

    // What this receiver's tabs offer, as its own menu has them.
    m.menu.hud = hud_caps();
    m.menu.display = disp_caps();
    m.menu.dvr = dvr_caps();
    m.menu.system.web_region = true;
    m.menu.beeper = has_beeper_.load(std::memory_order_relaxed);   // ALERTS' sounds
    m.menu.live_preferences = true;
    m.menu.first_tab[0] = 2;
    m.menu.first_tab[1] = 1;
    m.menu.own_lists = true;
    m.menu.video = video_caps();
    m.menu.radio = radio_caps();
    m.menu.analog = analog_caps();
    m.menu.system.analog_diag = analog_on();   // SYSTEM > ANALOG RECEIVER > Diagnostic Capture
    // HUD > Trick Library: the tricks, for its keys (the page draws them from motion/).
    if (!b.trick_library || b.trick_library->size() != motion::trick_moves().size()) {
        auto lib = std::make_shared<std::vector<kestrel_ui::TrickLibraryMove>>();
        for (const motion::TrickMove& mv : motion::trick_moves()) {
            kestrel_ui::TrickLibraryMove e;
            e.name = mv.id;
            e.how = mv.how;
            e.reads = mv.reads;
            lib->push_back(std::move(e));
        }
        b.trick_library = lib;
    }

    // Where You Fly, applied as it is stepped (the clock follows the zone).
    kestrel_ui::RegionControls(parts_.radio).update(b);
    for (const char* id : {"licence", "area", "country", "timezone"}) b.controls[id].live = true;

    ui_own_controls(b);
    try {
        m.set_preferences(prefs_);
    } catch (const std::exception& e) {
        printf("ui: preferences not taken: %s\n", e.what());
    }
}

std::string OSD::ui_apply(const std::string& id, int value) {
    const uint64_t now = kestrel_ui::monotonic_us();
    kestrel_ui::RegionControls region(parts_.radio);
    if (region.owns(id)) {
        const std::string said = region.apply(id, value);
        return said;
    }
    if (ui_own_apply(id, value)) return "";
    if (id == "bind" && bind_refused()) throw std::runtime_error(kestrel_ui::kBindRefusal);
    if (!ui_rc_) throw std::runtime_error("Receiver controls are not connected");
    const std::string said = ui_rc_->apply(id, value, now);
    // Rotate: the camera takes the angle but the picture follows only once
    // the mode is set again (the camera reconfigures the channel then).
    if (id == "Rotate") parts_.camera.set_mode(parts_.camera.state().video_mode);
    return said;
}

// A change to the HUD's preferences from the menu: taken, what follows them
// set going, and saved, in the one place they are (ui/preferences.hpp).
void OSD::ui_save(const kestrel_ui::UiPreferences& menu) {
    const kestrel_ui::UiPreferences was = prefs_;
    // The menu has no row for the canopy's spots: the configurator's layout
    // stands, whatever the menu's copy of the preferences says.
    kestrel_ui::UiPreferences p = menu;
    p.canopy_layout = was.canopy_layout;
    prefs_take(p);
    if (prefs_.ui_scale != was.ui_scale) osd_vars.ui_scale = prefs_.ui_scale / 10.0f;
    if (prefs_.debug != was.debug) {
        sd_log::set_enabled(prefs_.debug);        // the logs follow it: the card's,
        parts_.air_unit.set_logs(prefs_.debug);   // and the air unit's
    }
    kestrel_ui::store_preferences(settings_, prefs_, hud_defaults());
}

void OSD::ui_key(kestrel_ui::Key k) {
    using kestrel_ui::Key;
    using kestrel_ui::MenuStage;
    auto& m = ui_;
    const uint64_t now = kestrel_ui::monotonic_us();
    // The row under the cursor before the key, for the log.
    const auto before = m.rows(now);
    const bool was_open = m.menu_open;
    const MenuStage was_stage = m.stage;
    const int was_tab = m.tab, was_sel = m.selected;
    const bool had_row = was_open && was_stage != MenuStage::Pick && was_sel >= 0 && was_sel < (int)before.size();

    ui_ctl_.key(k);

    // "menu: TAB > Row: value (how)": a setting opened to change it (edit), a
    // step on one that takes effect as it is stepped (live), OK on a value
    // being changed or on an action (enter) - with the value it applied.
    ui_update(now);
    const auto after = m.rows(now);
    auto log = [&](int tab, const kestrel_ui::MenuRow& r, const char* how) {
        printf("menu: %s > %s: %s (%s)\n", kTabNames[tab >= 0 && tab < 9 ? tab : 0], r.name.c_str(),
               r.action && r.value.empty() ? r.hint.c_str() : r.value.c_str(), how);
        fflush(stdout);
    };
    const bool on_row = m.menu_open && m.selected >= 0 && m.selected < (int)after.size();
    // "menu: at TAB > Row [tabs]": where the cursor went, each time it moves
    // (the bench walk checks it before pressing OK), with the blade's tabs.
    if (m.menu_open && m.stage != MenuStage::Pick &&
        (!was_open || was_stage == MenuStage::Pick || m.tab != was_tab || m.selected != was_sel)) {
        std::string tabs;
        for (int t : m.side_tabs()) tabs += std::string(tabs.empty() ? "" : " ") + kTabNames[t >= 0 && t < 9 ? t : 0];
        printf("menu: at %s > %s [%s]\n", kTabNames[m.tab >= 0 && m.tab < 9 ? m.tab : 0],
               on_row ? after[m.selected].name.c_str() : "-", tabs.c_str());
        fflush(stdout);
    }
    if (had_row && k == Key::Enter && (was_stage == MenuStage::Edit || before[was_sel].action)) {
        log(was_tab, before[was_sel], "enter");
    } else if (on_row && was_stage != MenuStage::Edit && m.stage == MenuStage::Edit) {
        log(m.tab, after[m.selected], "edit");
    } else if (on_row && was_stage == MenuStage::Edit && m.stage == MenuStage::Edit &&
               (k == Key::Up || k == Key::Down) &&
               (after[m.selected].live || (m.menu.live_preferences && !m.backend.controls.count(after[m.selected].id)))) {
        log(m.tab, after[m.selected], "live");
    }
}

std::string OSD::ui_selected_id() {
    const auto& m = ui_;
    if (!m.menu_open || m.stage == kestrel_ui::MenuStage::Pick) return "";
    const auto rows = m.rows(kestrel_ui::monotonic_us());
    return m.selected >= 0 && m.selected < (int)rows.size() ? rows[m.selected].id : "";
}

void OSD::ui_to_osd() {
    const auto& m = ui_;
    menu_open = m.menu_open;
    ui_side_ = m.side == 1 ? 1 : 0;
    ui_stage_ = m.stage == kestrel_ui::MenuStage::Pick ? 0 : 1;
    menu_tab = m.tab;
    menu_index = m.selected;
    menu_focus = m.stage == kestrel_ui::MenuStage::Edit ? 2 : 1;
    if (ui_stage_) ui_side_tab_[ui_side_] = m.tab;
    // The channel page, as the model has it: its cursor (0 AUTO, 1 + r the
    // r-th channel by frequency) from the model's.
    const bool chan = menu_open && m.channel_open;
    if (chan && !menu_scan_open) chan_open();
    else if (!chan && menu_scan_open) chan_close();
    if (chan) {
        const gnd::ScanSample& sc = osd_vars.chan_scan;
        if (m.channel_mhz <= 0) menu_scan_sel = 0;
        else for (int r = 0; r < chan_order_n_; r++)
            if (sc.freq_mhz[chan_order_[r]] == m.channel_mhz) menu_scan_sel = r + 1;
    }
    // The trick library, as the model has it.
    const bool lib = menu_open && m.library_open;
    if (lib && !lib_open_) printf("menu: trick library open\n");
    lib_open_ = lib;
    lib_sel_ = m.library_selected;
    lib_t0_us_ = m.library_since_us;
}

void OSD::ui_from_osd() {
    auto& m = ui_;
    if (!menu_open && m.menu_open) {             // closed here (armed)
        m.menu_open = false;
        m.scene = kestrel_ui::SceneMode::Live;
        m.stage = kestrel_ui::MenuStage::Pick;
        ++m.menu_version;
    } else if (menu_open && !m.menu_open) {      // opened here (--menu, a screen mode's question)
        ui_ctl_.open_menu();
        m.side = ui_side_;
        if (ui_stage_) {
            m.stage = kestrel_ui::MenuStage::Browse;
            m.tab = menu_tab;
            m.selected = menu_index;
        }
    }
    if (m.stage == kestrel_ui::MenuStage::Edit && menu_focus != 2) m.stage = kestrel_ui::MenuStage::Browse;
    if (!lib_open_ && m.library_open) { m.library_open = false; ++m.menu_version; }   // closed here
    if (!menu_scan_open && m.channel_open) { m.channel_open = false; ++m.menu_version; }
}

int OSD::take_rec_on_arm(std::string& file) {
    pthread_mutex_lock(&osd_mutex);
    const int ask = rec_ask_;
    file = rec_ask_file_;
    rec_ask_ = 0; rec_ask_file_.clear();
    pthread_mutex_unlock(&osd_mutex);
    return ask;
}

bool OSD::take_stick_key(kestrel_ui::Key& key, bool& repeat) {
    const StickSample sticks = msp_osd.sticks();   // its own lock, not under ours
    pthread_mutex_lock(&osd_mutex);
    const bool enabled = prefs_.stick_menu;
    // The panels prompt_now() shows, by their flags: it is the HUD thread's own.
    const bool ui_open = menu_open || gallery_.active() || cal_run_ || cal_intro_ || !cal_result_.empty() ||
                         screen_confirm_ || sync_confirm_ || usb_storage_.showing();
    const auto act = stick_keys_.update(sticks, enabled, ui_open, get_time_us() / 1000);
    if (act.what == kestrel_ui::StickKeys::What::ThrottleUp && menu_open) {
        ui_.feedback = kestrel_ui::kStickThrottleHint;   // in the row's help, until the next key
        ++ui_.menu_version;
        render_requested = true;
        hud_wake_.poke();
    }
    pthread_mutex_unlock(&osd_mutex);
    if (act.what != kestrel_ui::StickKeys::What::Press) return false;
    key = act.key;
    repeat = act.repeat;
    return true;
}

bool OSD::beep_on(int kind) {
    pthread_mutex_lock(&osd_mutex);
    const int beeps = prefs_.beeps;
    pthread_mutex_unlock(&osd_mutex);
    return kestrel_ui::beep_on(beeps, kind);
}

bool OSD::bind_refused() {
    return kestrel_ui::bind_refused(msp_osd.get_telem(), kestrel_ui::monotonic_us(),
                                    parts_.radio.state().bind_state == gnd::BIND_RUNNING);
}

bool OSD::startup_beep() {
    pthread_mutex_lock(&osd_mutex);
    const bool on = prefs_.startup_beep;
    pthread_mutex_unlock(&osd_mutex);
    return on;
}

int OSD::battery_alarm(uint64_t now_us) {
    // Its own reading of the supply (the ADC, at most every 400 ms): the HUD's
    // is taken only while it draws.
    static platform::SupplyReader supply(bsp::board());
    const int raw_mv = supply.millivolts(now_us / 1000);
    pthread_mutex_lock(&osd_mutex);
    const int cells = prefs_.battery_cells, battery = prefs_.battery, offset = prefs_.voltage_offset_mv, beeps = prefs_.beeps;
    pthread_mutex_unlock(&osd_mutex);
    return battery_alarms_.update(now_us, kestrel_ui::supply_calibrated_mv(raw_mv, offset), cells, battery == 1,
                                  msp_osd.get_telem(), beeps);
}
