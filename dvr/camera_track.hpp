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
//   - a picture's duration: the time to the next one, snapped to nominal.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "dvr/param_sets.hpp"
// minimp4.h stays out of this header: it declares its box enum outside its
// include guard, so a file may include it once only (dvr.hpp does).

class DvrWriter;

namespace dvr {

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
    int write_picture(const uint8_t* p, size_t n, int d);
    // The recording's AAC audio track (CX10 r42/r76), added after open()
    // and before the first picture/fragment so it is in the moov from
    // the start: timescale ticks a second, channels, the
    // AudioSpecificConfig as DSI, each sample's default duration in
    // timescale ticks. Returns the muxer track id, or -1 when refused
    // (nothing open, or the muxer said no) - the file then records
    // video only. A track no sample reaches is dropped when the file
    // is made plain, and kept empty in a fragmented (power-cut) file.
    int add_audio_track(int timescale, int channels, const uint8_t* dsi, int dsi_bytes,
                        int default_duration);
    // One audio sample on a track from add_audio_track(), duration in
    // its timescale ticks: the muxer's status, as write_picture().
    int write_audio(int track, const uint8_t* p, size_t n, int duration);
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
};

}  // namespace dvr
