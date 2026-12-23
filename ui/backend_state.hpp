#pragma once
#include "system/flight_telemetry.hpp"
#include "system/thumbnail.hpp"
#include "ui/hud_data.hpp"
#include "ui/resources.hpp"
#include <memory>
#include <string>
#include <map>
#include <vector>
#include <limits>
#include <array>

struct StatsView;   // ui/gallery_stats.hpp: the stats screen's numbers

namespace kestrel_ui {
enum Capability : uint32_t {
    TelemetryFeed = 1u << 0, CatalogRead = 1u << 1, RecordingControl = 1u << 2,
    PlaybackControl = 1u << 3, RadioControl = 1u << 4, CameraControl = 1u << 5, PairingControl = 1u << 6,
};
struct ServiceState {
    uint64_t session = 0, sequence = 0, stamp_us = 0;
    uint32_t capabilities = 0;
    bool connected = false, provider_connected = false, hardware_delegated = true;
    std::string adapter;
};
struct MediaState {
    bool video_monitored = false;
    uint64_t video_stamp_us = 0;
    bool video_fresh(uint64_t now) const { return video_stamp_us && now >= video_stamp_us && now - video_stamp_us < 2000000; }
    bool recording_known = false, recording = false;
    bool playback_known = false, playing = false;
    // The recording is of the air unit's stream as it comes, not encoded here
    // again: REC's dot is hollow. It can change while recording.
    bool recording_direct = false;
    std::string recording_id, playback_id;
    // Why the last recording went off or would not start, and when: shown
    // where REC is, for 5 s.
    std::string recording_failure;
    uint64_t recording_failure_us = 0;
};
struct Telemetry {
    static constexpr int unavailable = std::numeric_limits<int>::min();
    uint64_t freshness_us = 2000000;
    int frequency_mhz = 0;
    uint64_t stamp_us = 0;
    bool connected = false;
    int mcs = -1, quality_raw = unavailable, frequency_raw = unavailable, distance_raw = unavailable;
    int voltage_mv = 0, cpu_temperature_x100 = unavailable, rf_temperature_raw = unavailable;
    // The receiver's own readings (its SoC temperature) are read here, not
    // carried by the link: fresh on their own stamp, link or not.
    uint64_t local_stamp_us = 0;
    bool local_fresh(uint64_t now) const { return local_stamp_us && now >= local_stamp_us && now - local_stamp_us < 5000000; }
    unsigned status_payload_bytes = 0;
    uint64_t status_frames = 0, unknown_frames = 0, bad_frames = 0;
    bool fresh(uint64_t now) const { return stamp_us && now >= stamp_us && now - stamp_us < freshness_us; }
    bool link_valid(uint64_t now) const { return fresh(now) && connected && mcs >= 0; }
};
struct SerialTelemetry {
    uint64_t stamp_us = 0, envelopes = 0, bytes = 0, frames = 0;
    uint64_t malformed = 0, discarded_bytes = 0, requests = 0, errors = 0, unhandled = 0;
    uint64_t status_frames = 0, analog_frames = 0, vendor_notifications = 0;
    uint16_t last_function = 0;
    float frame_rate = 0, byte_rate = 0;   // a second, measured by the receiver (SerialRate)
    std::string variant, firmware;
    bool fresh(uint64_t now) const { return stamp_us && now >= stamp_us && now - stamp_us < 2000000; }
};
// Frames and bytes a second, as the VRX Pro measures them (hud/osd_frame.cpp):
// twice a second, and only while AIR UNIT > SERIAL is open (nothing else
// reads them) - the count since the last measurement, over the time since
// it, however long the tab was shut in between.
struct SerialRate {
    uint64_t at_us = 0, frames = 0, bytes = 0;
    void update(SerialTelemetry& s, uint64_t now_us, bool watching) {
        if (!watching || (at_us && now_us - at_us < 500000)) return;
        const float dt = at_us && now_us > at_us ? float(now_us - at_us) / 1e6f : 0.0f;
        s.frame_rate = dt > 0 && s.frames >= frames ? float(s.frames - frames) / dt : 0.0f;
        s.byte_rate = dt > 0 && s.bytes >= bytes ? float(s.bytes - bytes) / dt : 0.0f;
        at_us = now_us; frames = s.frames; bytes = s.bytes;
    }
};
struct VtxState {
    // FC firmware is not VTX firmware. Empty values mean not yet reported.
    uint64_t stamp_us = 0;
    std::string identity, firmware;
};
// Native link readings retain explicit units; legacy packet fields stay separate.
struct LinkDetails {
    int distance_m = -1, bandwidth_step = -1, air_power_mw = 0;
    float video_mbps = 0, link_mbps = 0;
    bool standby = false, vtx_temperature_valid = false;
    float vtx_temperature_c = 0;
    bool vtx_camera_hot = false;   // its camera off for heat (air::UnitState::vtx_camera_hot)
    bool vtx_fpvos = false;        // an fpvOS air unit (kestrel-air: its heat protection, canopy::vtx_heat_warning)
    int air_live_dbm = 0;   // the air unit's power now (air::RadioState::live_dbm); 0: not known
    int gnd_live_dbm = 0;   // our radio's own (uplink) power now (gnd::RadioState::live_dbm); 0: not known
    // The radio's own readings of the video it receives (gnd::LinkStats),
    // while linked (radio_valid): what the ARENA HUD's right panel shows.
    bool radio_valid = false;
    float snr_db = 0, fec_error = 0;   // fec_error: the pre-FEC codeword error ratio
    int gains_cur = 0, gains_max = 0;  // receive gain, its step and its top
    // The air unit's row (channel width, power, temperature) as last heard,
    // kept through a loss as the VRX Pro keeps it; held_bw_step -1: never heard.
    struct Held {
        int bw_step = -1, air_power_mw = 0, air_live_dbm = 0;
        bool standby = false, temperature_valid = false;
        float temperature_c = 0;
    } held;
};
struct VideoDetails {
    uint64_t stamp_us = 0;
    int width = 0, height = 0, fps = 0;
    float latency_ms = -1; // capture to completed scanout; -1 if air clock unknown
    float air_ms = -1;     // of it, capture to the first slice's arrival here (gnd::Timing); -1 not known
    // Each slice's latency, top first (display::PlaneScreen::VideoStats): how
    // many (0, or under 2: one figure, latency_ms), their medians in ms.
    int nslices = 0;
    std::array<float, 4> slice_ms{};
    // The camera's video mode, as its stream says it (base/frame_mode.hpp);
    // 0 not known. width, height and fps above are what the screen shows.
    int camera_lines = 0, camera_fps = 0;
};
struct ReceiverState {
    Telemetry vrx;
    VtxState vtx;
    SerialTelemetry serial;
    BfTelem flight;
    uint64_t flight_version = 0;
    MediaState media;
    LinkDetails link;
    VideoDetails video;
};
struct ReceiverChoice { int value; std::string label; };
// The freestyle tricks to show (HUD > Trick Score), copied each frame from motion::Tricks::view()
// by the app: this layer draws them and knows nothing of how they are read. Times in ms, on the
// monotonic clock (now_ms with them).
struct TrickState {
    bool on = false, flying = false, have_last = false, summary = false, new_best = false;
    bool stats_page = false;           // Betaflight's STATS page is up: the card keeps clear of it
    int score = 0, best = 0, tricks = 0, combo_n = 0, combo_mult = 1, combo_points = 0;
    int last_points = 0;
    int banked_points = 0, banked_n = 0, banked_mult = 1, score_before = 0;
    int ended_score = 0, ended_tricks = 0, ended_best_combo = 0;
    int64_t now_ms = 0, combo_until_ms = 0, combo_ms = 2500, last_ms = 0, banked_ms = 0, summary_ms = 0, summary_for_ms = 10000;
    std::string last_name, best_trick;
};
struct ChannelReading {
    int mhz = 0, dbm = 0, peak_dbm = 0;   // dbm 0: not measured; peak_dbm 0: never measured
    bool permitted = false;
    std::string rule;
};
// RADIO > Channel's page, as both receivers show it: AUTO, then
// each channel by frequency.
struct ChannelState {
    bool fresh = false, automatic = false;
    int current_mhz = 0;
    // The mode in force: -1 FIXED (a channel picked, or no automatic mode
    // offered), 0 AUTO, 1 AUTO HOP.
    int mode = -1;
    // How many channels AUTO may use where the pilot is (0: AUTO and AUTO HOP
    // are not offered): the radio's own judgement (ScanSample::usable).
    int auto_channels = 0;
    // The country whose rules apply (-1: no time zone set), its name, and
    // whether any rules are known for it.
    int country = -1;
    std::string country_name, country_code;
    bool rules = false;
    uint64_t revision = 0;
    std::vector<ChannelReading> readings;
};
// HUD > Trick Library: each trick as the app hands it over (motion/trick_moves.hpp, which this
// layer does not see) - its words, its points, and a quad flying it: 16 floats a pose (world from
// body, row-major, x right y up z ahead; position in m; then pitch, yaw, roll deg/s and thrust g
// for the sticks), 60 poses a second.
struct TrickLibraryMove {
    std::string name, how, reads;
    int points[3] = { 0, 0, 0 };       // one turn, a double, a triple
    bool multi = false;                // doubles and triples count
    int level = 0;                     // 0 beginner, 1 intermediate, 2 advanced
    std::vector<float> poses;
};
// Its record: how often landed, toward which milestone (from prev), and the best version landed.
struct TrickLibraryStat { int landed = 0, goal = 1, prev = 0; std::string best; };
struct ReceiverControl {
    int value = 0;
    bool known = false, enabled = false, action = false;
    // Applied as it is stepped (apply_receiver on every step), not on OK.
    bool live = false;
    std::string reason, text;
    // In place of the row's help from its list (one that says more about the
    // value it is on), and an amber line under it; both empty: none.
    std::string help, warning;
    // An action's: what OK does, shown while it is selected ("ENTER: OPEN"),
    // text the rest of the time; empty: text always.
    std::string hint;
    std::vector<ReceiverChoice> choices;
    // Help for each choice, by its place in choices, in place of help while
    // that choice is the one shown (empty, or none at that place: help).
    std::vector<std::string> choice_help;
};
struct BackendState : ReceiverState {
    // duration_s: 0 when not known (not read yet, or not an MP4).
    struct Recording {std::string name;uint64_t bytes=0;std::shared_ptr<const media::Thumbnail> thumbnail;double duration_s=0;};
    std::vector<Recording> recordings;
    // The gallery's live tile: the last decoded live picture, sampled a few
    // times a second while the gallery is open (the video plane cannot be
    // shrunk into the tile), and when.
    std::shared_ptr<const media::Thumbnail> live_picture;
    uint64_t live_picture_us=0;
    bool playback_busy=false,playback_paused=false,playback_seeking=false;
    uint64_t playback_position_us=0,playback_duration_us=0;
    std::string playback_error,playback_telemetry_error;
    std::shared_ptr<const HudData> playback_hud;
    bool playback_overlay=false;   // the playing clip's HUD is its overlay track (the View draws it)
    std::array<uint16_t,53*20> playback_grid{};
    bool playback_osd_fresh=false;
    float playback_dx=0,playback_dy=0,playback_bank=0;
    int playback_warning=0;
    std::string playback_clock;
    std::array<uint16_t,53*20> bf_grid{};
    bool bf_available=false;
    float hud_dx=0,hud_dy=0,hud_bank=0;
    // SYSTEM > Debug's figures, from the main loop once a second: the UI's rate
    // (ui/frame_rate.hpp; empty: hidden) and the rest (ui/resources.hpp).
    std::string frame_rate;
    Resources resources;
    // This receiver's WiFi AP up (none on the Ascent image yet).
    bool wifi_ap=false;
    ChannelState channels;
    TrickState tricks;
    std::shared_ptr<const std::vector<TrickLibraryMove>> trick_library;
    std::vector<TrickLibraryStat> trick_library_stats;
    std::map<std::string, ReceiverControl> controls;
    std::map<std::string, std::string> air_info;
    // HUD > Stats (app/ascent_stats, view_stats.cpp): the window's numbers,
    // made again a few times a second while the page is open (revision counts
    // them).
    std::shared_ptr<const StatsView> stats;
    uint64_t stats_revision = 0;
    // The same, once, for the gallery strip's STATS tile (the AR9311s'): built
    // as the strip opens and held still while it is up; let go of as it closes
    // or the page opens (Back to the strip makes a new one).
    std::shared_ptr<const StatsView> stats_still;
    uint64_t stats_still_revision = 0;
    // Transport/session metadata belongs to the service, not the platform.
    ServiceState service;
};
} // namespace kestrel_ui
