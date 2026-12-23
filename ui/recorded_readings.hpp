#pragma once
// The readings a recording keeps (the unified recording's JSON track, and
// the AR9311s' .telemetry.jsonl sidecar until the overlay track replaces it),
// from the state the HUD draws: the same keys on both receivers - the AR9311s'
// whole model (app/recorded_hud.hpp adds its HUD's own), the VRX Pro's
// snapshot built for it (hud/osd_frame.cpp).
#include <algorithm>
#include <memory>
#include <string>

#include "system/recorded_telemetry.hpp"
#include "ui/backend_state.hpp"

namespace kestrel_ui {

inline void record_readings(const ReceiverState& b, uint64_t now, media::TelemetrySample& s) {
    auto& v = s.values;
    auto& text = s.text;
    const auto& f = b.flight;
#define FLIGHT(field) v["flight." #field] = f.field
    FLIGHT(osd_src);FLIGHT(have_cell_v);FLIGHT(cell_v);FLIGHT(have_pack_v);FLIGHT(pack_v);
    FLIGHT(have_amps);FLIGHT(amps);FLIGHT(have_alt);FLIGHT(alt_m);FLIGHT(have_speed);FLIGHT(speed_kmh);
    FLIGHT(have_rssi);FLIGHT(rssi_pct);FLIGHT(have_dbm);FLIGHT(rssi_dbm);FLIGHT(have_lq);FLIGHT(lq_pct);
    FLIGHT(have_timer);FLIGHT(timer_s);FLIGHT(have_mode);FLIGHT(have_pitch);FLIGHT(pitch_deg);FLIGHT(have_roll);FLIGHT(roll_deg);
    FLIGHT(have_batt_pct);FLIGHT(batt_pct);FLIGHT(have_gps);FLIGHT(gps_fix);FLIGHT(sats);FLIGHT(have_pos);FLIGHT(lat);FLIGHT(lon);
    FLIGHT(have_home);FLIGHT(home_dist_m);FLIGHT(home_dir_deg);FLIGHT(arm);
#undef FLIGHT
    text["flight.mode"] = std::string(f.mode, std::find(f.mode, f.mode + sizeof(f.mode), '\0'));
    v["flight.fresh"] = f.stamp_us && now >= f.stamp_us && now - f.stamp_us < 2000000;
#define VRX(field) v["vrx." #field] = b.vrx.field
    VRX(connected);VRX(mcs);VRX(frequency_mhz);VRX(quality_raw);VRX(frequency_raw);VRX(distance_raw);
    VRX(voltage_mv);VRX(cpu_temperature_x100);VRX(rf_temperature_raw);
#undef VRX
    v["vrx.fresh"] = b.vrx.fresh(now);
    v["vrx.link_valid"] = b.vrx.link_valid(now);
#define LINK(field) v["link." #field] = b.link.field
    LINK(distance_m);LINK(bandwidth_step);LINK(air_power_mw);LINK(air_live_dbm);LINK(video_mbps);LINK(link_mbps);
    LINK(standby);LINK(vtx_temperature_valid);LINK(vtx_temperature_c);
#undef LINK
    v["video.width"] = b.video.width;
    v["video.height"] = b.video.height;
    v["video.fps"] = b.video.fps;
    v["video.camera_lines"] = b.video.camera_lines;
    v["video.camera_fps"] = b.video.camera_fps;
    v["video.latency_ms"] = b.video.latency_ms;
    v["video.fresh"] = b.media.video_fresh(now);
    v["osd.fresh"] = b.serial.fresh(now);
    text["fc.variant"] = b.serial.variant;
    text["fc.firmware"] = b.serial.firmware;
    text["vtx.identity"] = b.vtx.identity;
    text["vtx.firmware"] = b.vtx.firmware;
}

}  // namespace kestrel_ui
