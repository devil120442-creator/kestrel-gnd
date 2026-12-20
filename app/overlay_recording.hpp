#pragma once
// The HUD overlay track (the unified recording's track 3, ui/overlay_track.hpp)
// on both receivers: the same code drives the AR9311's LVGL View and the VRX
// Pro's GLES OSD, each of which captures its own layers into the encoder it is
// given (View::set_overlay, OSD::set_overlay).
//
// One encoder per file of an FPV recording: tick() sees the recorder's inbox
// start recording, or go on in a new file (a camera mode change), and gives the
// engine a fresh encoder - its first sample is a sync sample, so every file
// holds the whole HUD from its start. Screen recordings and playback exports do
// not record through the inbox, so they get nothing here.
//
// tick() runs on the thread allowed to call Engine::set_overlay: the AR9311's
// UI loop (the View is single-threaded); any thread on the VRX Pro (its OSD
// takes the encoder under its capture lock, so set_overlay(nullptr) returning
// means the capture let go).
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "dvr/camera_track.hpp"
#include "dvr/rec_tracks.hpp"
#include "ui/overlay_track.hpp"

namespace app {

// Samples to the recorder's inbox, on the recording's monotonic clock. The
// muxer times each sample by the next one, so a sample goes out as it comes.
// Only into the file its encoder started with: a sample deflated late must not
// land in the next file ahead of that file's sync sample.
class InboxOverlaySink final : public overlay::Sink {
public:
    InboxOverlaySink(dvr::RecInbox& inbox, int track) : inbox_(inbox), track_(track) {}
    void start(uint64_t origin_us, uint32_t file) { origin_ = origin_us; file_ = file; }
    void sample(const uint8_t* bytes, size_t size, uint64_t t_us, bool sync) override {
        if (inbox_.files() != file_) return;
        inbox_.put_sample(track_, std::vector<uint8_t>(bytes, bytes + size), origin_ + t_us, 0, sync);
    }
private:
    dvr::RecInbox& inbox_;
    int track_;
    uint64_t origin_ = 0;
    std::atomic<uint32_t> file_{0};
};

template <class Engine> class OverlayRecording {
public:
    // Before REC: the track is registered once, and every file opened from
    // then on has it.
    OverlayRecording(dvr::RecInbox& inbox, Engine& engine, overlay::Encoder::Options options = {})
        : inbox_(inbox), engine_(engine), options_(options),
          sink_(inbox, inbox.add_track("mett", dvr::rec::kOverlayMime, "fpvOS overlay")) {}
    ~OverlayRecording() { stop(); }
    OverlayRecording(const OverlayRecording&) = delete;
    OverlayRecording& operator=(const OverlayRecording&) = delete;

    void tick() {
        const bool on = inbox_.takes_samples();   // (not a screen recording: the HUD is in its picture)
        const uint32_t files = inbox_.files();
        // REC turns on before the recorder opens its file: the encoder starts
        // once the new file is open, not for the one before (a sync sample
        // nobody gets, the encoder made twice).
        if (!on) idle_files_ = files;
        if (encoder_ && (!on || files != files_)) stop();
        if (on && !encoder_ && files != idle_files_) {
            files_ = files;
            const uint64_t now = dvr::rec_now_us();
            sink_.start(now, files);
            encoder_ = std::make_unique<overlay::Encoder>(sink_, options_);
            encoder_->start(now);
            engine_.set_overlay(encoder_.get());
        }
    }

private:
    // The file is closed (or another one open): what is still queued has no
    // file to go to, so the encoder goes without draining (no wait on the UI
    // thread for a deflate nobody writes).
    void stop() {
        if (!encoder_) return;
        engine_.set_overlay(nullptr);
        const overlay::Stats s = encoder_->stats();
        printf("overlay: %llu samples (%llu sync), %llu KB, %llu frames dropped, deflate %llu ms, queue peak %zu KB\n",
               (unsigned long long)s.samples, (unsigned long long)s.syncs, (unsigned long long)(s.bytes >> 10),
               (unsigned long long)s.dropped, (unsigned long long)(s.deflate_us / 1000), s.queue_peak >> 10);
        encoder_.reset();
    }

    dvr::RecInbox& inbox_;
    Engine& engine_;
    overlay::Encoder::Options options_;
    InboxOverlaySink sink_;
    std::unique_ptr<overlay::Encoder> encoder_;
    uint32_t files_ = 0;
    uint32_t idle_files_ = 0;   // the file count while not recording
};

}  // namespace app
