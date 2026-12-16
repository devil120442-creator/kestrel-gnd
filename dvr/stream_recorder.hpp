#pragma once
#include "recording_target.hpp"
#include "system/recorded_telemetry.hpp"
#include "camera_track.hpp"
#include "base/video_codec.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace dvr {
// Portable stream-only recorder. Control, muxing and storage run on workers;
// neither a menu key nor the radio thread waits for filesystem I/O.
class StreamRecorder : public RecordingTarget {
public:
    struct State {
        bool recording=false, finishing=false;
        std::string file,error;
        uint64_t frames=0, dropped=0;
        uint64_t free_bytes=0;
        bool storage_ready=false;
    };
    StreamRecorder(std::string directory,VideoCodec codec,int width,int height,int fps);
    ~StreamRecorder() override;
    void toggle();
    void stop();
    State state() const;
    // The HUD's readings now: the JSON metadata track (track 4, change-only).
    // (No sidecar: the HUD is the overlay track's, app/overlay_recording.hpp.)
    void set_telemetry(std::shared_ptr<const media::TelemetrySample> sample);
    // The unified recording's data tracks (camera_track.hpp RecInbox): MSP,
    // registered tracks (the HUD overlay), the header's source. Any thread.
    RecInbox& inbox() {return *inbox_;}
    bool is_recording() const override {return requested_.load();}
    // The file being written now, a basename ("" none): from any thread (the
    // web server's, which neither hands it out nor deletes it).
    std::string active_file() const {std::lock_guard<std::mutex> lock(active_->mutex);return active_->name;}
    uint64_t session() const override {return session_.load();}
    bool wants_keyframe() const override {return roll_wanted_.load();}
    // A FAT card takes no file of 4 GiB (a 32 GB card as sold): the write was
    // refused there, about 27 minutes in at 20 Mbit/s, and the recording ended
    // with CARD ERROR in a file that could not be finished. On such a card the
    // recording goes on in a new file from kRollBytes, at the next keyframe so
    // that no picture is lost, and at kRollHardBytes whatever comes. Other
    // filesystems keep one file. set_roll_bytes: the limits whatever the card
    // (0, 0: none), for the tests.
    static constexpr uint64_t kRollBytes=3584ull<<20, kRollHardBytes=3840ull<<20;
    void set_roll_bytes(uint64_t at,uint64_t hard) {roll_at_=at;roll_hard_=hard;roll_forced_=true;}
    void set_parameter_sets(const std::vector<std::vector<uint8_t>>&) override;
    // DVR audio: the menu switch, read at REC start - turning it on
    // mid-recording takes effect at the next recording (the file's
    // tracks are fixed when it opens). feed_audio takes one air-unit
    // audio packet (8-byte header + payload, stock format) from the
    // radio thread; packets are dropped, never blocking, when the queue
    // is full or no audio recording is running.
    void set_audio_enabled(bool on) {audio_want_=on;}
    bool audio_session() const {return audio_session_.load();}
    void feed_audio(const uint8_t* data,size_t len,int port);
    void feed(std::shared_ptr<std::vector<uint8_t>>,uint64_t us) override;
    void feed(const bus::PictureRef&,uint64_t us) override;
private:
    struct Item {
        enum Kind {Start,Stop,Params,Frame,Audio} kind=Frame;
        std::shared_ptr<std::vector<uint8_t>> data;
        bus::PictureRef picture;
        std::vector<std::vector<uint8_t>> params;
        uint64_t us=0;
        uint64_t rx=0;   // when it was queued (rec_now_us): the data tracks' clock
        uint32_t pts_ms=0; uint8_t fmt=0,seq=0; int port=0;   // Audio
        size_t size() const {return picture?picture->len:data?data->size():0;}
        const uint8_t* bytes() const {return picture?picture->data():data->data();}
    };
    void enqueue(Item item);
    void run();
    const std::string directory_;
    const VideoCodec codec_;
    const int width_,height_,fps_;
    std::atomic<bool> requested_{false};
    std::atomic<bool> audio_want_{false},audio_session_{false};
    std::atomic<uint64_t> audio_dropped_{0};
    size_t queued_frames_=0,queued_audio_=0;   // under mutex_, as queued_
    std::atomic<uint64_t> session_{0};
    std::atomic<bool> roll_wanted_{false},roll_forced_{false};
    std::atomic<uint64_t> roll_at_{kRollBytes},roll_hard_{kRollHardBytes};
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Item> queue_;
    size_t queued_=0;
    bool shutdown_=false;
    State state_;
    // The recording being written (a basename, "" none), for the recovery of
    // interrupted ones at start, which may outlive the recorder.
    struct Active {std::mutex mutex;std::string name;};
    std::shared_ptr<Active> active_=std::make_shared<Active>();
    std::shared_ptr<RecInbox> inbox_=std::make_shared<RecInbox>();
    std::thread worker_;
};
}
