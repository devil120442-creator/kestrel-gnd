#pragma once
// What both receivers put into each recording's JSON header (the unified
// recording's track 4, dvr/camera_track.cpp; the format's "Track 4" section):
// build, settings, the HUD's preferences, the air unit as it says it is
// (KA_MSG_INFO), the IMU. One call on both receivers (set_recording_header):
// only the board name differs. Asked on the recorder's thread, once a file:
// everything read here is a snapshot any thread may take.
#include <cstdint>
#include <string>

#include <cstdio>

#include "base/settings.hpp"
#include "dvr/camera_track.hpp"
#include "kestrel_gnd_config.h"
#include "motion/imu_stream.hpp"
#include "radio/ar8030_link.hpp"
#include "radio/model.hpp"
#include "third_party/nlohmann/json.hpp"
#include "ui/canopy_slots.hpp"
#include "ui/preferences.hpp"

namespace app {

// readout_us / exposure_us: the sensor's, as the air unit says them (0: not
// said).
inline std::string recording_header(Settings& settings, radio::Model& radio, const char* board,
                                    uint32_t readout_us, uint32_t exposure_us, const std::string& build) {
    using nlohmann::json;
    json h = json::object();
    h["build"] = build;
    // The build's board ("ascent" is every AR9311 receiver's), and the unit's
    // own name, as its device tree gives it ("Skyzone SteadyDigital (AR9311)").
    h["receiver"] = {{"board", board}};
    if (std::FILE* f = std::fopen("/proc/device-tree/model", "rb")) {
        char model[128] = {};
        const size_t n = std::fread(model, 1, sizeof model - 1, f);
        std::fclose(f);
        model[n] = 0;
        if (model[0]) h["receiver"]["model"] = std::string(model);
    }
    // As the MP4 comment has them.
    h["settings"] = "settings:\n" + settings.all_text();
    // The HUD as it was set.
    const kestrel_ui::UiPreferences p = kestrel_ui::load_preferences(settings);
    static const char* const kStyles[] = {"off", "canopy", "arena", "arena_full"};
    json layout = json::object();
    for (int side = 0; side < 2; side++)
        for (int s = 0; s < canopy::kSlots; s++)
            layout[canopy::setting_key(side, canopy::Slot(s))] = canopy::field_id(p.canopy_layout.at(side, canopy::Slot(s)));
    h["hud"] = {{"style", p.hud >= 0 && p.hud <= 3 ? kStyles[p.hud] : "?"}, {"layout", layout},
                {"bf_osd", p.bf_osd}, {"dynamic", p.dynamic}, {"scale", p.ui_scale / 10.0}, {"theme", p.theme},
                {"height", p.hud_height}, {"inset", p.hud_inset}};
    // The air unit: its info's key=value lines (model, sensor, modes, radiofw,
    // run...), its sensor timing, its camera angle.
    const auto unit = radio.air_unit().state();
    const int angle = radio.camera().state().angle ? 180 : 0;
    json air = json::object();
    for (int i = 0; i < unit.info.kv_n; i++) air[unit.info.kv[i].key] = unit.info.kv[i].value;
    air["kestrel"] = unit.info.kestrel;
    air["readout_us"] = readout_us ? json(readout_us) : json();
    air["exposure_us"] = exposure_us ? json(exposure_us) : json();
    air["camera_angle"] = angle;
    h["air"] = air;
    // The IMU: the air unit's camera IMU (its SEI, the GPMF track) when it
    // sends one; the receiver's bias estimate (deg/s in the chip's axes from
    // motion::ImuStream, here rad/s), which the GPMF keeps in.
    const auto st = motion::ImuStream::get().status();
    json imu = json::object();
    imu["source"] = st.live ? json("camera") : json();
    imu["rate_hz"] = st.live ? json(st.rate_hz) : json();
    imu["axes"] = "camera: x right, y down, z forward (OpenCV); chip x' = -x, y' = y, z' = -z, camera angle 180 turns x, y";
    imu["camera_angle"] = angle;
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    imu["bias_rad_s"] = {st.bias_dps[0] * kRad, st.bias_dps[1] * kRad, st.bias_dps[2] * kRad};
    imu["bias_axes"] = "chip";
    h["imu"] = imu;
    return h.dump();
}

// The build line, as each recording's MP4 comment has it.
inline std::string build_line() {
    char b[192];
    snprintf(b, sizeof b, "kestrel-gnd v%s (built %s, git:%s)", KESTREL_GND_VERSION, KESTREL_GND_BUILD_TIME,
             KESTREL_GND_GIT_HASH);
    return b;
}

// Every camera recording's JSON header from now on, on either receiver's
// recorder (StreamRecorder::inbox(), DvrRecorder::instance().inbox()), until
// clear_recording_header. The link and everything passed outlive that.
inline void set_recording_header(dvr::RecInbox& in, Settings& settings, radio::Model& radio, const char* board,
                                 const Ar8030Link& link) {
    in.set_header([&settings, &radio, board, &link, build = build_line()] {
        return recording_header(settings, radio, board, link.air_readout_us(), link.air_exposure_us(), build);
    });
}
inline void clear_recording_header(dvr::RecInbox& in) { in.set_header(nullptr); }

}  // namespace app
