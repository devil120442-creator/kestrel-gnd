#pragma once
// The right panel's two bottom rows in words, as every receiver shows them
// (the VRX Pro's canopy in hud/hud_canopy.cpp, the AR9311s' in
// ui/hud_data.cpp): the air unit's ("VTX 5800@20MHz • 200mW (A) • 48C") and
// this receiver's ("11.2/44.9Mbps • 23ms • 1080p60"). Each engine draws them
// its own way; the words are these.
#include "system/air/power.hpp"
#include "system/gnd/radio.hpp"
#include "ui/canopy.hpp"
#include <cstdio>
#include <string>

namespace kestrel_ui {
// The air unit's TX power: what it says it transmits at (an Open8030 air
// radio's live dBm), else what it was set to (cmd 0x22) - and an air unit in
// standby that says nothing is at kestrel-air's standby level, 13 dBm. "(A)":
// AUTO, capped at the level shown. Empty: no level set yet.
inline std::string vtx_power_text(int set_mw, int live_dbm, bool standby) {
    if (set_mw <= 0) return {};
    const ar_pwr_level& level = kArPwrLevels[ar_pwr_index(set_mw)];
    int mw = level.automode ? level.mw - 1 : level.mw;   // 501 (AUTO, cap 500): 500
    if (live_dbm > 0) mw = ar_air_mw_from_dbm(live_dbm);
    else if (standby) mw = ar_air_mw_from_dbm(13);
    char out[24];
    if (mw >= 1000) std::snprintf(out, sizeof(out), "%.1fW%s", mw / 1000.0f, level.automode ? " (A)" : "");
    else std::snprintf(out, sizeof(out), "%dmW%s", mw, level.automode ? " (A)" : "");
    return out;
}

// The air unit's row: the channel and how wide the link is on it, its power,
// its temperature. `head` is all before the temperature, its separator
// included, so an engine can colour the temperature on its own (it is drawn
// last, right-aligned); `temp` empty: none. Both empty: nothing known.
struct VtxLine { std::string head, temp; };
// freq_mhz 0: not known; bw_step -1: width not known (the frequency alone).
inline VtxLine vtx_line(int freq_mhz, int bw_step, const std::string& power, bool temp_valid, float temp_c) {
    std::string freq;
    if (freq_mhz > 0)
        freq = std::to_string(freq_mhz) + (bw_step >= 0 && bw_step < 6 ? std::string("@") + gnd::bw_step_label(bw_step) : "") + "MHz";
    std::string lead = !freq.empty() && !power.empty() ? "VTX " + freq + " \xE2\x80\xA2 " + power :
                       !freq.empty() ? "VTX " + freq : !power.empty() ? "VTX " + power : std::string();
    VtxLine line;
    if (temp_valid) {
        char t[16]; std::snprintf(t, sizeof(t), "%.0fC", temp_c);
        line.temp = t;
        line.head = lead.empty() ? std::string("VTX ") : lead + " \xE2\x80\xA2 ";
    } else line.head = lead;
    return line;
}

// This receiver's row: rate, latency, then mode - the mode at the right end,
// which never moves, so the row does not slide as the figures gain or lose a
// digit. video_mbps what the video spends, link_mbps what the link carries now
// (0: not known; "11.2/44.9Mbps" is the headroom); latency_ms < 0 not known,
// or each slice's top first when there are two or more ("23|27ms"); height 0
// no picture, fps the camera's rate (shown_mode; snapped to a camera's where
// it was measured).
// A picture's height as its video mode is named: 1080p120 is 1044 lines
// (sky::kFpvModes), and a decoder may round 1080 up to 1088.
inline int mode_lines(int height) { return height == 1044 || height == 1048 || height == 1088 ? 1080 : height; }
// What the row names: the camera's video mode, not what the screen makes of it
// (120 pictures a second are 60 on a 60 Hz screen; a 4:3 picture's black sides
// can cost it rows). Measured where the stream does not say, and no rate while
// no pictures arrive.
struct ShownMode { int height = 0, fps = 0; };
inline ShownMode shown_mode(int camera_lines, int camera_fps, int height, int measured_fps, bool arriving) {
    ShownMode m{height, arriving ? measured_fps : 0};
    if (height > 0 && camera_lines > 0) m.height = camera_lines;
    if (arriving && camera_fps > 0) m.fps = camera_fps;
    return m;
}
// The line itself.
inline std::string rate_line(float video_mbps, float link_mbps, float latency_ms, const float* slice_ms, int slices,
                             int height, int fps) {
    char rate[32] = "--", lat[48] = "--", mode[24] = "--";
    if (video_mbps > 0.05f && link_mbps > 0.05f) std::snprintf(rate, sizeof(rate), "%.1f/%.1fMbps", video_mbps, link_mbps);
    else if (video_mbps > 0.05f) std::snprintf(rate, sizeof(rate), "%.1fMbps", video_mbps);
    if (slices >= 2 && slice_ms) {
        int o = 0;
        for (int s = 0; s < slices && o < int(sizeof(lat)) - 8; s++)
            o += std::snprintf(lat + o, sizeof(lat) - size_t(o), s ? "|%.0f" : "%.0f", slice_ms[s]);
        std::snprintf(lat + o, sizeof(lat) - size_t(o), "ms");
    } else if (latency_ms >= 0) std::snprintf(lat, sizeof(lat), "%.0fms", latency_ms);
    const int f = canopy::snapped_fps(fps);
    if (height > 0 && f > 0) std::snprintf(mode, sizeof(mode), "%dp%d", mode_lines(height), f);
    else if (height > 0) std::snprintf(mode, sizeof(mode), "%dp", mode_lines(height));
    return std::string(rate) + " \xE2\x80\xA2 " + lat + " \xE2\x80\xA2 " + mode;
}
} // namespace kestrel_ui
