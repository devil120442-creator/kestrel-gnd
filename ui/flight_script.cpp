#include "ui/flight_script.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace kestrel_ui {
namespace {
bool hex_bytes(const std::string& hex, std::vector<uint8_t>& out) {
    out.clear();
    if (hex == "-") return true;   // an empty payload
    if (hex.size() % 2) return false;
    for (size_t i = 0; i < hex.size(); i += 2) {
        char pair[3] = {hex[i], hex[i + 1], 0}, *end = nullptr;
        const long v = std::strtol(pair, &end, 16);
        if (end != pair + 2) return false;
        out.push_back(uint8_t(v));
    }
    return true;
}
}  // namespace

bool FlightScript::load(const std::string& path, std::string& error) {
    std::ifstream in(path);
    if (!in) { error = "cannot open " + path; return false; }
    events.clear(); source.clear();
    std::string line;
    size_t n = 0;
    uint64_t last = 0;
    while (std::getline(in, line)) {
        ++n;
        if (line.empty()) continue;
        if (line[0] == '#') { source += line.substr(line.size() > 1 && line[1] == ' ' ? 2 : 1) + "\n"; continue; }
        std::istringstream s(line);
        Event e; std::string kind;
        s >> kind >> e.us;
        bool ok = !s.fail() && kind.size() == 1;
        if (ok) e.kind = kind[0];
        if (ok && e.kind == 'm') {
            unsigned f = 0; std::string hex;
            s >> f >> hex;
            ok = !s.fail() && f <= 0xffff && hex_bytes(hex, e.payload);
            e.function = uint16_t(f);
        } else if (ok && e.kind == 'v') {
            s >> e.key >> e.value;
            ok = !s.fail();
        } else if (ok && e.kind == 's') {
            s >> e.key;
            ok = !s.fail();
            std::getline(s >> std::ws, e.text);
        } else ok = false;
        if (!ok) { error = path + " line " + std::to_string(n) + ": not an event"; return false; }
        if (e.us < last) e.us = last;   // a late MSP stamp: kept in order
        last = e.us;
        events.push_back(std::move(e));
    }
    if (events.empty()) { error = path + ": no events"; return false; }
    return true;
}

void apply_reading(ReceiverState& b, const std::string& key, double value) {
    // The keys record_readings (ui/recorded_readings.hpp) writes, each as its field's type.
#define SET(name, field) if (key == name) { field = static_cast<decltype(field)>(value); return; }
    SET("vrx.connected", b.vrx.connected) SET("vrx.mcs", b.vrx.mcs) SET("vrx.frequency_mhz", b.vrx.frequency_mhz)
    SET("vrx.quality_raw", b.vrx.quality_raw) SET("vrx.frequency_raw", b.vrx.frequency_raw)
    SET("vrx.distance_raw", b.vrx.distance_raw) SET("vrx.voltage_mv", b.vrx.voltage_mv)
    SET("vrx.cpu_temperature_x100", b.vrx.cpu_temperature_x100) SET("vrx.rf_temperature_raw", b.vrx.rf_temperature_raw)
    SET("link.distance_m", b.link.distance_m) SET("link.bandwidth_step", b.link.bandwidth_step)
    SET("link.air_power_mw", b.link.air_power_mw) SET("link.air_live_dbm", b.link.air_live_dbm)
    SET("link.video_mbps", b.link.video_mbps) SET("link.link_mbps", b.link.link_mbps)
    SET("link.standby", b.link.standby) SET("link.vtx_temperature_valid", b.link.vtx_temperature_valid)
    SET("link.vtx_temperature_c", b.link.vtx_temperature_c)
    SET("video.width", b.video.width) SET("video.height", b.video.height) SET("video.fps", b.video.fps)
    SET("video.camera_lines", b.video.camera_lines) SET("video.camera_fps", b.video.camera_fps)
    SET("video.latency_ms", b.video.latency_ms)
#undef SET
}

void FlightReplay::step(uint64_t t, uint64_t now, const MspSink& msp, ReceiverState& b) {
    const uint64_t until = script_.start_us() + t;
    const auto& ev = script_.events;
    for (; next_ < ev.size() && ev[next_].us <= until; ++next_) {
        const auto& e = ev[next_];
        if (e.kind == 'm') {
            if (msp) msp(e.function, e.payload.data(), e.payload.size());
        } else if (e.kind == 'v') {
            apply_reading(b, e.key, e.value);
            latest_[e.key] = e.value;
            if (!e.key.compare(0, 4, "vrx.") || !e.key.compare(0, 5, "link.")) heard_link_ = true;
            if (!e.key.compare(0, 6, "video.")) heard_video_ = true;
        }
    }
    stamp(b, now);
}

void FlightReplay::stamp(ReceiverState& b, uint64_t now) const {
    // As the radio stamps them each time it reads them: fresh while replayed.
    if (heard_link_) { b.vrx.stamp_us = now; b.vrx.local_stamp_us = now; }
    if (heard_video_) { b.video.stamp_us = now; b.media.video_stamp_us = now; }
}

void FlightReplay::reapply(ReceiverState& b, uint64_t now) const {
    for (const auto& kv : latest_) apply_reading(b, kv.first, kv.second);
    stamp(b, now);
}

}  // namespace kestrel_ui
