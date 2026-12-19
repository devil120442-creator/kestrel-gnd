#pragma once
// A flight, replayed: what a receiver heard from the air unit in a recorded
// flight (tools/flight_script.py makes the script from the recording's JSON
// track), fed back at its own times - the flight controller's MSP responses
// to the receiver's MSP decoder (MspOsd::handle_msp_frame), the link's and
// the video's readings to its state (apply_readings).
//
// For the HUD-rate test (tools/test/flight_replay_test.cpp), which counts how
// often a real flight makes the HUD and Betaflight's OSD change, and for
// kestrel-gnd --flight-script on a bench, which runs a flight's HUD over the
// live picture so its CPU can be measured (tools/bench/flight_replay.sh).
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "ui/backend_state.hpp"

namespace kestrel_ui {

struct FlightScript {
    struct Event {
        uint64_t us = 0;              // the recording's timeline
        char kind = 0;                // 'm' an MSP response, 'v' a reading, 's' a text reading
        uint16_t function = 0;        // 'm'
        std::vector<uint8_t> payload; // 'm'
        std::string key, text;        // 'v', 's'
        double value = 0;             // 'v'
    };
    std::vector<Event> events;       // in time order
    std::string source;              // the script's comment lines
    uint64_t start_us() const { return events.empty() ? 0 : events.front().us; }
    uint64_t end_us() const { return events.empty() ? 0 : events.back().us; }
    // false and why in error: no such file, or a line that is not an event.
    bool load(const std::string& path, std::string& error);
};

// A recorded reading back into the receiver's state: the link's, the radio's
// and the video's keys record_readings writes (ui/recorded_readings.hpp).
// The flight's own (flight.*) come from the MSP responses instead; the
// stamps are the replayer's (FlightReplay::step).
void apply_reading(ReceiverState& b, const std::string& key, double value);

// Steps a script on its own clock: step(t) delivers every event up to t
// (the script's time, from its first event), once; loop starts it again.
class FlightReplay {
public:
    explicit FlightReplay(FlightScript script) : script_(std::move(script)) {}
    using MspSink = std::function<void(uint16_t function, const uint8_t* payload, size_t size)>;
    // Up to t on the script's clock (0: its first event): MSP to msp, the
    // readings into b, b's link and video stamped now (the receiver's clock)
    // once any was heard.
    void step(uint64_t t, uint64_t now, const MspSink& msp, ReceiverState& b);
    // The readings heard so far, at their latest values, over b again: for
    // kestrel-gnd, where the live radio writes b every loop after step.
    void reapply(ReceiverState& b, uint64_t now) const;
    bool done() const { return next_ >= script_.events.size(); }
    uint64_t length_us() const { return script_.end_us() - script_.start_us(); }
    void restart() { next_ = 0; heard_link_ = heard_video_ = false; latest_.clear(); }
    const FlightScript& script() const { return script_; }
private:
    void stamp(ReceiverState& b, uint64_t now) const;
    FlightScript script_;
    size_t next_ = 0;
    bool heard_link_ = false, heard_video_ = false;
    std::map<std::string, double> latest_;
};

}  // namespace kestrel_ui
