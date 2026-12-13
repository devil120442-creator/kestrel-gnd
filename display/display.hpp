#pragma once
// The display as the rest of kestrel-gnd sees it: the screen's mode and the
// modes it offers, where the picture sits on it, its flips, and what a screen
// recording reads of it. The platform makes the one there is
// (platform/platform.hpp): display/drm (DrmDevice, KMS) on every box today,
// with the renderer (display/renderer) that puts the decoded pictures on it.
// The HUD's frames reach it through a layer of their own (display/hud_layer.hpp).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "hal/vdec.hpp"   // hal::Scanout, DecodedUnit
#include "display/cal_mode.hpp"
#include "display/refresh_sync.hpp"

class ScreenTap;

// Render cadence: measured from hardware flip-completion timestamps, so it captures
// what the eye sees regardless of whether a hiccup came from the link, decode, or
// display. stutters is cumulative; p99/max are over the rolling gap window (~2s @120fps).
struct RenderCadence {
    float p99_ms;
    float max_ms;
    uint32_t stutters;
};

// How the pictures reach the screen.
enum RenderMode {
    Disable,     // No rendering (benchmarking only)
    Atomic,      // V-Sync enabled (tear-free)
    FrontBuffer  // No V-Sync (lowest latency, tearing possible)
};

namespace display {

// A mode: its size and refresh, Hz.
// fast: drawn at the screen's fastest listed speed, then held (unlisted_modes).
// scan_ms: how long the screen takes to draw the picture, top to bottom (0: not said).
struct Mode { int w = 0, h = 0, hz = 0; bool fast = false; float scan_ms = 0; unsigned fast_base = 0; };

// The gallery shrinks the live picture into a tile on its strip: where the
// video plane goes instead of the picture rectangle, in screen pixels from
// the top left, and it may run off the screen (the strip scrolls it past the
// edge) - the plane is cut at the edge and the picture cut with it, so what
// shows is not squeezed. The HUD hands one with each frame (HudLayer::present),
// so the hole the HUD leaves for the picture and the picture's rectangle
// change together.
struct Tile { bool active = false; int x = 0, y = 0, w = 0, h = 0; };

// A flip's completion time and the gap since the one before.
struct FlipSample { uint64_t t_us; uint32_t gap_us; };


// FOLLOW's refresh, for a mode of mode_us and a camera frame of camera_us:
// one refresh per camera frame - or per half, third... of one, where the mode
// is that many times faster (a 60 fps camera on a 120 Hz mode: two) - each at
// most kFollowShorter shorter than the mode's (display/display_lock). 0 where
// FOLLOW does not hold (the camera faster than the mode).
constexpr double kFollowShorter = 0.005;
inline double follow_period_us(double mode_us, double camera_us) {
    if (mode_us <= 0 || camera_us <= 0 || camera_us < mode_us * (1 - kFollowShorter)) return 0;
    // How many refreshes a camera frame: counted against the shortest refresh
    // FOLLOW may make, so a camera a little faster than a whole multiple
    // (60.03 fps on a 120.000 Hz mode, 1.999 of them) still gets that multiple
    // and not one fewer (the 120 Hz screen run at 60).
    const double k = std::max(1.0, std::floor(camera_us / (mode_us * (1 - kFollowShorter)) + 1e-6));
    return std::max(camera_us / k, mode_us * (1 - kFollowShorter));
}

// The HUD frames the video flips picked up, and those replaced before one did
// (profiling: a replaced frame is a step of an animation the screen never shows).
struct HudFrames { uint64_t consumed = 0, superseded = 0; };

class Display : public hal::Scanout {
public:
    // ---- the screen -----------------------------------------------------------
    virtual bool has_output() const = 0;           // a screen is connected and set up
    virtual Mode mode() const = 0;                  // the mode it runs (0s without one)
    // The modes the screen offers, progressive only (interlaced ones do not
    // composite here), as it lists them; read without probing it (a probe
    // re-reads the EDID).
    virtual std::vector<Mode> modes() const = 0;
    // Standard HDMI timings the screen does not list but may well show (Caddx's
    // stock app drives them whatever the EDID says: display/kms/std_modes.h),
    // at sizes it lists: Screen Mode's "not listed" choices; and FAST ones (fast:
    // the screen's fastest listed lines, the frame made longer - kms_fast_mode).
    // None where the display cannot set a timing of its own.
    virtual std::vector<Mode> unlisted_modes() const { return {}; }
    // The mode running is one of those.
    virtual bool mode_unlisted() const { return false; }
    virtual int refresh_hz() const = 0;            // the mode's, rounded
    // One refresh, in microseconds: the frame being scanned out, which Refresh
    // Sync may make longer than the mode's.
    virtual double frame_period_us() const = 0;
    // The refresh the screen really runs at, Hz: vblanks counted between
    // flips a second or more apart, by the kernel's times (Refresh Sync's
    // longer frames in it). 0 while not known: no flip for a few seconds.
    virtual float measured_refresh_hz() const = 0;
    // The mode's own refresh, exact: its pixel clock over its total size, not
    // the rounded figure the mode is named by (0: no screen).
    virtual double mode_refresh_hz() const = 0;
    // Blocks until the next vblank: its sequence number and time (CLOCK_MONOTONIC us).
    virtual bool wait_vblank(uint32_t* seq, uint64_t* ts_us) = 0;
    // Refresh Sync changed (FOLLOW wants the fastest mode): Screen Mode Auto
    // chooses again.
    virtual void refollow() = 0;

    // ---- Calibrate Screen (display/calibration.hpp) ---------------------------
    // The modes to try on this screen at its size now, best first, for a
    // camera at camera_fps: at its rate, then 100, 120 and 60 Hz, the one it
    // lists, FAST ones and the standard timing - what the EDID rules out left
    // out. None where the display cannot set a timing of its own.
    virtual std::vector<CalMode> calibration_modes(int camera_fps) const { (void)camera_fps; return {}; }
    // The screen's fastest listed mode at its size now (where FOLLOW is tried).
    virtual std::string fastest_listed_key() const { return {}; }
    // The mode of a Screen Mode key on the screen now - Auto's following the
    // camera held while calibrating; calibrate_end: Auto again (""), or that
    // mode, kept.
    virtual void calibrate_show(const std::string& key) { (void)key; }
    virtual void calibrate_end(const std::string& key) { (void)key; }
    // The step's mode, if the display would not set it ("" if it did, or
    // none since last asked).
    virtual std::string take_calibrate_refused() { return {}; }

    // ---- Refresh Sync ------------------------------------------------------------
    virtual RefreshSync refresh_sync() const = 0;
    // Each setting on its own, from any thread; the mode before the display
    // starts too (Screen Mode Auto's first mode depends on it).
    virtual void set_sync_mode(int mode) = 0;
    // Calibrate Screen with no pictures coming: Refresh Sync held to pictures
    // made up at this rate, millihertz (0: none), so FOLLOW can be watched.
    virtual void simulate_pictures(int mhz) { (void)mhz; }
    virtual void set_sync_slice(int slice) = 0;
    virtual void set_sync_margin_us(int us) = 0;

    // ---- the picture ----------------------------------------------------------
    virtual int picture_scale() const = 0;          // Picture Size, % (100: full screen)
    virtual void set_picture_scale(int pct) = 0;    // 60..100, both planes
    // The scaled picture rectangle inside a base_w x base_h area, centred and
    // even-aligned: where the video plane goes, and the HUD's clip - so the
    // HUD's edge lands on exactly the pixels the scaled video ends on.
    virtual void picture_rect(int base_w, int base_h, int& x, int& y, int& w, int& h) const = 0;
    // The part of a tile that is on a sw x sh screen, aligned as the plane
    // needs it; false if none of it is. The HUD leaves exactly this as the
    // hole the picture shows through, so it is the plane's own arithmetic.
    virtual bool tile_on_screen(const Tile& t, int sw, int sh, int& x0, int& y0, int& x1, int& y1) const = 0;
    // The picture the screen is showing (null before the first), for drawing a second copy of it.
    virtual std::shared_ptr<DecodedUnit> shown_picture() = 0;
    // The HUD frame (the number its set_osd_fb took, 1 the first) and the picture (its air
    // capture time, us) that the newest landed flip put on screen together; false before one.
    // A HUD frame drawn for one picture goes up with a later one - the next flip carries it -
    // so what it draws against the world (the AR gates) is drawn for that later picture's time.
    virtual bool hud_with_picture(uint64_t* osd_gen, uint64_t* air_cap_us) { (void)osd_gen; (void)air_cap_us; return false; }
    // The number the newest set_osd_fb took (0 before one): the frame being drawn takes the next.
    virtual uint64_t last_osd_gen() { return 0; }

    // ---- its flips ------------------------------------------------------------
    // Called on the display's thread each time a flip has landed (the HUD
    // starts an animation frame right after one). Before the threads start,
    // and cleared (nullptr) before the caller goes.
    virtual void set_flip_hook(void (*hook)(void*), void* ctx) = 0;
    // Whether a flip is a picture reaching the screen (true with vsync):
    // otherwise its timing says nothing about smoothness.
    virtual bool flips_are_frames() const = 0;
    virtual RenderCadence get_render_cadence() = 0;
    // The flips since since_us, oldest first; and those newer than after_us
    // appended to out (the log is in time order).
    virtual void copy_flip_log(uint64_t since_us, std::vector<FlipSample>& out) = 0;
    virtual void append_flip_log_after(uint64_t after_us, std::vector<FlipSample>& out) = 0;
    virtual HudFrames hud_frames() const = 0;
    // How long HUD frames waited between being handed over and being
    // committed, since the last call: <5 <10 <20 <35 <60 more ms (KESTREL_PROF).
    virtual void take_hud_age_hist(uint32_t out[6]) = 0;

    // ---- a screen recording ---------------------------------------------------
    virtual ScreenTap& tap() = 0;                   // what the screen showed (display/screen_tap.hpp)
    virtual void start_screen_tap() = 0;            // seeded with what is on screen now
    // A HUD buffer's DMA-BUF (owned by the display) and pitch in bytes, -1 if none.
    virtual int osd_fb_dmabuf(uint32_t fb_id, uint32_t* stride) = 0;

    // ---- shutting down ---------------------------------------------------------
    virtual void cond_signal() = 0;                 // wakes whoever waits on a flip, as the app stops
    virtual void cleanup() = 0;                     // the screen let go, at exit
};

// What puts the decoded pictures on the display (display/renderer on KMS): a
// decoder's sink, run on a thread of its own.
class Presenter : public hal::FrameSink {
public:
    virtual void run() = 0;                         // until the stop signal
    // Before the display goes: what of it still reads the display stops (the
    // Refresh Sync thread). Idempotent.
    virtual void stop_display_lock() = 0;
};

}  // namespace display
