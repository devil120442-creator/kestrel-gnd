#pragma once
// An encoder of decoded pictures, one at a time on a thread of its own: what
// the recording codes the receiver's pictures with (dvr/strips_recording; the
// AR9311's hal/artosyn/wave5_rec_encoder).
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "hal/picture.hpp"

namespace hal {

class PictureEncoder {
public:
    struct Coded {
        std::shared_ptr<std::vector<uint8_t>> au;   // Annex-B, its parameter sets first on a keyframe
        uint64_t us = 0;                            // when its picture came (offer's us)
        int64_t pic = -1;                           // its picture's number (DecodedUnit::pts)
        bool key = false;
    };
    using Output = std::function<void(Coded&&)>;   // from the encoder's thread
    virtual ~PictureEncoder() = default;
    // du taken if the encoder has no picture in hand; false: busy, failed or
    // not open yet (it then opens, holding no picture) - left out. Never waits.
    virtual bool offer(const std::shared_ptr<DecodedUnit>& du, uint64_t us, int fps) = 0;
    // Opened ahead of a recording, for pictures as du's (nothing of du is
    // kept): opening takes the time a full memory needs to make room, and
    // that at REC start left the first pictures out. Never waits; failing
    // costs nothing, the recording then opens it.
    virtual void prepare(const DecodedUnit& du, int fps) { (void)du; (void)fps; }
    // A recording ended, or another starts: the next picture offered is a
    // keyframe, its parameter sets first. Never waits.
    virtual void new_stream() = 0;
    // Lets go of every picture now, waiting for one being encoded (the
    // joiner freeing its buffers).
    virtual void release() = 0;
    // It could not be opened: the stream is recorded as it comes.
    virtual bool failed() const = 0;
};

}  // namespace hal
