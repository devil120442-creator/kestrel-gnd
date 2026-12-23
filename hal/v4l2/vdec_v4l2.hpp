#include <atomic>
#pragma once
#include "hal/vdec.hpp"
#include "base/video_codec.hpp"
#include "hal/video_counts.hpp"
#include <deque>
#include <array>
#include <string>
#include <vector>

// Stateful V4L2 decoder. Only run_frame() touches the device; the radio
// submits complete access units into a bounded queue and never waits for it.
class VdecV4l2 final : public Vdec {
  public:
    // Offline callers submit one picture at a time and can use smaller pools.
    VdecV4l2(VideoCodec codec, std::string device, std::shared_ptr<hal::FrameSink> sink, std::atomic<bool> *stop, bool offline = false);
    ~VdecV4l2();
    void feed_packet_to_decoder(void *, int, int64_t, uint64_t, uint8_t, uint32_t, uint32_t,
                                bool = false) override;
    // Queued by reference while the pool has room to spare, else copied.
    void feed_picture(const bus::PictureRef &, int64_t, uint64_t, uint8_t, uint32_t, uint32_t) override;
    void run_frame() override;
    void cleanup() override;
    bool keyframe_in() const override { return ready_.load(); }
    uint64_t last_frame_us() const override { return last_frame_us_.load(); }
    uint64_t frames() const { return frames_.load(); }
    uint64_t dropped() const { return dropped_.load(); }
    uint64_t held() const { return held_.load(); }       // pictures queued by reference
    uint64_t copied() const { return copied_.load(); }   // pictures fed by reference but copied
    bool failed() const override { return failed_.load(); }
    // Resuming restamps what waited: a pause is not age (the stale rule).
    void pause_input(bool on) override;
    void file_input() override { file_ = true; }
    // Picture Size, % (60..100): the decoder's own scaler (Wave521C, fpvOS
    // wave5 controls) writes each picture this much smaller in a black
    // full-size buffer, where the UI is on a screen_w x screen_h screen (the
    // screen scales the buffer to itself). Read when the decoded stream
    // starts; 100, or no exact place for it (fit): full size.
    // scales_down false (AscentMode::scales_down): the screen cannot shrink
    // what it shows, so a picture larger than the screen is written at the
    // screen's size (Picture Size's place within it) in the buffer's top
    // left, and handed on as a screen-sized picture.
    void set_picture_size(unsigned screen_w, unsigned screen_h, int pct, bool scales_down = true) {
        screen_w_ = screen_w; screen_h_ = screen_h; picture_scale_ = pct; screen_scales_down_ = scales_down;
    }
    // Where the UI goes on a w x h screen at pct: x a multiple of 64 and y
    // of 2, w of 16, h of 2 (a picture the screen's size is placed there).
    struct Place { unsigned x = 0, y = 0, w = 0, h = 0; };
    static Place place(unsigned w, unsigned h, int pct);
    // Where a w x h picture goes so that, scaled to the screen, it lands on
    // place(screen_w, screen_h, pct) within 2 screen pixels with the
    // decoder's alignment (x of 64, w of 16, y and h of 2); the whole w x h
    // when it cannot (the picture full size under the smaller UI).
    static Place fit(unsigned w, unsigned h, unsigned screen_w, unsigned screen_h, int pct);
    // Where a 4:3 picture goes in its w x h buffer so that, with the buffer
    // scaled to the whole screen, it is 4:3 there and centred on
    // place(screen_w, screen_h, pct), as large as the decoder's alignment
    // lets it be: its columns start at multiples of 64, so a smaller picture
    // has coarser steps (the least is 74% of the UI's height). At 100% it
    // fills the height instead: shown().
    // w x h: the picture's, or the screen's where must_shrink. The whole
    // w x h when the screen is not wider than 4:3, or not known.
    static Place fit_4x3(unsigned w, unsigned h, unsigned screen_w, unsigned screen_h, int pct);
    // The part of the decoder's buffer (rows of stride pixels) that is shown,
    // stretched over the whole screen, and where the picture goes in it: the
    // picture's own size; where must_shrink the screen's, as far as a row goes;
    // a 4:3 picture between black sides (hal/side_bands.hpp), the screen's full
    // height at 100%, and as fit_4x3 has it at a smaller Picture Size.
    struct Shown { unsigned w = 0, h = 0; Place at; };
    static Shown shown(unsigned w, unsigned h, unsigned stride, unsigned screen_w, unsigned screen_h, int pct, bool shrink,
                       bool four_three);
    // Whether a w x h picture is written at the screen's size instead (a
    // screen that cannot shrink it: set_picture_size's scales_down).
    static bool must_shrink(unsigned w, unsigned h, unsigned screen_w, unsigned screen_h, bool scales_down) {
        return !scales_down && screen_w && screen_h && (w > screen_w || h > screen_h);
    }
    // The last decoded stream's Picture Size: 0 none asked, 1 scaled, 2 full
    // size although asked (no exact place, a cropped stream, no scaler).
    static int picture_state() { return picture_state_.load(); }

  private:
    // What goes into one OUTPUT buffer: bytes (a keyframe's parameter sets,
    // then the picture where it was copied), then pic's picture where held.
    struct Packet {
        std::vector<uint8_t> bytes;
        bus::PictureRef pic;
        int64_t pts = 0;
        timing_stats timing{};
        size_t size() const { return bytes.size() + (pic ? pic->len : 0); }
    };
    void enqueue(const uint8_t *data, int len, const bus::PictureRef *pic, int64_t pts, uint64_t recv,
                 uint8_t nal, uint32_t enc, uint32_t proc, bool key);
    void decode();
    bool offline_;
    VideoCodec codec_;
    std::string device_;
    std::shared_ptr<hal::FrameSink> sink_;
    std::atomic<bool> *stop_;
    std::mutex mutex_;
    std::deque<Packet> packets_;
    // Signalled for each packet queued: the decoder thread, waiting on its
    // device, takes a picture at once instead of at the next 5 ms poll.
    int wake_fd_ = -1;
    void wake();
    std::array<std::vector<uint8_t>, 3> parameters_;
    std::atomic<bool> ready_{false}, failed_{false}, quit_{false};
    std::atomic<bool> paused_{false}, file_{false};
    std::atomic<int> picture_scale_{100};
    std::atomic<unsigned> screen_w_{0}, screen_h_{0};
    std::atomic<bool> screen_scales_down_{true};
    static inline std::atomic<int> picture_state_{0};
    // Pictures out and pictures dropped, each also counted for SYSTEM >
    // Resources (hal/video_counts.hpp).
    hal::video_counts::Tally frames_{hal::video_counts::decoded}, dropped_{hal::video_counts::dropped};
    std::atomic<uint64_t> last_frame_us_{0};
    std::atomic<uint64_t> overflows_{0}, oversized_{0}, capture_errors_{0}, peak_pending_{0}, peak_wait_us_{0};
    unsigned long oversized_in_ = 0;   // pictures past packet_bytes, refused (under mutex_)
    std::atomic<uint64_t> held_{0}, copied_{0};
};
