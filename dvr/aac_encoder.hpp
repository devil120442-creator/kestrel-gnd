#pragma once
// AAC-LC encoder for the DVR audio track: vo-aacenc 0.1.3 (Apache-2.0,
// third_party/vo-aacenc) statically linked, raw AAC frames out (no ADTS;
// the MP4 muxer carries the AudioSpecificConfig as the track DSI).
//
// Format choice (CX10 r57): stock air units actually send AAC-LC
// 8 kHz mono 16 kbit/s (fmt 2, one 1024-sample frame per packet), so
// the DVR audio track is 8 kHz mono and fmt 2 frames pass through
// unchanged. G.726 (fmt 3, other models) is decoded and encoded at
// the same 8 kHz by this encoder, so one track serves both. An 8 kHz
// AAC-LC track is refused by some players (r42 chose 16 kHz for that
// reason); decoding fmt 2 to re-encode at 16 kHz needs an AAC decoder
// we do not ship (faad2 is GPL-2.0-only), so passthrough is the r57
// validation step: it proves the packet path and is audible in
// ffmpeg/mpv-class players. Encoder load is negligible either way.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dvr {

class AacEncoder {
public:
    static constexpr int kSampleRate = 8000;
    static constexpr int kChannels = 1;
    static constexpr int kBitrate = 16000;
    static constexpr int kFrameSamples = 1024;   // per channel, AAC-LC

    AacEncoder();
    ~AacEncoder();
    AacEncoder(const AacEncoder&) = delete;
    AacEncoder& operator=(const AacEncoder&) = delete;

    bool ok() const { return handle_ != nullptr; }
    // Encode exactly kFrameSamples mono samples; appends one raw AAC
    // frame to `out` (cleared first). False on encoder failure.
    bool encode(const int16_t* pcm, std::vector<uint8_t>& out);
    // AudioSpecificConfig for the MP4 track DSI: AAC-LC (2), 8 kHz
    // (sampling index 11), mono (1) -> 0x15 0x88.
    static constexpr uint8_t kDsi[2] = {0x15, 0x88};

private:
    void* handle_ = nullptr;
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace dvr
