#pragma once
#include "hal/vdec.hpp"
#include "display/ascent_mode.hpp"
#include "base/damage.hpp"
#include "base/slice_stages.hpp"   // kLatSlices, PackedSlices
#include "display/refresh_sync.hpp"
#include <memory>
#include <stdexcept>
#include <string>

namespace display {
class ScreenError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
// Video DMA-BUF and ARGB UI have independent producers. Hardware blends them
// at scanout; the presenter retains each buffer until flip completion.
class PlaneScreen : public hal::FrameSink {
  public:
    // Copies into a free UI scanout buffer on the caller's thread. Never waits
    // for video or a vblank; a busy ring drops the update rather than video.
    virtual void overlay(const uint32_t *argb, unsigned width, unsigned height) = 0;
    virtual void overlay_damage(const uint32_t *argb, unsigned width, unsigned height,
                                const std::vector<base::Damage>&) { overlay(argb, width, height); }
    // Where the UI's pixels go on the screen (Picture Size): overlay() then
    // takes w x h pixels, placed at x, y. Before the first overlay(). Only
    // where the screen can place it (true).
    virtual bool place_ui(unsigned x, unsigned y, unsigned w, unsigned h) { return !x && !y && !w && !h; }
    // Recorded playback may intentionally stop feeding while paused. Keep its
    // last picture until an explicit decoder flush; live reception times out.
    virtual void hold_video(bool) {}
    // DISPLAY > No Signal > LAST PICTURE: live pictures kept however old,
    // not dropped after 2 s (IDLE SCREEN drops them, the idle screen follows).
    virtual void keep_last_picture(bool) {}
    // Which air unit the pictures come from (its radio MAC, hex): a screen
    // that follows the camera keeps each one's camera rate.
    virtual void set_source(const std::string&) {}
    struct VideoStats {
        uint64_t stamp_us = 0;
        int width = 0, height = 0, fps = 0;
        float latency_ms = -1;
        // Each slice's latency, top first, the medians over the last second's
        // pictures timed slice by slice (as the VRX Pro's LatencyRing::
        // slice_medians): how many (0: not timed so, or fewer than two).
        int nslices = 0;
        float slice_ms[kLatSlices] = {0, 0, 0, 0};
        uint64_t pts_us = 0; // timestamp of the last completed video flip
        uint64_t frames = 0; // pictures shown so far
        // The last decoded picture this pipeline could not scan out (its size
        // or format): dropped, not shown, not a display failure.
        uint64_t rejected_us = 0;
        int rejected_width = 0, rejected_height = 0;
    };
    virtual VideoStats video_stats() const { return {}; }
    // Each picture as it first went up, for the stats screen (app/ascent_stats):
    // its way from capture to the screen, ms, as the VRX Pro's renderer splits
    // it - encode (capture to encoder out, the air unit's), RF (encoder out to
    // here), decode (here to decoded) and display (decoded to its vblank, of
    // which disp_wait_ms waiting for its turn before the commit).
    struct ShownPicture {
        uint64_t vblank_us = 0;      // the vblank it went up at (CLOCK_MONOTONIC)
        uint64_t cap_us = 0;         // its capture on our clock (0: not known)
        float enc_ms = 0, rf_ms = 0, dec_ms = 0, dec_wait_ms = 0, disp_ms = 0, disp_wait_ms = 0;
        float exp_ms = 0, read_ms = 0;   // the exposure before its capture, the sensor reading its first slice (0: not known)
        // Each slice on its own (base/slice_times.hpp picture_slices): how
        // many (0: not timed so), their totals and stages, ms.
        uint8_t nslices = 0;
        PackedSlices slices;
        bool air = false;            // the air part known (the radio clock checked)
        bool key = false;
        uint16_t skipped = 0;        // pictures before it never shown (overtaken)
    };
    // Those since the last call, oldest first, appended to out; a screen that
    // keeps none adds nothing.
    virtual void take_shown(std::vector<ShownPicture>&) {}
    // A screen that follows the camera by its clock (display/clock_lock.hpp):
    // where it stands, as of its last 5 s report.
    struct ScreenLock {
        bool on = false;             // following a camera now
        float trim_ppm = 0, camera_ppm = 0;
        float slack_p05_ms = 0, slack_p50_ms = 0, target_ms = 0;   // pictures ready before the deadline
        float refresh_us = 0;        // the refresh as it runs (0: not known)
        unsigned late = 0, late_flips = 0, replaced = 0;   // in that report's 5 s
        uint64_t stamp_us = 0;       // when (0: never)
    };
    virtual ScreenLock screen_lock() const { return {}; }
    virtual bool supports_mode(AscentMode mode) const { return mode == AscentMode{}; }
    // The firmware can put the screen in it (whether or not it is offered).
    virtual bool can_drive(AscentMode mode) const { return supports_mode(mode); }
    // The screen's EDID lists it.
    virtual bool lists_mode(AscentMode mode) const { return supports_mode(mode); }
    // It lists that size at about that rate, by other timings than the ones
    // sent (near_ascent_timing), and not lists_mode's.
    virtual bool lists_near(AscentMode mode) const { (void)mode; return false; }
    // DISPLAY > Refresh Sync, as saved (display/sync_verified.hpp): 0 OFF,
    // 2 FOLLOW, 3 LEAD, 4 AUTO; follow_ok: calibration saw this screen take
    // FOLLOW (without it FOLLOW never runs, AUTO runs LEAD). Set before run()
    // for the screen's first modeset. What runs, and how it holds.
    virtual void set_sync_mode(int mode, bool follow_ok) { (void)mode; (void)follow_ok; }
    virtual RefreshSync sync_status() const { return {}; }
    // Calibrate Screen's FOLLOW step: whether this screen's display can
    // follow at all, and FOLLOW's moves made up while on (no camera needed).
    virtual bool can_follow() const { return false; }
    virtual void calibrate_follow(bool on) { (void)on; }
    virtual void run() = 0;
    virtual uint64_t presented() const = 0;
    // Completed flips which replaced the UI buffer, independently of video.
    virtual uint64_t overlay_presented() const { return 0; }
    virtual bool failed() const = 0;
};
} // namespace display
