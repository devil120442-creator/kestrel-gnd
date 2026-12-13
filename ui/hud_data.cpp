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
    const auto& t = m.backend.vrx;
    const auto& link = m.backend.link;
    const auto& v = m.backend.video;
    arena::Input in;
    in.full = data.arena_style == 2;
    in.video_active = v.stamp_us && now >= v.stamp_us && now - v.stamp_us < 2000000;
    in.width = v.width; in.height = v.height; in.fps = v.fps;
    in.mbps = link.video_mbps;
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
    // The link: the radio's own readings, only while it is up.
    in.connected = t.link_valid(now);
    in.rx_mcs = in.connected ? t.mcs : -1;
    in.quality = in.connected ? link_quality_ : 0;
    const bool radio = in.connected && link.radio_valid;
    in.have_snr = in.have_gains = in.have_fec = radio;
    in.snr = link.snr_db; in.gains_cur = link.gains_cur; in.gains_max = link.gains_max; in.fec_error = link.fec_error;
    in.power = in.connected ? vtx_power_text(link.air_power_mw, link.air_live_dbm, link.standby) : std::string();
    in.standby = in.connected && link.standby;
    in.have_rate = in.connected;
    in.rx_mbps = link.link_mbps;
    in.have_band = in.connected && (t.frequency_mhz > 0 || link.bandwidth_step >= 0);
    in.freq_mhz = t.frequency_mhz; in.bw_step = link.bandwidth_step;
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
    const auto& f = model_.backend.flight;
    const bool fresh = f.stamp_us && now >= f.stamp_us && now - f.stamp_us < 2000000;
    if (fresh && f.arm == 0) return "DISARMED";
    if (!fresh || f.arm != 1) return {};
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
        data.theme=m.theme;data.text_scale=m.ui_scale;data.details=m.show_details;
        return data;
    }
    const auto& t = m.backend.vrx;
    const auto& f = m.backend.flight;
    const bool fresh = f.stamp_us && now >= f.stamp_us && now - f.stamp_us < 2000000;
    HudData data;
    data.text_scale=m.ui_scale;
    data.enabled = recording_snapshot || (m.hud_visible() && (m.show_hud || m.menu_open)); data.details = m.show_details; data.theme = m.theme; data.simulated = m.simulated;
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
    left.armed = right.armed = fresh && f.arm == 1;
    const bool use_cell = m.per_cell && f.have_cell_v;
    left.upper_label = "CELL";
    left.lower_label = "SAG";
    if (fresh && (use_cell || f.have_pack_v)) {
        left.primary = number(use_cell ? f.cell_v : f.pack_v, "%.2f"); left.primary_unit = "V";
    }
    if (fresh && f.have_amps) { left.secondary = number(f.amps, "%.1f"); left.secondary_unit = "A"; }
    left.recording = !recording_time(now).empty();   // ALERTS > Recording's SCREEN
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
    if (fresh && f.have_cell_v) {
        left.upper_level = cell_level(f.cell_v);
        left.lower_level = sag_.level(f.cell_v);
    }
    // ALERTS > AIR UNIT > Battery's SCREEN (ui/hud_battery.hpp); the vector HUD has no canopy to warn on.
    const int batt_alert = pack_alert(m.hud_warnings && m.hud_style != "vector", fresh, f.batt_alert);
    if (batt_alert > 0) {
        left.primary_alert = batt_alert;
        left.upper_alert = batt_alert;
        left.primary_blink_dim = pack_blink_dim(batt_alert, now);
        if (f.have_cell_v) left.upper_level = std::max(kWarnedCellLevel, left.upper_level);
        if (const char* warning = pack_warning(batt_alert, !left.state.empty(), now)) {
            left.state = warning; left.state_old.clear();   // a warning holds the slot as it is
            left.state_alert = batt_alert;
        }
    }
    // The rows read as on the VRX Pro's canopy (hud/hud_canopy.cpp): what is
    // known, nothing in place of what is not.
    const bool have_mode = fresh && f.have_mode;
    left.detail1 = std::string("\xee\x80\x80   ") +
        (have_mode ? std::string(f.mode, std::find(f.mode, f.mode + sizeof(f.mode), '\0')) : std::string());
    const auto& link = m.backend.link;
    const bool linked = t.link_valid(now);
    const int distance = linked ? link.distance_m : -1;
    if (distance >= 0) left.detail1 += std::string(have_mode ? "  • " : "• ") + "\xee\x80\x82 " + (distance >= 1000 ? number(distance / 1000.0f, "%.2fkm") : std::to_string(distance) + "m");
    const bool temperature = t.local_fresh(now) && t.cpu_temperature_x100 != Telemetry::unavailable;
    // The VRX Pro's thresholds and words (ui/canopy.hpp).
    const auto temperature_alert = canopy::temperature_alert;
    left.detail2 = "\xee\x80\x81   " + (temperature ? number(t.cpu_temperature_x100 / 100.0f, "%.0fC") : "--C");
    left.detail2_alert = temperature ? temperature_alert(t.cpu_temperature_x100 / 100.0f) : 0;
    // Local hardware readings may be absent independently of the RF link.
    const int v_mv = m.calibrated_voltage_mv();
    left.detail2_tail = t.local_fresh(now) && v_mv > 0 ? "   " + number(v_mv / 1000.0f, "%.1fV") : std::string();
    // Its own TX power (the uplink) as the radio pushes it, after the
    // temperature, as on the VRX Pro (hud_canopy.cpp), on the VRX's stock scale.
    if (const int dbm = link.gnd_live_dbm; dbm > 0) {
        const int mw = ar_pwr_mw_from_dbm(dbm);
        left.detail2_tail = (mw >= 1000 ? number(mw / 1000.0f, " \xe2\x80\xa2 %.1fW") : " \xe2\x80\xa2 " + std::to_string(mw) + "mW") + left.detail2_tail;
    }
    // The pack the user set (Battery Type, Battery Cells), else the cells
    // inferred; ALERTS > GROUND UNIT > Battery's SCREEN.
    if (t.local_fresh(now) && m.supply_warning) left.supply_alert = std::max(0, supply_alert(v_mv, m.battery_cells, m.battery == 1));
    const auto rc = m.rc_signal(now);
    right.upper_label = rc.label(); right.upper_level = rc.level(); right.lower_label = "VIDEO";
    if (fresh && f.have_speed) { right.primary = number(f.speed_kmh, "%.0f"); right.primary_unit = "km/h"; }
    // The GPS's satellites beside its speed, as the canopy shows them (gps_sats_alert).
    if (fresh && f.have_gps) {
        right.gps_alert = gps_sats_alert(f.gps_fix, f.sats);
        if (f.gps_fix <= 0) right.gps = "NO FIX";
        else { right.gps = std::to_string(f.sats); right.gps_unit = "SAT"; }
    }
    if (distance >= 0) { right.secondary = std::to_string(distance); right.secondary_unit = "m"; }
    if (linked && link.standby) { right.state = "STANDBY"; right.state_opacity = 1; }
    if (visual.mark > 0) { right.state = "IDLE"; right.state_opacity = visual.mark; }
    right.lower_alert = warning_.level();
    // The VIDEO track is the range left, the warning's own blocks (as on the
    // VRX Pro), not the MCS rung.
    right.lower_level = m.link_range(now).norm;
    const bool frequency_valid = t.link_valid(now) && (t.frequency_mhz > 0 || t.frequency_raw != Telemetry::unavailable);
    const std::string frequency = t.frequency_mhz > 0 ? std::to_string(t.frequency_mhz) + " MHz" : std::to_string(t.frequency_raw);
    // The air unit's row and this receiver's, in every receiver's words (ui/right_panel_text.hpp).
    const bool have_temp = linked && link.vtx_temperature_valid;
    const VtxLine vtx = vtx_line(frequency_valid ? t.frequency_mhz : 0, linked ? link.bandwidth_step : -1,
                                 linked ? vtx_power_text(link.air_power_mw, link.air_live_dbm, link.standby) : std::string(),
                                 have_temp, link.vtx_temperature_c);
    right.detail1 = vtx.head;
    right.detail1_tail = vtx.temp + "   \xee\x80\x80";
    right.detail1_alert = have_temp ? temperature_alert(link.vtx_temperature_c) : 0;
    const auto& v = m.backend.video;
    const bool video_fresh = v.stamp_us && now >= v.stamp_us && now - v.stamp_us < 2000000;
    right.detail2 = rate_line(linked ? link.video_mbps : 0, linked ? link.link_mbps : 0,
                              video_fresh && v.latency_ms >= 0 ? float(v.latency_ms) : -1, nullptr, 0,
                              video_fresh ? int(v.height) : 0, int(v.fps)) + "   \xee\x80\x81";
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
    video.metered = true; video.level = right.lower_level;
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
