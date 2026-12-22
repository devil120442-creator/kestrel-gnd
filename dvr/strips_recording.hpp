#pragma once
// The recording on AR9311 receivers with an encoder: the decoded pictures -
// the ones on the screen, joined strips or whole pictures - coded again by
// the receiver's own encoder. One kind of file whatever the air unit sends:
// plays anywhere, a keyframe a second.
//
// Strips are no one stream to record: each is its own, of its own rows, coded
// past each join. Before this, REC asked the air unit for whole pictures and,
// at stop, for strips again - and each switch cost the live picture ~0.4 s
// (the air unit's encoders made anew, the receiver's decoders swapped, a
// keyframe waited for): black, and the link warning's red edge. Now the air
// unit keeps its strips, and starting or stopping a recording changes nothing
// the pilot sees. Whole pictures are recorded the same way (not as they came,
// with intra refresh's one keyframe), so every recording seeks.
//
// The screen comes first: each picture goes to it before the encoder is
// offered it, and the encoder takes one only while it has none in hand - a
// picture it cannot take is left out of the recording, never waited for.
// The recording's pictures are timed by when they came (their durations
// follow), so one left out is a picture shown longer, not a jump.
//
// The air unit's IMU samples (its suffix SEI) go into the re-encoded picture
// they came with, so the gyro track is as before: by the strips' picture
// number (sei), or by the air unit's capture stamp for whole pictures
// (sei_at_capture, through SeiTap on the radio's video).
//
// An encoder that cannot be had (none, or no codec memory) says so (failed):
// the stream is then recorded as it comes, and the radio asks the air unit
// for whole pictures while recording, as before.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "base/bus.hpp"
#include "dvr/recording_target.hpp"
#include "hal/picture_encoder.hpp"
#include "hal/vdec.hpp"

namespace dvr {

using hal::PictureEncoder;

class StripsRecording final : public hal::FrameSink {
public:
    using MakeEncoder = std::function<std::unique_ptr<PictureEncoder>(PictureEncoder::Output)>;
    StripsRecording(std::shared_ptr<hal::FrameSink> screen, RecordingTarget& target, const MakeEncoder& make)
        : screen_(std::move(screen)), target_(target), enc_(make([this](PictureEncoder::Coded&& c) { coded(std::move(c)); })) {}

    // ---- hal::FrameSink, from the joiner's thread ----
    void queue_frame(std::shared_ptr<DecodedUnit> du) override {
        // Its time: its capture by the radio clock (as the stream recording
        // times its pictures), else when its top strip came - which jitters
        // by the radio's few ms, too much for even durations.
        const uint64_t us = !du ? 0 : du->slices && du->slices->frame_cap_us ? du->slices->frame_cap_us : du->recv_ts;
        std::shared_ptr<DecodedUnit> mine = du;
        screen_->queue_frame(std::move(du));   // the screen first
        if (!mine || !enc_ || as_it_comes_) return;
        learn_fps(us);
        // Under the lock with ended(), from another thread: a picture offered
        // as the recording stops would open the encoder again after it closed.
        std::lock_guard<std::mutex> ek(enc_m_);
        if (as_it_comes_) return;
        const bool rec = target_.is_recording();
        const uint64_t session = target_.session();
        if (!rec) {
            if (open_) close_encoder();
            get_ready(*mine);
            return;
        }
        if (open_ && session != session_.load()) enc_->new_stream();   // a new recording: a new keyframe
        if (!open_ && ready_ && !fits(*mine)) enc_->new_stream();
        session_ = session;
        open_ = true;
        const uint64_t air_cap = mine->slices ? mine->slices->air_cap_us : 0;
        const int64_t pic = (int64_t)mine->pts;
        if (enc_->offer(mine, us, fps_)) {
            offered_++;
            if (air_cap) {
                std::lock_guard<std::mutex> lk(sei_m_);
                caps_[(uint64_t)pic % kSei] = {pic, air_cap};
            }
        } else skipped_++;
    }
    void request_flush() override {
        // The encoder lets go of the picture but stays open (open_): it is
        // closed when the recording ends, as ever.
        if (!enc_) { screen_->request_flush(); return; }
        // One opened ahead gives its memory back: the decoder may be about to
        // ask for more. It is opened again once pictures have settled.
        if (!target_.is_recording()) keep_closed();
        enc_->release();
        ended();
        screen_->request_flush();
    }

    // The encoder closed (its codec memory given back) if the recording it was
    // open for has ended. Pictures see to it as they come; the app's loop
    // calls this too, for a recording stopped with no picture after it (the
    // link gone), and for a camera mode it is not used in. Any thread; never
    // waits for the encoder.
    void ended() {
        if (!enc_) return;
        std::lock_guard<std::mutex> ek(enc_m_);
        if (as_it_comes_) settled_ = 0;
        if ((open_ && !target_.is_recording()) || (as_it_comes_ && (open_ || ready_))) close_encoder();
    }

    // Whether the encoder may be open ahead of a recording: the app's loop
    // says, each time round (not without a card, nor while something else
    // needs the codec's memory). Opened so once pictures have come steadily
    // for kSettled of them: REC then records from its first picture on, and
    // makes no room in memory just as the flight starts. Not before the first
    // call.
    void allow_ahead(bool on) {
        if (!enc_ || on == ahead_ok_.load()) return;
        std::lock_guard<std::mutex> ek(enc_m_);
        ahead_ok_ = on;
        settled_ = 0;
        if (!on && !open_ && ready_) close_encoder();
    }
    static constexpr int kSettled = 120;

    // The camera's mode, as the stream's headers say it (0: not known): from
    // the radio's thread, ahead of the mode's first picture, so that DvrSink
    // and the encoder change over between the same two pictures (said by the
    // app's loop, a file of three pictures was left behind). It never waits:
    // ended(), from the app's loop, closes the encoder. One codec decodes the live picture
    // and encodes the recording, and at 1080p100 it cannot do both: the live
    // picture stood still every 1.7 s and the clip had half its pictures
    // (Nano VRX, 12-22). Above kMaxPixels a second the stream is recorded as
    // it comes instead (available() false: DvrSink takes it). A change while recording goes on in a new file: the two sources'
    // parameter sets differ.
    static constexpr uint64_t kMaxPixels = 140000000;   // 1080p60 124 M, 720p120 111 M; 864p120 159 M, 1080p100 207 M
    static bool too_fast(int lines, int fps) {
        return lines > 0 && fps > 0 && uint64_t(lines) * uint64_t(lines) * 16 / 9 * uint64_t(fps) > kMaxPixels;
    }
    void camera_mode(int lines, int fps) {
        if (!enc_ || lines <= 0 || fps <= 0) return;
        mode_fps_ = fps;
        const bool as_it_comes = too_fast(lines, fps);
        if (as_it_comes == as_it_comes_.load()) return;
        source_++;   // first: what the encoder still hands out is the last source's
        as_it_comes_ = as_it_comes;
        printf("DVR: %d lines at %d fps - %s\n", lines, fps,
               as_it_comes ? "recordings are of the stream as it comes" : "recordings are of the decoded pictures");
    }

    // The air unit's suffix SEI that came with picture pic (its IMU samples),
    // no start code - from the radio thread.
    void sei(int64_t pic, const uint8_t* nal, size_t len) {
        if (!len || len > 4096) return;
        std::lock_guard<std::mutex> lk(sei_m_);
        Sei& s = sei_[(uint64_t)pic % kSei];
        if (s.pic != pic) { s.pic = pic; s.bytes.clear(); }
        static const uint8_t sc[4] = {0, 0, 0, 1};
        s.bytes.insert(s.bytes.end(), sc, sc + 4);
        s.bytes.insert(s.bytes.end(), nal, nal + len);
    }

    // The same for a whole picture, by the air unit's capture stamp of it
    // (its clock) - from the radio thread.
    void sei_at_capture(uint64_t air_cap_us, const uint8_t* nal, size_t len) {
        if (!air_cap_us || !len || len > 4096) return;
        std::lock_guard<std::mutex> lk(sei_m_);
        // Stamps are not dense: the slot already its, else the next in turn.
        Sei* at = nullptr;
        for (Sei& x : sei_cap_) if (x.pic == (int64_t)air_cap_us) at = &x;
        if (!at) {
            at = &sei_cap_[cap_next_++ % kSei];
            at->pic = (int64_t)air_cap_us;
            at->bytes.clear();
        }
        Sei& s = *at;
        static const uint8_t sc[4] = {0, 0, 0, 1};
        s.bytes.insert(s.bytes.end(), sc, sc + 4);
        s.bytes.insert(s.bytes.end(), nal, nal + len);
    }

    // The recording is made from the decoded pictures (no stream recorded as
    // it comes, no switch to whole pictures): an encoder that has not failed.
    // And a camera mode the codec has time to encode as well.
    bool available() const { return enc_ && !enc_->failed() && !as_it_comes_; }

    unsigned long offered() const { return offered_; }
    unsigned long skipped() const { return skipped_; }

private:
    // enc_m_ held.
    void close_encoder() {
        enc_->new_stream();
        open_ = ready_ = false;
        settled_ = 0;
    }
    void keep_closed() {
        std::lock_guard<std::mutex> ek(enc_m_);
        if (!open_ && ready_) close_encoder();
        settled_ = 0;
    }
    // Opened ahead for pictures such as du (their rate learnt within a
    // picture or two: the encoder's rate control is given it once).
    bool fits(const DecodedUnit& du) const {
        return du.width == ready_w_ && du.height == ready_h_ && std::abs(fps_ - ready_fps_) <= 2;
    }
    // Not recording, picture du come: the encoder opened ahead when it is time.
    void get_ready(const DecodedUnit& du) {
        if (ready_ && !fits(du)) close_encoder();   // another camera mode
        if (ready_ || !ahead_ok_ || ++settled_ < kSettled) return;
        ready_ = true;   // (or it could not be opened: REC tries again)
        ready_w_ = du.width;
        ready_h_ = du.height;
        ready_fps_ = fps_;
        enc_->prepare(du, fps_);
    }

    // From the encoder's thread: into the recording it was made for.
    void coded(PictureEncoder::Coded&& c) {
        if (!c.au || c.au->empty()) return;
        const uint64_t session = session_.load();
        const uint32_t source = source_.load();
        if (as_it_comes_ || !target_.is_recording() || target_.session() != session) return;
        // Each recording's sets at its first keyframe (the recorder may have
        // had the air unit's whole pictures' since), and again if they change.
        // A keyframe brings its sets (the encoder prepends them): by its
        // flag, or by the sets themselves where a driver sets no flag.
        {
            auto ps = param_sets(*c.au);
            if (!ps.empty() && (ps != last_ps_ || ps_session_ != session || ps_source_ != source)) {
                last_ps_ = ps;
                ps_session_ = session;
                ps_source_ = source;
                target_.set_parameter_sets(ps);
            }
        }
        if (ps_session_ != session || ps_source_ != source) return;   // not before its first keyframe
        {
            std::lock_guard<std::mutex> lk(sei_m_);
            auto take = [&](Sei& s, int64_t key) {
                if (s.pic != key || s.bytes.empty()) return;
                c.au->insert(c.au->end(), s.bytes.begin(), s.bytes.end());
                s.bytes.clear();
            };
            take(sei_[(uint64_t)c.pic % kSei], c.pic);
            const Cap& cap = caps_[(uint64_t)c.pic % kSei];
            if (cap.pic == c.pic)
                for (Sei& x : sei_cap_) take(x, (int64_t)cap.air_us);
        }
        target_.feed(std::move(c.au), c.us);
    }

    // Its VPS, SPS and PPS (Annex-B, each with its start code).
    static std::vector<std::vector<uint8_t>> param_sets(const std::vector<uint8_t>& au) {
        std::vector<std::vector<uint8_t>> out;
        const size_t n = au.size();
        size_t i = 0;
        auto next_sc = [&](size_t from) {
            for (size_t j = from; j + 3 <= n; j++)
                if (au[j] == 0 && au[j + 1] == 0 && au[j + 2] == 1) return j;
            return n;
        };
        i = next_sc(0);
        while (i < n) {
            const size_t start = i + 3;
            // A slice: the sets are before it. Seen by its header, before
            // looking for its end - a picture without sets was scanned to
            // its last byte (2.4 MB/s at 20 Mbit/s) to find nothing.
            if (start < n && ((au[start] >> 1) & 0x3f) < 32) break;
            size_t end = next_sc(start);
            size_t stop = end;
            while (stop > start && au[stop - 1] == 0) stop--;   // a 4-byte start code's leading zero
            if (start < stop) {
                const int type = (au[start] >> 1) & 0x3f;
                if (type == 32 || type == 33 || type == 34) {
                    std::vector<uint8_t> ps = {0, 0, 0, 1};
                    ps.insert(ps.end(), au.begin() + (long)start, au.begin() + (long)stop);
                    out.push_back(std::move(ps));
                }
            }
            i = end;
        }
        return out;
    }

    // The pictures' rate: what the encoder's rate control is given. The
    // camera's mode where it is known, else from when they came - which a few
    // late pictures move, and one opened ahead was opened again for it.
    void learn_fps(uint64_t us) {
        if (const int fps = mode_fps_) {
            fps_ = std::clamp(fps, 10, 120);
            last_us_ = gap_us_ = 0;
            return;
        }
        if (last_us_ && us > last_us_) {
            const uint64_t d = us - last_us_;
            if (d > 2000 && d < 100000) {
                gap_us_ = gap_us_ ? (gap_us_ * 15 + d) / 16 : d;
                fps_ = (int)((1000000 + gap_us_ / 2) / gap_us_);
                if (fps_ < 10) fps_ = 10;
                if (fps_ > 120) fps_ = 120;
            }
        }
        last_us_ = us;
    }

    std::shared_ptr<hal::FrameSink> screen_;
    RecordingTarget& target_;
    std::unique_ptr<PictureEncoder> enc_;
    std::mutex enc_m_;                    // open_, and what the encoder is told with it
    bool open_ = false;                   // offered pictures since it was last closed
    bool ready_ = false;                  // opened ahead since then
    uint32_t ready_w_ = 0, ready_h_ = 0;
    int ready_fps_ = 0;
    int settled_ = 0;                     // pictures since it could have been
    std::atomic<bool> ahead_ok_{false};
    std::atomic<bool> as_it_comes_{false};   // too fast a mode to encode: DvrSink records the stream
    std::atomic<int> mode_fps_{0};
    std::atomic<uint32_t> source_{0};     // counts the changes between the two
    std::atomic<uint64_t> session_{0};    // the recording the encoder works for
    std::vector<std::vector<uint8_t>> last_ps_;   // the encoder's thread...
    uint64_t ps_session_ = 0;                     // ...the recording they went to...
    uint32_t ps_source_ = 0;                      // ...and source_ then: the stream's own came since
    uint64_t last_us_ = 0, gap_us_ = 0;
    int fps_ = 60;
    unsigned long offered_ = 0, skipped_ = 0;

    struct Sei {
        int64_t pic = -1;
        std::vector<uint8_t> bytes;   // Annex-B
    };
    struct Cap {
        int64_t pic = -1;
        uint64_t air_us = 0;          // the air unit's capture stamp of it
    };
    static constexpr int kSei = 16;
    std::mutex sei_m_;
    Sei sei_[kSei];                   // by the strips' picture number
    Sei sei_cap_[kSei];               // by the air unit's capture stamp (whole pictures)
    Cap caps_[kSei];                  // each picture offered: its capture stamp
    unsigned cap_next_ = 0;
};

// The air unit's suffix SEI of whole pictures, from the radio's video into the
// recording (the picture's pts there is its capture stamp, its clock).
class SeiTap final : public bus::VideoSink {
public:
    explicit SeiTap(std::shared_ptr<StripsRecording> rec) : rec_(std::move(rec)) {}
    void on_suffix_sei(const uint8_t* nal, size_t len, uint64_t pts) override { rec_->sei_at_capture(pts, nal, len); }
    bool wants_pictures() const override { return false; }

private:
    std::shared_ptr<StripsRecording> rec_;
};

}  // namespace dvr
