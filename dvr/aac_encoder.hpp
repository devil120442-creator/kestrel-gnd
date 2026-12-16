#pragma once
// AAC-LC encoder for the DVR audio track, through vo-aacenc (the
// Buildroot package of that name; cmake/ascent.cmake finds it and
// defines KESTREL_HAVE_VO_AACENC). Raw AAC frames out (no ADTS; the
// MP4 muxer carries the AudioSpecificConfig as the track DSI).
//
// The track is 8 kHz mono because that is what the air unit sends:
// fmt 3 is G.726 at 8 kHz mono (dvr/g726.hpp), decoded and encoded
// here at the same rate. Some players refuse an 8 kHz AAC-LC track;
// ffmpeg/mpv-class players and the gallery take it.
//
// Built without vo-aacenc, ok() is false and the recorder writes a
// video-only file exactly as before audio existed.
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
    // Encode exactly kFrameSamples mono samples; one raw AAC frame
    // into `out` (cleared first). False on encoder failure.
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
