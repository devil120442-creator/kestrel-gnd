#include "ui/controller.hpp"
#include "ui/right_panel_text.hpp"
#include "ui/hud_theme.hpp"
#include <cstdio>
#include "system/gnd/radio.hpp"
#include "system/air/power.hpp"

namespace kestrel_ui {
namespace {
std::string number(float value, const char* format) {
    char text[80]; std::snprintf(text, sizeof(text), format, value); return text;
}
}
std::string Controller::recording_time(uint64_t now) const {
    if (!model_.backend.media.recording || !model_.rec_indicator) return {};
    const auto seconds = was_recording_ && now >= recording_since_ ? (now - recording_since_) / 1000000 : 0;
    char text[24]; std::snprintf(text, sizeof(text), "%u:%02u", unsigned(seconds / 60), unsigned(seconds % 60));
    return text;
}
std::string Controller::recording_text(uint64_t now) const {
    // ALERTS > Recording's SCREEN: no REC drawn without it.
    if (!model_.backend.media.recording || !model_.rec_indicator) return {};
    const auto seconds = was_recording_ && now >= recording_since_ ? (now - recording_since_) / 1000000 : 0;
    char text[40]; canopy::recording_label(text, sizeof(text), unsigned(seconds));
    return text;
}
void Controller::arena_panels(HudData& data, uint64_t now) const {
    const auto& m = model_;
    const auto& v = m.backend.video;
    arena::Input in;
    in.full = data.arena_style == 2;
    in.video_active = video_active(now);
    in.width = v.width; in.height = v.height; in.fps = v.fps;
    in.mbps = in.video_active ? video_mbps_ : 0.0f;
    // This receiver measures the whole way, capture to scan-out (each
    // second's median), and keeps no MAX nor the ground's stages: the bar is
    // the air's part (capture to the first slice here, when the radio knows
    // it) and the ground's (the rest, in decode's colour), or the total.
    in.latency_ms = v.latency_ms;
    in.have_latency_max = false;
    in.to_scanout = true;
    in.have_air = v.air_ms >= 0;
    in.air_ms = v.air_ms;
    in.have_breakdown = in.have_air;
    in.have_stages = false;
    if (in.video_active && v.latency_ms > 0) {
        if (in.have_air) in.bar_ms = {std::min(v.air_ms, v.latency_ms), 0, std::max(0.0f, v.latency_ms - v.air_ms), 0};
        else in.bar_ms[0] = v.latency_ms;
    }
    // The link, as the VRX Pro shows it (hud/hud_arena.cpp): the badge up
    // until kBadgeHoldUs after the last good status, and the radio's own
    // readings as it last gave them on a link (arena_held_), up or not.
    const auto& h = arena_held_;
    in.connected = linked_us_ && now >= linked_us_ && now - linked_us_ < arena::kBadgeHoldUs;
    in.rx_mcs = h.mcs;
    in.quality = h.quality;
    in.have_snr = in.have_gains = in.have_fec = h.radio;
    in.have_rate = h.any;
    in.snr = h.snr; in.gains_cur = h.gains_cur; in.gains_max = h.gains_max; in.fec_error = h.fec_error;
    in.power = h.any ? vtx_power_text(h.air_power_mw, h.air_live_dbm, h.standby) : std::string();
    in.standby = h.any && h.standby;
    in.rx_mbps = h.rx_mbps;
    in.have_band = h.freq_mhz > 0 || h.bw_step >= 0;
    in.freq_mhz = h.freq_mhz; in.bw_step = h.bw_step;
    const auto& th = hud_theme_at(m.theme);
    auto view = arena::view(in, {{th.data[0], th.data[1], th.data[2]}, {th.accent[0], th.accent[1], th.accent[2]}});
    // The bars in whole segments, as they are drawn at this scale: a reading
    // that moves within one draws nothing new.
    const int total = arena::bar_segments(m.ui_scale / 10.0f);
    for (auto* panel : {&view.left, &view.right})
        for (auto& bar : panel->bars) {
            const auto counts = arena::segments(bar, total);
            for (size_t i = 0; i < bar.parts.size(); ++i)
                bar.parts[i].value = counts[i] > 0 ? std::min(1.0f, (counts[i] + 0.25f) / total) : 0.0f;
        }
    data.arena_panels = {std::move(view.left), std::move(view.right)};
}
std::string Controller::left_state(uint64_t now) const {
    // The last state heard, stale or not (shown_arm_state), as on the VRX Pro.
    const auto& f = model_.backend.flight;
    const int arm = shown_arm_state();
    if (arm == 0) return "DISARMED";
    if (arm != 1) return {};
    // ARMED long enough to be read, then the flight timer (hud/hud_canopy.cpp's kArmedHoldUs).
    if (f.have_timer && now >= armed_since_ && now - armed_since_ >= 1800000) {
        char text[24]; std::snprintf(text, sizeof(text), "%d'%02d\"", f.timer_s / 60, f.timer_s % 60); return text;
    }
    return "ARMED";
}
HudData Controller::hud_data(uint64_t now,bool recording_snapshot) const {
    const auto& m = model_;
    if(!recording_snapshot && m.scene==SceneMode::GalleryPlayback) {
        auto data=m.backend.playback_hud?*m.backend.playback_hud:HudData{};
        data.enabled=m.hud_visible();data.show_status=false;
        data.theme=m.theme;data.text_scale=m.ui_scale;data.placement=m.hud_placement();
        return data;
    }
    const auto& t = m.backend.vrx;
    const auto& f = m.backend.flight;
    const bool fresh = f.stamp_us && now >= f.stamp_us && now - f.stamp_us < 2000000;
    // The canopy's readings as last heard: through a loss they stay, dimmed
    // once stale (p.fresh), as on the VRX Pro, whose IDLE panels hold the last
    // reading (hud/hud_canopy.cpp). So does the arm state (shown_arm_state),
    // as the VRX Pro draws it; the alarms still need them fresh.
    const bool flight_heard = f.stamp_us != 0;
    HudData data;
    data.text_scale=m.ui_scale; data.placement=m.hud_placement();
    data.enabled = recording_snapshot || (m.hud_visible() && (m.show_hud || m.menu_open)); data.theme = m.theme; data.simulated = m.simulated;
    if (!data.enabled) { data.show_status = false; return data; }
    data.show_status = m.show_status(now); data.status = m.status(now);
    auto visual = m.visual;
    if (!visual.visible && m.menu_open && !recording_snapshot) {
        visual.visible = true; visual.rule = visual.shade = visual.block = 1;
        visual.idle_dim = visual.rail_dim = 0.65f;
    }
    for (int side = 0; side < 2; ++side) {
        auto& p = data.panels[side];
        p.visible = visual.visible && (recording_snapshot || m.show_hud || m.menu_open); p.fresh = fresh;
        p.picked = !recording_snapshot && m.menu_open && m.stage == MenuStage::Pick && m.side == side;
        p.shade = visual.shade; p.rule = visual.rule; p.block = visual.block;
        p.dim = visual.idle_dim; p.rail_dim = visual.rail_dim;
    }
    auto& left = data.panels[0]; auto& right = data.panels[1];
    // Armed colours both canopies' rules, as on the VRX Pro (hud_canopy.cpp);
    // only the left one says ARMED.
    left.armed = right.armed = shown_arm_state() == 1;
    // The spots (ui/canopy_slots.hpp) from this receiver's readings: the
    // layout picks what each one shows. As last heard, dimmed once stale.
    canopy::Readings r;
    r.fc_fresh = fresh;
    r.per_cell = m.per_cell;
    r.have_cell_v = flight_heard && f.have_cell_v; r.cell_v = f.cell_v;
    r.have_pack_v = flight_heard && f.have_pack_v; r.pack_v = f.pack_v;
    r.have_amps = flight_heard && f.have_amps; r.amps = f.amps;
    r.have_speed = flight_heard && f.have_speed; r.speed_kmh = f.speed_kmh;
    r.have_alt = flight_heard && f.have_alt; r.alt_m = f.alt_m;
    r.have_lq = flight_heard && f.have_lq; r.lq_pct = f.lq_pct;
    r.have_rssi = flight_heard && f.have_rssi; r.rssi_pct = f.rssi_pct;
    r.have_dbm = flight_heard && f.have_dbm; r.rssi_dbm = f.rssi_dbm;
    r.have_batt_pct = flight_heard && f.have_batt_pct; r.batt_pct = f.batt_pct;
    r.have_gps = flight_heard && f.have_gps; r.sats = f.sats;
    r.have_timer = flight_heard && f.have_timer; r.timer_s = f.timer_s;
    r.have_mode = flight_heard && f.have_mode;
    if (r.have_mode) r.mode.assign(f.mode, std::find(f.mode, f.mode + sizeof(f.mode), '\0'));
    if (r.have_cell_v) { r.cell_level = cell_level(f.cell_v); r.sag_level = sag_.level(f.cell_v); }
    left.recording = !recording_time(now).empty();   // ALERTS > Recording's SCREEN
    left.rec_direct = left.recording && m.backend.media.recording_direct;
    left.wifi = m.backend.wifi_ap;
    left.debug = m.debug && m.menu.hud.card_logs;   // only where Debug is offered
    left.rec_dot = left.recording && (!was_recording_ || now < recording_since_ || (now - recording_since_) / 500000 % 2 == 0);
    {
        const auto& media = m.backend.media;
        if (!media.recording && !media.recording_failure.empty() && now >= media.recording_failure_us &&
            now - media.recording_failure_us < 5000000) left.rec_failed = media.recording_failure;
    }
    left.state = left_state(now);
    left.state_opacity = 1;
    {
        // The arm wipe (ui/canopy.hpp): both rules take the accent up to the
        // front; the left word is the new one behind it, the old one ahead.
        const bool wiping = wipe_since_ && now >= wipe_since_ && now - wipe_since_ < uint64_t(canopy::kArmWipeUs);
        const float wipe = wiping ? float(now - wipe_since_) / canopy::kArmWipeUs : 1.0f;
        left.arm_front = right.arm_front = canopy::arm_front(left.armed, wipe);
        if (wiping) left.state_old = state_old_;
    }
    // ALERTS > AIR UNIT > Battery's SCREEN (ui/hud_battery.hpp); the vector HUD has no canopy to warn on.
    const int batt_alert = pack_alert(m.hud_warnings && m.hud_style != "vector", fresh, f.batt_alert);
    if (batt_alert > 0) {
        r.batt_alert = batt_alert;
        r.batt_blink = left.primary_blink_dim = pack_blink_dim(batt_alert, now);
        // In turns from when it began, after ARMED's hold (Controller::tick).
        if (const char* warning = warn_since_ ? pack_warning(batt_alert, !left.state.empty(), now, warn_since_) : nullptr) {
            left.state = warning; left.state_old.clear();   // a warning holds the slot as it is
            left.state_alert = batt_alert;
        }
    }
    const auto& link = m.backend.link;
    const bool linked = t.link_valid(now);
    r.dist_m = linked ? link.distance_m : -1;
    r.snr_db = linked && link.radio_valid ? std::max(0.0f, link.snr_db) : -1.0f;
    // The VRX Pro's thresholds and words (ui/canopy.hpp).
    r.have_vrx_temp = t.local_fresh(now) && t.cpu_temperature_x100 != Telemetry::unavailable;
    r.vrx_temp_c = t.cpu_temperature_x100 / 100.0f;
    // Local hardware readings may be absent independently of the RF link.
    const int v_mv = m.calibrated_voltage_mv();
    if (t.local_fresh(now) && v_mv > 0) r.vrx_volts = v_mv / 1000.0f;
    // Its own TX power (the uplink) as the radio pushes it, on the VRX's stock scale.
    if (const int dbm = link.gnd_live_dbm; dbm > 0) {
        const int mw = ar_pwr_mw_from_dbm(dbm);
        r.vrx_pwr = mw >= 1000 ? number(mw / 1000.0f, "%.1fW") : std::to_string(mw) + "mW";
    }
    // The pack the user set (Battery Type, Battery Cells), else the cells
    // inferred; ALERTS > GROUND UNIT > Battery's SCREEN.
    if (t.local_fresh(now) && m.supply_warning) r.supply_alert = std::max(0, supply_alert(v_mv, m.battery_cells, m.battery == 1));
    const auto rc = m.rc_signal(now);
    r.rc_label = rc.label(); r.have_rc = rc.source != RcSource::Unavailable; r.rc_level = rc.level();
    if (linked && link.standby) { right.state = "STANDBY"; right.state_opacity = 1; }
    if (visual.mark > 0) { right.state = "IDLE"; right.state_opacity = visual.mark; }
    // The air unit near its heat protection, or its camera off for it (no
    // picture, so IDLE too): in that slot, red (ui/canopy.hpp). Armed, an
    // fpvOS air unit keeps its camera on: VTX HOT alone, as for a stock one.
    const bool cuts_camera = link.vtx_fpvos && !right.armed;
    if (const char* heat = linked && heat_since_ ? canopy::vtx_heat_warning(link.vtx_temperature_valid, link.vtx_temperature_c,
                                                       link.vtx_camera_hot, cuts_camera, now, heat_since_) : nullptr) {
        right.state = heat; right.state_opacity = 1; right.state_alert = 2;
    }
    r.link_warn = warning_.level();
    // The VIDEO track is the range left, the warning's own blocks (as on the
    // VRX Pro), not the MCS rung; through a loss, the last reading until the
    // link hold runs out (hud/osd_frame.cpp), red from the frozen picture.
    {
        const auto& h = arena_held_;
        r.range_norm = link_held(now) && h.any
            ? gnd::link_range(true, h.mcs, h.bw_step, h.air_power_mw, h.air_live_dbm).norm : 0.0f;
    }
    // The air unit's row holds its last channel, width, power and temperature
    // through a loss, as the VRX Pro's (hud/osd_frame.cpp reads them from the
    // radio whether linked or not): the last reading is worth more than a
    // blank. The rates, SNR and distance need the link.
    const bool frequency_valid = t.frequency_mhz > 0 || t.frequency_raw != Telemetry::unavailable;
    const std::string frequency = t.frequency_mhz > 0 ? std::to_string(t.frequency_mhz) + " MHz" : std::to_string(t.frequency_raw);
    // The air unit's row and this receiver's, in every receiver's words (ui/right_panel_text.hpp).
    // Live while linked; through a loss, as last heard (ReceiverControls::update).
    LinkDetails::Held held = link.held;
    if (linked)
        held = {link.bandwidth_step, link.air_power_mw, link.air_live_dbm, link.standby,
                link.vtx_temperature_valid, link.vtx_temperature_c};
    const bool heard = held.bw_step >= 0 || held.air_power_mw > 0;
    const bool have_temp = held.temperature_valid;
    const VtxLine vtx = vtx_line(frequency_valid ? t.frequency_mhz : 0, heard ? held.bw_step : -1,
                                 heard ? vtx_power_text(held.air_power_mw, held.air_live_dbm, held.standby) : std::string(),
                                 have_temp, held.temperature_c);
    r.vtx_head = vtx.head; r.vtx_temp = vtx.temp;
    r.vtx_temp_alert = have_temp ? canopy::temperature_alert(held.temperature_c) : 0;
    // The rates and latency as the VRX Pro's (hud/hud_canopy.cpp): the
    // video's while pictures come, the link's while it is up, and the
    // picture's size as last decoded.
    const auto& v = m.backend.video;
    const bool active = video_active(now);
    // The mode's rate only while pictures arrive: none once a second has
    // passed without one, as on the VRX Pro (hud/hud_canopy.cpp).
    const ShownMode mode = shown_mode(v.camera_lines, v.camera_fps, int(v.height), int(v.fps),
                                      v.stamp_us && now - v.stamp_us < 1000000);
    r.rate_line = rate_line(active ? video_mbps_ : 0, linked ? link.link_mbps : 0,
                              // Each slice's, top first, when timed so (the VRX Pro's
                              // too): a whole picture's lower rows are lit later.
                              active && v.latency_ms >= 0 ? float(v.latency_ms) : -1,
                              active ? v.slice_ms.data() : nullptr, active ? v.nslices : 0,
                              mode.height, mode.fps);
    figure_hold_.apply(r, now);
    const auto spots = canopy::content(m.canopy_layout, r);
    left.content = spots[0]; right.content = spots[1];
    // ARENA in place of the canopy, as on the VRX Pro (hud_arena.cpp).
    if ((data.arena_style = m.arena_style())) {
        for (auto& p : data.panels) p.visible = false;
        arena_panels(data, now);
    }
    // Renderer-neutral, display-ready instruments. The passive View never
    // infers units, cell count, capacity, signal source or telemetry freshness.
    auto add = [&](HudMetricId id, const char* label, bool valid, std::string value, const char* unit = "") -> HudMetric& {
        data.metrics.push_back({id, valid, false, 0, label, valid ? std::move(value) : "--", unit, {}});
        return data.metrics.back();
    };
    const bool pack = fresh && f.have_pack_v;
    const bool cell = fresh && f.have_cell_v;
    const float voltage = pack ? f.pack_v : f.cell_v;
    auto& volts = add(HudMetricId::Voltage, pack ? "PACK" : cell ? "CELL" : "PACK", pack || cell, number(voltage, "%.2f"), "V");
    volts.metered = true; volts.level = (pack || cell) ? std::clamp(voltage / (pack ? 30.0f : 5.0f), 0.0f, 1.0f) : 0;
    volts.scale = pack || !cell ? std::vector<std::string>{"0", "10", "20", "30"} : std::vector<std::string>{"0", "1", "2", "3", "4", "5"};
    add(HudMetricId::Current, "CURRENT", fresh && f.have_amps, number(f.amps, "%.2f"), "A");
    auto& signal = add(HudMetricId::Rc, rc.label(), rc.source != RcSource::Unavailable, std::to_string(rc.percent), "%");
    signal.metered = true; signal.level = rc.level(); signal.scale = {"0", "25", "50", "75", "100"};
    // t.mcs is the radio's index; the MCS it names is two under it (ar_mcs_label).
    auto& video = add(HudMetricId::Mcs, "VIDEO MCS", t.link_valid(now) && t.mcs >= 0, std::to_string(ar_mcs_label(t.mcs)));
    video.metered = true; video.level = r.range_norm;
    add(HudMetricId::FrequencyRaw, t.frequency_mhz > 0 ? "FREQUENCY" : "FREQ RAW", frequency_valid, frequency);
    add(HudMetricId::ReceiverVoltage, "RX SUPPLY", t.local_fresh(now) && v_mv > 0, number(v_mv / 1000.0f, "%.2f"), "V");
    add(HudMetricId::CpuTemperature, "VRX CPU", t.local_fresh(now) && t.cpu_temperature_x100 != Telemetry::unavailable, number(t.cpu_temperature_x100 / 100.0f, "%.0f"), "C");
    add(HudMetricId::RfTemperatureRaw, "RF TEMP RAW", t.fresh(now) && t.rf_temperature_raw != Telemetry::unavailable, std::to_string(t.rf_temperature_raw));
    add(HudMetricId::FlightState, "FC STATE", fresh && f.arm >= 0, f.arm == 1 ? "ARMED" : "DISARMED");
    add(HudMetricId::FlightMode, "MODE", fresh && f.have_mode, std::string(f.mode, std::find(f.mode, f.mode + sizeof(f.mode), '\0')));
    add(HudMetricId::FlightTimer, "FLIGHT TIMER", fresh && f.have_timer, std::to_string(f.timer_s), "s");
    add(HudMetricId::Speed, "SPEED", fresh && f.have_speed, number(f.speed_kmh, "%.0f"), "km/h");
    add(HudMetricId::Altitude, "ALTITUDE", fresh && f.have_alt, number(f.alt_m, "%.1f"), "m");
    add(HudMetricId::FcVariant, "FC", m.backend.serial.fresh(now) && !m.backend.serial.variant.empty(), m.backend.serial.variant);
    add(HudMetricId::FcFirmware, "FC FW", m.backend.serial.fresh(now) && !m.backend.serial.firmware.empty(), m.backend.serial.firmware);
    add(HudMetricId::MspFeed, "MSP FEED", m.backend.serial.fresh(now), "ACTIVE");
    add(HudMetricId::RfState, "RECEIVER LINK", t.fresh(now), t.link_valid(now) ? "RF CONNECTED" : m.status(now));
    add(HudMetricId::QualityRaw, "QUALITY RAW", t.link_valid(now) && t.quality_raw != Telemetry::unavailable, std::to_string(t.quality_raw));
    add(HudMetricId::DistanceRaw, "DISTANCE RAW", t.link_valid(now) && t.distance_raw != Telemetry::unavailable, std::to_string(t.distance_raw));
    add(HudMetricId::UiCadence, "UI LIMIT", true, std::to_string(m.fps), "Hz");
    return data;
}
} // namespace kestrel_ui
