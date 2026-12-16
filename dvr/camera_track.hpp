#pragma once
// The camera recording's MP4 file, as both camera recorders write it: the
// VRX Pro's (DvrRecorder's DVR) and the AR9311s' (StreamRecorder). Each keeps
// its own queue, file names, card writer and thread; what goes into the file
// is decided here, once:
//   - the muxer: fragmented while recording, so a power cut loses a second
//     at most, and plain once closed, so it plays anywhere (phone browsers
//     will not play a fragmented file from its URL); every picture's own
//     duration (MP4E_set_full_frame_rate: QuickTime played 100-144 fps as
//     slow motion otherwise);
//   - the track sized from the stream's SPS (H.265) where it parses;
//   - the file brought up to the stream's parameter sets before a picture
//     (param_sets.hpp: one changed under the file's pictures needs a new
//     file, which the recorder opens - gehee/fpvOS#35);
//   - a picture's duration: the time to the next one, snapped to nominal;
//   - the unified recording's data tracks (dvr/rec_tracks.hpp): the IMU SEI
//     taken out of the pictures into a GPMF track, the JSON metadata track,
//     and any track a producer registers (RecInbox::add_track - the HUD
//     overlay's), all on the video's timeline;
//   - an AAC audio track where the recorder sets one (set_audio, before
//     open): after the data tracks, named in the header's tracks map.
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "dvr/param_sets.hpp"
// minimp4.h stays out of this header: it declares its box enum outside its
// include guard, so a file may include it once only (dvr.hpp does).

class DvrWriter;
namespace media { struct TelemetrySample; }

namespace dvr {

namespace rec { class GyroTrack; class MetaJson; }

// What reaches a recording besides its pictures, from any thread: the
// readings, the FC's MSP responses, samples of registered tracks, and the
// header's source. Each recorder owns one and hands it to its CameraTrack,
// which takes everything in on the recorder's own thread, at each picture.
// Times are this machine's CLOCK_MONOTONIC (rec_now_us()); the track puts
// them on the MP4's timeline by the arrival of the pictures.
//
// Writing a track of your own (the HUD overlay, track 3):
//   - once, before REC: h = inbox.add_track("mett", "application/vnd.fpvos.overlay",
//     "fpvOS overlay"); every file a recording opens from then on has the track
//     (between the GPMF track and the JSON one);
//   - while recording: inbox.put_sample(h, bytes, rec_now_us(), dur_us, sync) -
//     sync: a sync sample (one a reader may start at; stss in the plain file).
//     A sample is written at its time (its own fragment while recording), and
//     the gap to the next is the sample's in the plain file: give dur_us as the
//     time it is meant to last (0: 1 tick).
//   - takes_samples(): whether a recording takes samples now (skip the work if not).
uint64_t rec_now_us();
class RecInbox {
public:
    // A data track every recording gets: sample entry "mett" (with mime) or
    // "gpmd". Its handle, for put_sample. Before REC only: a file already
    // open does not get it.
    int add_track(const std::string& entry, const std::string& mime, const std::string& handler_name);
    void put_sample(int handle, std::vector<uint8_t> bytes, uint64_t mono_us, uint32_t dur_us, bool sync);
    // The readings now (the HUD's snapshot): track 4, change-only.
    void put_readings(std::shared_ptr<const media::TelemetrySample> s, uint64_t mono_us);
    // One MSP response from the FC (MspOsd's frame tap).
    void put_msp(uint16_t cmd, const uint8_t* p, size_t n, uint64_t mono_us);
    // The header's source: a JSON object (text) with what this receiver
    // knows - build, settings, hud, air, imu...; asked once per file, on the
    // recorder's thread. format, version, tracks, started and clock_valid are
    // the track's own.
    void set_header(std::function<std::string()> f);
    // recording(): a recording takes the readings and the MSP now.
    // takes_samples(): and the registered tracks' samples - not a screen
    // recording, whose picture has the HUD in it already.
    bool recording() const { return recording_; }
    bool takes_samples() const { return recording_ && with_samples_; }
    void set_recording(bool on, bool samples = true) { with_samples_ = samples; recording_ = on; }
    // Counts the files opened (CameraTrack::open): a recording that goes on
    // in a new file (a camera mode change) changes it, so a track writer can
    // start that file with a sync sample.
    uint32_t files() const { return files_; }
    void file_opened() { files_++; }
    uint64_t dropped() const;

    struct Track { std::string entry, mime, handler; };
    struct Sample { int handle; std::vector<uint8_t> bytes; uint64_t mono_us; uint32_t dur_us; bool sync; };
    struct Readings { std::shared_ptr<const media::TelemetrySample> s; uint64_t mono_us; };
    struct Msp { uint16_t cmd; std::vector<uint8_t> p; uint64_t mono_us; };
    struct Taken {
        std::vector<Sample> samples;
        std::vector<Readings> readings;
        std::vector<Msp> msp;
    };
    void take(Taken& out);                  // everything queued, in order of kind
    std::vector<Track> tracks() const;
    std::string header() const;
private:
    mutable std::mutex m_;
    std::vector<Track> tracks_;
    std::deque<Sample> samples_;
    size_t sample_bytes_ = 0;
    std::deque<Readings> readings_;
    std::deque<Msp> msp_;
    std::function<std::string()> header_;
    uint64_t dropped_ = 0;
    std::atomic<bool> recording_{false};
    std::atomic<bool> with_samples_{true};
    std::atomic<uint32_t> files_{0};
};

class CameraTrack {
public:
    CameraTrack(bool hevc, int fps);
    ~CameraTrack();
    CameraTrack(const CameraTrack&) = delete;
    CameraTrack& operator=(const CameraTrack&) = delete;

    // The muxer and its track, writing through writer: w x h unless the
    // stream's SPS gives the size. fragmented: fragments while recording,
    // made plain by close() (else plain from the start). comment: the
    // file's metadata comment ("" none). false: refused - nothing open (the
    // card refused the first write, or the track's init failed).
    bool open(DvrWriter* writer, int w, int h, bool fragmented, const std::string& comment = "");
    // The data tracks' source (null: video only, as before). Before open().
    // screen: the file is a recording of the screen (the VRX Pro's), its
    // picture the encoder's with the HUD in it - the JSON track only (the
    // header says "source":"screen"), no GPMF and none of the inbox's own;
    // and every picture's own duration only above 60 fps, as it was.
    void attach(std::shared_ptr<RecInbox> inbox, bool screen = false) { inbox_ = std::move(inbox); screen_ = screen; }
    void set_screen(bool on) { screen_ = on; }   // (without an inbox: video only)
    // The recording's AAC audio track (the air unit's microphone,
    // dvr/stream_recorder.cpp): set before open(), so it is in the moov
    // from the start and in the header's tracks map; clear_audio() for a
    // file without one. timescale ticks a second, channels, the
    // AudioSpecificConfig as DSI, each sample's default duration in
    // timescale ticks. A track no sample reaches is dropped when the
    // file is made plain, and kept empty in a fragmented (power-cut)
    // file, as the GPMF track is.
    void set_audio(int timescale, int channels, std::vector<uint8_t> dsi, int default_duration) {
        audio_ = Audio{timescale, channels, std::move(dsi), default_duration};
    }
    void clear_audio() { audio_.reset(); }
    // One audio sample, duration in the track's timescale ticks, in
    // order (the samples' times are their durations summed from 0, so
    // the recorder pads silence to place them): the muxer's status, as
    // write_picture(). BAD_ARGUMENTS where no audio track is open.
    int write_audio(const uint8_t* p, size_t n, int duration);
    bool is_open() const;
    // Everything written out and the file made plain; the writer is the
    // caller's to finish after it. Closing a closed track does nothing.
    void close();

    // The stream's parameter sets, as the recorder hears of them.
    RecordingParamSets& params() { return params_; }
    // The open file brought up to them: all of them in place of any it had
    // while it has no picture (the track sized from the SPS), else those it
    // lacks. false: the muxer rejected one.
    bool write_sets();
    // One picture, d ticks of 90 kHz long: the muxer's status (MP4E_STATUS_
    // BAD_ARGUMENTS: refused, as before the stream's sets - not a failure).
    // mono_us: when it arrived (rec_now_us(); 0 unknown) - the data tracks'
    // times go by it. Its kestrel-air-IMU1 SEI go to the GPMF track, not
    // into the file's picture.
    int write_picture(const uint8_t* p, size_t n, int d, uint64_t mono_us = 0);
    // An encoder's own header (its parameter sets), before its first
    // picture: into the track's configuration, no picture counted.
    int write_header(const uint8_t* p, size_t n);
    // Where the open file's data tracks are (-1: none): the muxer's numbers
    // (MP4 track_ID - 1).
    int gyro_track() const { return gyro_id_; }
    int meta_track() const { return meta_id_; }
    int audio_track() const { return audio_id_; }
    uint64_t ticks() const { return ticks_; }   // the open file's video so far, 90 kHz
    static bool refused(int status);   // neither OK nor BAD_ARGUMENTS: the muxer failed
    uint64_t pictures() const { return pictures_; }   // the open file's, written

    // A picture's duration in 90 kHz ticks from its time to the next one's
    // (us; 0: not known): the measured time, clamped to 1 ms..1 s, unless it
    // is within a quarter of nominal(), when it snaps to nominal.
    int duration(uint64_t from_us, uint64_t to_us) const;
    int nominal() const { return nominal_; }
    // The size the stream's SPS gives (H.265), else w x h as they are.
    void stream_size(int& w, int& h) const;

private:
    const bool hevc_;
    const int nominal_;
    RecordingParamSets params_;
    struct Mux;                    // the muxer and its track (minimp4)
    std::unique_ptr<Mux> mux_;
    uint64_t pictures_ = 0;
    // The data tracks
    void open_data_tracks();
    void take_inbox();
    void write_due(bool final);
    uint64_t to_ticks(uint64_t mono_us) const;
    std::shared_ptr<RecInbox> inbox_;
    bool screen_ = false;
    std::unique_ptr<rec::GyroTrack> gyro_;
    std::unique_ptr<rec::MetaJson> meta_;
    int gyro_id_ = -1, meta_id_ = -1, audio_id_ = -1;
    struct Audio { int timescale, channels; std::vector<uint8_t> dsi; int default_duration; };
    std::optional<Audio> audio_;
    std::vector<int> extra_ids_;     // the inbox's tracks, by handle
    uint64_t ticks_ = 0;             // the video's end so far
    uint64_t last_mono_ = 0, last_mono_ticks_ = 0;   // the newest picture's arrival and MP4 time
    std::vector<uint8_t> strip_buf_;
    // The newest HUD readings snapshot of its 100 ms, not yet compared.
    std::shared_ptr<const media::TelemetrySample> held_reading_;
    uint64_t held_reading_t_ = 0;
    void apply_held_reading();
};

}  // namespace dvr
