#pragma once
// The analog receiver in kestrel-gnd: AnalogAscention's engine
// (third_party/analogascention) on this VRX's radio, its fields put on the
// video plane through the same renderer as the HD pictures, so the HUD, the
// menu, the display's timing (DISPLAY > Refresh Sync, the screen mode) and the
// screen recording are the ones HD has.
//
// run() is the analog session, on the radio thread in place of the HD link:
// the radio reloaded with the analog image, the engine started, and back.
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "analog/analog_system.hpp"
#include "base/no_signal.hpp"
#include "base/settings.hpp"
#include "hal/vdec.hpp"
#include "analog/picture_seen.hpp"
#include "system/gnd/analog.hpp"

namespace analog {

class Receiver final : public gnd::Analog {
public:
    // lowest_delay: the renderer shows a picture by copying it into the
    // buffer being scanned out (render mode FrontBuffer, the default): each
    // field is then handed over in parts as its lines come, so the top of the
    // screen is lit before the field has ended. paths: fpvOS's unless a test
    // gives others.
    Receiver(Settings& settings, const hal::Scanout* scanout, bool lowest_delay,
             SystemPaths paths = SystemPaths());
    // Where the pictures go, the renderer (made after the HUD, which is
    // handed this part when it is made). Before run().
    void set_sink(std::shared_ptr<hal::FrameSink> sink) { sink_ = std::move(sink); }
    ~Receiver() override;

    // The part.
    gnd::AnalogState state() const override;
    uint32_t version() const override { return version_.load(); }
    void watch(bus::Waker* w) override { waker_ = w; }
    void set_analog(bool on) override;
    void tune(int mhz) override;
    void set_antenna(int mode) override;
    void set_standard(int mode) override;
    void set_sharpness(int level) override;
    void set_noise_reduction(bool on) override;
    void set_colour(bool on) override;
    void set_no_signal(int mode) override;
    void search() override;
    void search_cancel() override;
    void set_option(int id, int value) override;
    void picture_reset() override;
    void preset_save(int n) override;
    bool preset_load(int n) override;
    void diag_capture() override;

    // For the radio thread: analog is asked for; the session, until HD is
    // asked for again or stop. Called on a thread with normal scheduling
    // (the engine's threads take theirs from it, then set their own).
    bool wants_analog() const { return want_.load(); }
    void run(const std::atomic<bool>& stop);

    // The engine's callbacks (C), forwarded here.
    void on_field(const uint8_t* luma, int lines, int pal, double line_us = 0);
    void on_line(int row, const uint8_t* px, int pal);

private:
    friend struct ReceiverTest;   // tools/test/analog_receiver_test.cpp: fields without an engine or a screen
    struct Buffer {
        uint8_t* map = nullptr;
        size_t size = 0;
        int fd = -1;
        std::shared_ptr<int> token;   // held by every picture made from it: free while only we hold it
    };
    static constexpr int kBuffers = 4;
    static constexpr int kCols = 720;
    static constexpr int kRows = 288;   // the luma plane's rows (PAL's 286 active, rounded up)

    bool make_buffers();
    void free_buffers();
    int free_buffer() const;
    // pts 0: the next one; early: a field put up as its rows come (LOW
    // DELAY), its whole one following with the same pts; rows_in_us: when
    // its last row was written (0: now).
    uint64_t queue(int b, int vis, bool complete, uint64_t pts = 0, bool early = false, uint64_t rows_in_us = 0);
    // Display LOW DELAY applies: not with Flip, nor where the renderer copies
    // into the buffer scanned out (lowest_delay).
    bool rows_wanted() const {
        return !lowest_delay_ && low_delay_.load(std::memory_order_relaxed) && !flip_.load(std::memory_order_relaxed);
    }
    void rows_line(int r, int row, const uint8_t* px, int pal);
    void apply_settings();
    void publish(const std::function<void(gnd::AnalogState&)>& f);
    void poll_engine();
    bool withhold() const;                  // nothing to the screen now (see the .cpp)
    std::atomic<int> no_signal_{base::kNoSignalIdle};   // DISPLAY > No Signal, for the engine's threads
    PictureSeen seen_;                      // the engine's lock, once it counts as a picture (poll_engine)
    int seen_mhz_ = 0;                      // the channel it was seen on
    std::atomic<uint64_t> unlocked_since_us_{1};    // no picture since (0: there is one; 1: none yet)
    bool withheld_ = false;                 // this field held back (lines as they come: the engine's thread)

    Settings& settings_;
    std::shared_ptr<hal::FrameSink> sink_;
    const hal::Scanout* scanout_;
    const bool lowest_delay_;
    bus::Waker* waker_ = nullptr;

    mutable std::mutex m_;
    gnd::AnalogState st_;
    std::atomic<uint32_t> version_{0};
    std::atomic<bool> want_{false};
    std::atomic<bool> running_{false};   // the engine is up: its setters may be called
    SystemState sys_;
    const SystemPaths paths_;

    Buffer bufs_[kBuffers];
    uint32_t pitch_ = kCols;   // bytes per line of the buffers, as the driver made them
    std::atomic<uint64_t> seq_{0};
    // Lowest delay: the buffer being written line by line, and rows written
    // since it was last handed over.
    int line_buf_ = 0;
    int rows_since_ = 0;
    int last_queued_ = -1;
    // VIDEO > Display LOW DELAY (not with lowest_delay): each field written
    // row by row into a buffer of its own, put up as an early picture at its
    // first row (DecodedUnit::row_us; the renderer shows it so only while
    // Refresh Sync holds the screen) and whole at its end. The engine's
    // thread's: this field's buffer (-1: whole fields, copied at the end), its
    // picture number, the last row written and when, and when its last row
    // will be in (the renderer reads it).
    std::atomic<bool> low_delay_{true};
    int rows_buf_ = -1;
    uint64_t rows_pts_ = 0;
    int rows_last_ = -1;
    uint64_t rows_last_us_ = 0;
    double line_us_ = 64.0;   // the last field's line, us
    uint64_t row0_us_ = 0;    // this field's first row came (for the latency trace only)
    std::shared_ptr<std::atomic<uint64_t>> rows_eta_;
    uint64_t signal_published_us_ = 0;   // the signal figures last published (poll_engine)

    // The options (system/gnd/analog_options.hpp): told to the engine, or
    // kept here for the fields' copy (Flip) and for the display (Aspect).
    void apply_option(int id);
    void apply_picture();
    int opt(int id) const;
    std::atomic<bool> flip_{false};   // applied as each field is copied (on_field, on_line)
    // RADIO > Antennas FUSION (run()): asked for, and the pair stream's image
    // there; the pair stream failed this session (SELECT until asked again).
    bool fusion_wanted() const;
    void fusion_failed(const std::string& why);
    std::atomic<bool> fusion_off_{false};
    float ant_a_ = -1.0f;   // antenna A's share of the last few seconds' frames (poll_engine)
    double loss_rate_ = 0;  // line locks lost a second, over the last couple of seconds (poll_engine)
    uint64_t loss_seen_ = 0;
    // The diagnostic capture: on a thread of its own; the session waits for
    // it before it stops the engine (diag_m_).
    std::mutex diag_m_;
    std::thread diag_thread_;
    void diag_run();
};

}  // namespace analog
