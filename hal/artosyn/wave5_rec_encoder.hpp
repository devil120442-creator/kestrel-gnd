#pragma once
// The AR9311's own encoder (the Wave5's, fpvOS kernel patch 0013) for the
// recording (dvr/strips_recording): each decoded picture - the decoder's or
// the strips' whole-picture buffer, as the screen shows it - read straight
// from its DMA-BUF (each plane's data_offset, no copy) and coded HEVC, a
// keyframe every second so a recording can be skipped through.
//
// One picture in hand at a time: offer() takes one only when the encoder is
// idle, so it holds at most one of the decoder's buffers, for one encode
// (~7.7 ms at 1080p, 0.9 ms + 6.3 us a row on the air unit's bench).
// It is opened ahead of a recording (prepare), or else at its first picture,
// from the codec's own memory - which Linux lends to its file cache: getting
// it back took up to 600 ms with the cache full, 30 ms with memory free. No
// picture is held meanwhile. Closed when the recording stops.
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "hal/picture_encoder.hpp"

namespace hal {

class Wave5RecEncoder final : public PictureEncoder {
public:
    // device: the encoder's node ("" finds it by name).
    Wave5RecEncoder(std::string device, Output out, int kbps = 20000);
    ~Wave5RecEncoder() override;
    static std::string find_device();

    bool offer(const std::shared_ptr<DecodedUnit>& du, uint64_t us, int fps) override;
    void prepare(const DecodedUnit& du, int fps) override;
    void new_stream() override;
    void release() override;
    bool failed() const override { return failed_.load(); }

private:
    void run();
    void drop_next();
    // What it is opened for: the pictures' size and line lengths, their rate.
    struct Layout {
        uint32_t w = 0, h = 0, pitch[3] = {};
        int fps = 60;
        Layout() = default;
        Layout(const DecodedUnit& du, int f) : w(du.width), h(du.height), pitch{du.pitches[0], du.pitches[1], du.pitches[2]}, fps(f) {}
    };
    bool open_dev(const Layout& l, bool ahead);
    void close_dev();
    bool encode(const std::shared_ptr<DecodedUnit>& du, uint64_t us);
    void log_stats(uint64_t now);

    std::string device_;
    const Output out_;
    const int kbps_;

    std::mutex m_;
    std::condition_variable cv_;
    std::shared_ptr<DecodedUnit> next_;   // the picture offered, not yet started
    uint64_t next_us_ = 0;
    bool busy_ = false;                   // a picture offered or being encoded
    bool close_req_ = false, quit_ = false;
    bool ready_ = false;                  // open: takes pictures
    bool open_req_ = false;               // to be opened, for open_for_
    bool wanted_ = false;                 // by a recording: one that cannot open it has failed
    bool opening_ = false;
    bool closing_ = false;                // its memory on its way back
    Layout open_for_;
    std::atomic<bool> failed_{false};
    bool no_device_ = false;

    // The thread's.
    std::thread thread_;
    int fd_ = -1;
    int failures_ = 0;                    // pictures failed in a row
    bool ahead_ = false;                  // opened ahead, no picture yet
    bool cached_ = false;                 // the coded buffers are in cached memory
    uint32_t w_ = 0, h_ = 0, pitch_[3] = {};
    int fps_ = 60;
    uint32_t sizeimage_[3] = {};
    struct CodedBuf { void* map = nullptr; size_t size = 0; };
    static constexpr int kCoded = 2;
    CodedBuf coded_[kCoded];
    unsigned long encoded_ = 0, keys_ = 0, errors_ = 0;
    uint64_t enc_us_ = 0, enc_max_us_ = 0, bytes_ = 0, log_us_ = 0;
};

}  // namespace hal
