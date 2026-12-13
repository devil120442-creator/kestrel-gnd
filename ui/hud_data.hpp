#pragma once
#include "ui/arena.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace kestrel_ui {
// Display-ready input for a passive HUD. No stock packets, timestamps to
// reinterpret, user actions, framebuffer handles, LVGL objects or GL resources.
struct HudPanelData {
    bool visible = false, picked = false, fresh = false, armed = false;
    float shade = 0, rule = 0, block = 0, dim = 1, rail_dim = 1;
    float upper_level = 0, lower_level = 0, state_opacity = 0;
    // The arm wipe (ui/canopy.hpp): the rules are the accent where x <
    // arm_front, in design units; and, while it runs, the left word the
    // front is taking over (state is the new one).
    float arm_front = -60.0f;
    std::string state_old;
    std::string primary = "--", primary_unit, secondary, secondary_unit;
    std::string state, upper_label, lower_label, detail1, detail2;
    // Optional colored final reading, kept separate from the neutral row text.
    std::string detail1_tail, detail2_tail;
    // REC on the ARM line, before the state (the left panel): shown while
    // recording, its dot lit half of each second (rec_dot); or why a
    // recording went off, for 5 s.
    bool recording = false, rec_dot = false;
    // Beside REC, outboard: the WiFi AP on, and Debug on (logs to the card),
    // as icons (ui/status_icons.hpp).
    bool wifi = false, debug = false;
    std::string rec_failed;
    int detail1_alert = 0, detail2_alert = 0, lower_alert = 0, supply_alert = 0; // 0 normal, 1 amber, 2 red
    // The GPS beside the speed (right panel): its satellites ("12", unit "SAT"), or "NO FIX"
    // with no unit; empty with no GPS. gps_alert: gps_sats_alert below.
    std::string gps, gps_unit;
    int gps_alert = 0;
    int primary_alert = 0, upper_alert = 0, state_alert = 0; // 0 normal, 1 warn, 2 crit
    bool primary_blink_dim = false;
};
// The GPS's satellites, by what they are good for (both HUDs colour them so):
//   2 red    no fix, or under kGpsSatsTakeoff: not enough to take off, as Betaflight's GPS
//            rescue asks 8 by default (gps_rescue_min_sats)
//   1 amber  under kGpsSatsGates: enough to fly, not for the AR gates (the 12-10 flight
//            dropped its gates at 10, HDOP 2.8; the steadiest, 12-07's M10, flew on 12 to 18)
//   0        good for the AR gates
constexpr int kGpsSatsTakeoff = 8;
constexpr int kGpsSatsGates = 14;
inline int gps_sats_alert(int fix, int sats) {
    return fix <= 0 || sats < kGpsSatsTakeoff ? 2 : sats < kGpsSatsGates ? 1 : 0;
}
enum class HudMetricId : uint16_t {
    Voltage = 1, Current, Rc, Mcs, FrequencyRaw, ReceiverVoltage, CpuTemperature,
    RfTemperatureRaw, FlightState, FlightMode, FlightTimer, Speed, Altitude,
    FcVariant, FcFirmware, MspFeed, RfState, QualityRaw, DistanceRaw, UiCadence
};
struct HudMetric {
    HudMetricId id = HudMetricId::Voltage;
    bool valid = false, metered = false;
    float level = 0;
    std::string label, value = "--", unit;
    std::vector<std::string> scale; // Display-ready labels, low to high.
};
struct HudData {
    bool enabled = true, details = true, show_status = true;
    int theme = 0;
    int text_scale = 10; // UI Scaling, tenths, 5..20: the HUD's type and geometry alike
    std::string status;
    std::array<HudPanelData, 2> panels;
    bool simulated = false;
    std::vector<HudMetric> metrics;
    // HUD Style ARENA (1) or ARENA FULL (2) in place of the canopy (0): its
    // panels as every receiver words them (ui/arena.hpp), the bars' parts
    // whole segments of arena::bar_segments(text_scale / 10).
    int arena_style = 0;
    std::array<kestrel_ui::arena::Panel, 2> arena_panels;
    const HudMetric* metric(HudMetricId id) const {
        for (const auto& item : metrics) if (item.id == id) return &item;
        return nullptr;
    }
};
} // namespace kestrel_ui
