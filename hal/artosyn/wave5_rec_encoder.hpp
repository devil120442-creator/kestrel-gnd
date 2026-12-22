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
// It is opened at the first picture of a recording, from the codec's own
// memory, and closed when the recording stops, giving that memory back.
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
    void new_stream() override;
    void release() override;
    bool failed() const override { return failed_.load(); }

private:
    void run();
    void drop_next();
    bool open_dev(const DecodedUnit& du, int fps);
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
    int next_fps_ = 60;
    bool busy_ = false;                   // a picture offered or being encoded
    bool close_req_ = false, quit_ = false;
    std::atomic<bool> failed_{false};
    bool no_device_ = false;

    // The thread's.
    std::thread thread_;
    int fd_ = -1;
    int failures_ = 0;                    // pictures failed in a row
    bool cached_ = false;                 // the coded buffers are in cached memory
    uint32_t w_ = 0, h_ = 0, pitch_[3] = {};
    uint32_t sizeimage_[3] = {};
    struct CodedBuf { void* map = nullptr; size_t size = 0; };
    static constexpr int kCoded = 2;
    CodedBuf coded_[kCoded];
    unsigned long encoded_ = 0, keys_ = 0, errors_ = 0;
    uint64_t enc_us_ = 0, enc_max_us_ = 0, bytes_ = 0, log_us_ = 0;
};

}  // namespace hal
