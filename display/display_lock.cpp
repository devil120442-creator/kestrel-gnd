#include "display/display_lock.hpp"
#include "display/camera_period.hpp"
#include "display/lock_step.hpp"
#include "display/lock_target.hpp"
#include "display/settings.hpp"
#include "display/drm.hpp"
#include "hal/frame_length.hpp"
#include "base/camera_lead.hpp"
#include "base/frame_mode.hpp"
#include "base/settings.hpp"
#include "base/scheduling_helper.hpp"
#include "base/time_util.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>

std::atomic<int> g_display_lock{0};
std::atomic<int> g_display_lock_slice{1};
std::atomic<int> g_display_lock_margin_us{0};
std::atomic<int> g_display_lock_sim_mhz{0};
std::atomic<float> g_dl_mode_hz{0}, g_dl_camera_fps{0};
std::atomic<bool> g_dl_holding{false};
std::atomic<const char*> g_dl_why{nullptr};

namespace {
const uint64_t kWindowUs = 2000000;       // arrivals looked at: the last 2 s
const size_t kMinSamples = 50;
const double kFreeShorter = display::kFollowShorter;   // FOLLOW: frames at most this much shorter than the mode's
// (What a better position is worth, and a dropped picture: lock_target.hpp.)

double wrap(double x, double P) { return display::lock_wrap(x, P); }   // into [-P/2, P/2)
double mod(double x, double P) { return display::lock_mod(x, P); }
}

DisplayLock::DisplayLock(std::shared_ptr<DrmDevice> dev, Settings& settings, double cutoff_us)
    : dev_(dev), settings_(settings), cutoff_us_(cutoff_us), lead_(cutoff_us, "display lock") {}

DisplayLock::~DisplayLock() {
    stop();
}

void DisplayLock::start() {
    if (run_.exchange(true)) return;
    th_ = std::thread(&DisplayLock::run, this);
}

void DisplayLock::stop() {
    if (!run_.exchange(false)) return;
    if (th_.joinable()) th_.join();
}

void DisplayLock::note_unit(uint64_t pts, bool early, uint64_t t_us, uint64_t last_in_us, bool halves, uint64_t cap_us,
                            uint64_t air_cap_us) {
    std::lock_guard<std::mutex> lk(m_);
    if (early) {
        early_pts_ = pts;
        early_t_ = t_us;
        return;
    }
    if (pts == last_pts_) return;
    last_pts_ = pts;
    const int mode = (g_camera_lines.load(std::memory_order_relaxed) << 16) | g_camera_fps.load(std::memory_order_relaxed);
    if (mode != caps_mode_) {
        caps_.clear();
        caps_mode_ = mode;
    }
    if (cap_us && (caps_.empty() || cap_us > caps_.back())) {
        caps_.push_back(cap_us);
        while (caps_.front() + 10000000 < cap_us) caps_.pop_front();
    }
    uint64_t ready = t_us;
    // DISPLAY > Sync To SLICE 2: the whole picture's time, so the refresh
    // follows the last slice (its top waits for it there, or goes up a
    // refresh before).
    const bool by_top = g_display_lock_slice.load(std::memory_order_relaxed) != 2;
    if (pts == early_pts_ && by_top) ready = halves ? early_t_ : last_in_us ? std::min(t_us, std::max(early_t_, last_in_us)) : t_us;
    if (arrivals_in_.size() < 1000) arrivals_in_.push_back({ready, air_cap_us});
}

// The span of the stamps over the pictures it holds, those counted from the
// median gap (a picture lost is a gap of two): a stamp's error over a thousand.
double DisplayLock::camera_period_us() {
    std::vector<uint64_t> c;
    {
        std::lock_guard<std::mutex> lk(m_);
        c.assign(caps_.begin(), caps_.end());
    }
    return display::camera_period(c);
}

// The display controller's frame length, from the HAL; false where it has none.
bool DisplayLock::map_register() {
    fl_ = hal::map_frame_length(dev_->output_list->crtc_index);
    return fl_ != nullptr;
}

// Whether to hold the phase now: turned on for this screen, no VRR, and the
// screen able to keep in step at all.
// NUDGE: the refresh a whole multiple of the camera's frame rate - otherwise the
// pictures sweep through the refresh far faster than a line a frame follows.
// FOLLOW: the screen's mode no more than 0.5% slower than the camera (frames
// made shorter than the mode's by at most that, kFreeShorter), and no more
// than twice as fast.
// LEAD: an air unit that holds its camera to a grid (its info's camlock=), the
// refresh a whole multiple of the camera's frame rate as for NUDGE - the
// camera is moved by a fraction of a percent, not to another rate - and
// kLeadHeadroom slower than the fastest that camera goes.
bool DisplayLock::usable(int lock, double Pm, double Pc, const char **why) {
    if (!lock) { *why = "off"; return false; }
    if (dev_->vrr_active()) { *why = "not with VRR"; return false; }
    if (Pc <= 0) { *why = "waiting for the camera's frame rate"; return false; }
    if (lock == 3) return display::LeadRunner::usable(Pm, Pc, why);
    if (!fl_) { *why = "this display controller's frame length cannot be set"; return false; }
    if (lock == 2) {
        if (Pc < Pm * (1 - kFreeShorter)) { *why = "the camera is faster than the screen's mode"; return false; }
        return true;
    }
    const double k = std::round(Pc / Pm);
    if (k < 1 || std::fabs(Pc - k * Pm) > 0.01 * Pc) {
        *why = "the refresh is not a whole multiple of the camera's frame rate";
        return false;
    }
    return true;
}

// The frame being scanned out d lines longer (d < 0: shorter), from now. Under
// the mode-change lock, so never over a modeset's own value, and only in the
// first half of the frame: a total set while the scan-out is already past it
// runs the frame to the counter's end (a 33 ms frame once, in a test that
// wrote at any time).
bool DisplayLock::write_lines(int d, uint64_t vb_us, double P) {
    if (!fl_) return false;
    std::lock_guard<std::mutex> lk(dev_->crtc_mode_m);
    const drmModeModeInfo &m = dev_->output_list->mode;
    if (m.vtotal != mode_vtotal_ || m.clock != mode_clock_) return false;
    const uint64_t now = get_time_us();
    if (now < vb_us || (double)(now - vb_us) >= P / 2) return false;
    fl_->set_total((int)mode_vtotal_ + d);
    d_ = d;
    released_ = false;
    return true;
}

// The mode's own value without the immediate bit, a frame after it went in with
// it: the driver's own writes then latch at a frame boundary as they always did.
void DisplayLock::release() {
    std::lock_guard<std::mutex> lk(dev_->crtc_mode_m);
    const drmModeModeInfo &m = dev_->output_list->mode;
    if (fl_ && m.vtotal == mode_vtotal_ && m.clock == mode_clock_) fl_->restore();
    released_ = true;
}

// LEAD off: the air unit's camera back at its own rate (said once).
void DisplayLock::lead_off() { lead_.stop(); }

// Where the vblank should be, as a shift on the same reference as the samples
// (lock_target.hpp): the commit deadline just after the pictures. Also the
// expected wait and the share of pictures past the deadline where it is now.
double DisplayLock::target_offset(double P, double G, double *wait_now, double *late_now) {
    std::vector<double> u;
    u.reserve(win_.size());
    for (const Sample &s : win_) u.push_back(s.u);
    return display::lock_target(u, P, cutoff_us_, G, wait_now, late_now);
}

void DisplayLock::run() {
    SchedulingHelper::configure_thread(SchedulingHelper::ThreadRole::DrmEvent);
    map_register();                   // none here: LEAD only, which leaves the screen alone

    uint64_t vb_prev = 0;
    uint32_t seq_prev = 0;
    double G = 0;                     // vblank shift applied so far, us (mod the grid's period)
    double target = 0;
    bool have_target = false, moving = false, locked_said = false;
    int frames = 0;
    const char *why_said = "";       // nothing said yet
    uint64_t log_t = 0, cam_t = 0;
    double moved_us = 0;              // since the last log line
    double pc_last = 0, pc_known = 0; // the camera's period: last measured, and in use
    double trim = 0;                  // FOLLOW: lines learned on top of the period's (its error)
    double aim_us = 0;                // test: the vblank this much earlier than the best (A/B)
    uint64_t aim_t = 0;
    int pc_mode = -1;                 // (lines << 16) | fps pc_known is of
    int dir_said = 0;                 // NUDGE: the way frames were last said to move (1 longer, -1 shorter)
    bool was_lead = false;            // LEAD ran the last pass
    uint64_t lead_t = 0;              // ... and when (the camera is not at its own rate for a while after)
    std::vector<Arrival> in;
    double sim_next = 0;              // made-up pictures: the next one's arrival, us (0: none yet)
    uint32_t sim_rand = 12345;        // their unevenness

    while (run_.load(std::memory_order_relaxed)) {
        uint32_t seq;
        uint64_t vb;
        if (!dev_->wait_vblank(&seq, &vb)) {
            usleep(100000);
            vb_prev = 0;
            continue;
        }
        const uint64_t now = get_time_us();
        // Made-up pictures (g_display_lock_sim_mhz): every period up to now,
        // each 0-600 us late as the link and the decoder make real ones.
        const int sim_mhz = g_display_lock_sim_mhz.load(std::memory_order_relaxed);
        if (sim_mhz > 0) {
            const double ps = 1e9 / sim_mhz;
            if (sim_next <= 0 || sim_next + 1e6 < (double)now) {
                sim_next = (double)now;
                printf("display lock: made-up pictures at %.3f fps\n", sim_mhz / 1000.0);
                fflush(stdout);
            }
            std::lock_guard<std::mutex> lk(m_);
            while (sim_next < (double)now) {
                sim_rand = sim_rand * 1103515245u + 12345u;
                const uint64_t t = (uint64_t)sim_next + (sim_rand >> 16) % 600;
                if (arrivals_in_.size() < 1000) arrivals_in_.push_back({t, 0});
                sim_next += ps;
            }
        } else sim_next = 0;
        // One copy, so the period and line time are of the mode compared below.
        const drmModeModeInfo mode = dev_->current_mode();
        const double Pm = DrmDevice::period_of(mode), line = DrmDevice::row_time_of(mode, 1);
        if (Pm <= 0 || line <= 0) continue;

        // A new mode (Screen Mode Auto following the camera, a hotplug): the
        // driver set the register for it; start over from that.
        if (mode.clock != mode_clock_ || mode.vtotal != seen_vtotal_) {
            mode_clock_ = mode.clock;
            seen_vtotal_ = mode.vtotal;
            mode_vtotal_ = 0;
            d_ = 0;
            released_ = true;
            G = 0;
            have_target = moving = false;
            win_.clear();
            vb_prev = 0;
            dev_->set_frame_period(0);
        }

        // The camera's own period: the one measured for this video mode before
        // (display::setting::camera_period), then the capture stamps' - two 10 s readings in
        // a row within 20 ppm, kept for the next time. Until then, the rate
        // its mode is named by.
        // Made-up pictures: their rate, as a mode of its own (lines 0) whose
        // period is never measured or kept.
        const int fps = sim_mhz > 0 ? (sim_mhz + 500) / 1000 : g_camera_fps.load(std::memory_order_acquire);
        const int lines = sim_mhz > 0 ? 0 : g_camera_lines.load(std::memory_order_relaxed);
        const int cmode = (lines << 16) | fps;
        if (cmode != pc_mode) {
            pc_mode = cmode;
            trim = 0;
            pc_last = 0;
            pc_known = fps > 0 ? settings_.get(display::setting::camera_period(lines, fps)) : 0;
            if (fps <= 0 || pc_known * fps < 0.99e6 || pc_known * fps > 1.01e6) pc_known = 0;
        }
        // Under LEAD, and for the 10 s of stamps after it, the camera is held
        // at the screen's rate: not its own period, and not kept as that.
        const bool led = lead_t && now < lead_t + 12000000;
        if (now >= cam_t + 10000000) {
            cam_t = now;
            const double pc = camera_period_us();
            // Within 1% of the rate the mode is named by (a "100 fps" Lite+ runs
            // 100.13): anything further is not this mode's camera.
            if (pc > 0 && fps > 0 && pc * fps > 0.99e6 && pc * fps < 1.01e6) {
                printf("display lock: the camera's frame every %.3f us by this clock (%.4f fps), the screen's mode "
                       "%.3f us\n", pc, 1e6 / pc, Pm);
                fflush(stdout);
                // Two readings in a row within 100 ppm (one is good to some
                // 30-90 ppm over its 10 s), more than 20 ppm from the one in
                // use: the new one. (Within 20 ppm in a row was too strict for
                // a 10 s window: a mixed first reading 12 us short was kept for
                // good, and the lock chased it at 1.5 ms a second.)
                const bool steady = !led && pc_last > 0 && std::fabs(pc - pc_last) < 100e-6 * pc;
                if (steady && std::fabs(pc - pc_known) > 20e-6 * pc) {
                    char v[32];
                    snprintf(v, sizeof(v), "%.3f", pc);
                    settings_.set_text(display::setting::camera_period(lines, fps), v);
                    pc_known = pc;
                    trim = 0;
                }
            }
            pc_last = led ? 0 : pc;
        }
        const double Pc = sim_mhz > 0 ? 1e9 / sim_mhz : pc_known > 0 ? pc_known : fps > 0 ? 1e6 / fps : 0;

        // DISPLAY > Sync Margin: the refresh that much later than the least
        // expected wait (fewer pictures past the deadline, more wait for the
        // rest).
        if (now >= aim_t + 1000000) {
            aim_t = now;
            const double a = -(double)g_display_lock_margin_us.load(std::memory_order_relaxed);
            if (a != aim_us) {
                printf("display lock: aiming %.0f us earlier than the least expected wait\n", a);
                fflush(stdout);
            }
            aim_us = a;
        }

        const int lock = g_display_lock.load(std::memory_order_relaxed);
        const char *why = nullptr;
        const bool on = usable(lock, Pm, Pc, &why);
        const bool lead = on && lock == 3;
        g_dl_mode_hz.store(Pm > 0 ? (float)(1e6 / Pm) : 0.0f, std::memory_order_relaxed);
        g_dl_camera_fps.store(Pc > 0 ? (float)(1e6 / Pc) : 0.0f, std::memory_order_relaxed);
        if (!lead) {
            in_step_.store(on && mode_vtotal_, std::memory_order_relaxed);
            g_dl_why.store(on ? nullptr : why, std::memory_order_relaxed);
            g_dl_holding.store(on, std::memory_order_relaxed);
        }
        // LEAD over (turned off, another value, or not usable any more): the
        // camera let go, and the screen's own locks start from scratch.
        if (!lead && was_lead) {
            was_lead = false;
            lead_off();
            why_said = "";            // the value that follows says itself again
            G = 0;
            have_target = moving = locked_said = false;
            win_.clear();
            vb_prev = 0;
        }
        // Off, or LEAD (the screen is left alone): the frame's own length.
        if (!on || lead) {
            if (d_ != 0) {
                write_lines(0, vb, Pm);
            } else if (!released_) {
                release();
            }
            dev_->set_frame_period(0);
        }
        if (lead) {
            lead_t = now;
            if (!was_lead) {
                was_lead = true;
                why_said = nullptr;
                in_step_.store(false, std::memory_order_relaxed);
            }
            // The pictures of the frame that just ended: where each was ready
            // in the refresh, with its capture on the air unit's clock.
            in.clear();
            {
                std::lock_guard<std::mutex> lk(m_);
                while (!arrivals_in_.empty() && arrivals_in_.front().t_us < vb) {
                    in.push_back(arrivals_in_.front());
                    arrivals_in_.pop_front();
                }
            }
            lead_.vblank(vb, in, Pm, Pc, aim_us, now);
            vb_prev = vb;
            seq_prev = seq;
            in_step_.store(lead_.held(), std::memory_order_relaxed);
            g_dl_holding.store(lead_.held(), std::memory_order_relaxed);
            g_dl_why.store(lead_.why(), std::memory_order_relaxed);
            continue;
        }
        if (!on) {
            if (why != why_said) {
                printf("display lock: %s\n", why);
                fflush(stdout);
                why_said = why;
                locked_said = false;
                dir_said = 0;
            }
            std::lock_guard<std::mutex> lk(m_);
            arrivals_in_.clear();
            vb_prev = 0;
            continue;
        }
        const bool free = lock == 2;
        if (why_said) {
            why_said = nullptr;
            printf("display lock: on (%s) - holding the vblank just after the pictures arrive\n",
                   free ? "FOLLOW: each frame as long as the camera's" : "NUDGE: one line at a time");
            fflush(stdout);
        }

        // The controller's frame length as the mode set it (vtotal and the
        // sync width).
        if (!mode_vtotal_) {
            hal::FrameLength::Seen seen;
            if (!fl_->take_mode(mode.vtotal, mode.vsync_end - mode.vsync_start, &seen)) {
                static bool said = false;
                if (!said) {
                    said = true;
                    printf("display lock: the display controller's total (0x%08x) is not the mode's (%u lines) - off\n",
                           seen.value, mode.vtotal);
                }
                continue;
            }
            mode_vtotal_ = mode.vtotal;
            d_ = seen.total - (int)mode.vtotal;  // brought back below like any other
            released_ = d_ == 0 && !seen.held;
        }

        // The grid the vblank is held to: the mode's refresh (NUDGE), or one
        // refresh per camera frame, or per half, third... of one (FOLLOW): B
        // lines more than the mode's each frame - fewer, by up to 0.5%, where
        // the camera is a little faster (60.03 fps on a 60.000 Hz mode).
        double Pt = Pm, B = 0;
        if (free) {
            // As display::follow_period_us: against the shortest refresh.
            const double k = std::max(1.0, std::floor(Pc / (Pm * (1 - kFreeShorter)) + 1e-6));
            Pt = Pc / k;
            B = std::max(-kFreeShorter * mode.vtotal, Pt / line - mode.vtotal + trim);
            Pt = (mode.vtotal + B) * line;
        }

        // The arrivals in the frame that just ended, on the reference: their
        // phase after its vblank, plus the shift as it was then.
        in.clear();
        {
            std::lock_guard<std::mutex> lk(m_);
            while (!arrivals_in_.empty() && arrivals_in_.front().t_us < vb) {
                in.push_back(arrivals_in_.front());
                arrivals_in_.pop_front();
            }
        }
        if (vb_prev)
            for (const Arrival &a : in)
                win_.push_back({ a.t_us, mod(mod((double)a.t_us - (double)vb_prev, Pt) + G, Pt) });
        while (!win_.empty() && win_.front().t_us + kWindowUs < vb) win_.pop_front();

        // The frames since the last vblank seen had d_ lines more each (a
        // write holds until the next), the grid's B of them.
        if (vb_prev) {
            const uint32_t n = seq - seq_prev;
            if (n >= 1 && n < 100) {
                G = mod(G + (d_ - B) * line * n, Pt);
                moved_us += (d_ - B) * line * n;
            }
        }
        vb_prev = vb;
        seq_prev = seq;

        if (win_.size() >= kMinSamples && (!have_target || ++frames >= 10)) {
            frames = 0;
            double w, l;
            // (the best found from where the vblank would be without the aim,
            // so staying put means staying aimed)
            target = mod(target_offset(Pt, mod(G + aim_us, Pt), &w, &l) - aim_us, Pt);
            have_target = true;
            if (now >= log_t + 5000000) {
                if (aim_us != 0) target_offset(Pt, G, &w, &l);   // the figures where it is
                if (log_t)
                    printf("display lock: expected wait %.2f ms, %.1f%% past the deadline (%zu pictures in 2 s), "
                           "vblank moved %+.0f us in 5 s, %+d lines now (%.1f for the camera's frame, %+.2f learnt)\n",
                           w / 1000, l * 100, win_.size(), moved_us, d_, B, trim);
                fflush(stdout);
                log_t = now;
                moved_us = 0;
            }
        }

        int want = d_;
        if (!have_target) {
            want = free ? (int)std::lround(B) : 0;
        } else if (free) {
            // As long as a camera frame, and the error back by up to 20 lines a
            // frame: the fraction of a line left over comes back the same way.
            const double e = wrap(target - G, Pt);
            const int c = std::fabs(e) < 0.5 * line ? 0 : (int)std::max(-20.0, std::min(20.0, std::round(e / line)));
            // Never shorter than the grid's own (a pull-in the long way round
            // instead), and never shorter than the mode's when it is longer.
            want = std::max(std::min(0, (int)std::floor(B)), std::min((int)mode.vtotal, (int)std::lround(B) + c));
            // Frames that keep coming out longer or shorter than the grid's
            // mean the camera's frame is not quite the period measured: that
            // difference (lines used less lines meant, not the correction on
            // top of the rounded lines - which learnt the rounding) learnt
            // slowly into the grid (10 s or so for a line), within 3 lines,
            // once in step and at most 2 lines a frame (a pull-in's 20 would
            // wind it up).
            if (locked_said)
                trim = std::max(-3.0, std::min(3.0, trim + 0.002 * std::max(-2.0, std::min(2.0, want - B))));
            if (!locked_said && std::fabs(e) < 2 * line) {
                locked_said = true;
                printf("display lock: in step\n");
                fflush(stdout);
            }
        } else {
            // A line at a time, one way only (lock_step.hpp): longer where the
            // screen is the faster, shorter where it is the slower (60.000 Hz
            // against the Lite+'s 60.03 fps) - longer only, there, went round a
            // whole refresh every 12 s. Never both ways: the drift brings the
            // vblank back the other way, so a line one way is all it needs.
            // Until the camera's period is measured it is the mode's: longer.
            const double k = std::max(1.0, std::round(Pc / Pm));
            const bool shorter = k * Pm > Pc * (1 + 1e-6);
            if ((shorter ? -1 : 1) != dir_said) {
                dir_said = shorter ? -1 : 1;
                moving = false;
                printf("display lock: frames made only %s (the screen %s than the camera)\n",
                       shorter ? "shorter" : "longer", shorter ? "slower" : "no slower");
                fflush(stdout);
            }
            const display::LineStep s = display::line_step(wrap(target - G, Pt), Pt, line, shorter, moving);
            moving = s.moving;
            if (s.arrived && !locked_said) {
                locked_said = true;
                printf("display lock: in step\n");
                fflush(stdout);
            }
            want = s.lines;
        }
        if (want != d_) write_lines(want, vb, Pm);
        else if (want == 0 && !released_) release();
        dev_->set_frame_period(d_ ? (mode.vtotal + d_) * line : 0);
    }
    in_step_ = false;
    lead_off();
    dev_->set_frame_period(0);
    if (fl_ && !released_) {
        uint32_t s;
        uint64_t t;
        const double P = dev_->mode_period_us();
        for (int i = 0; i < 5 && d_ != 0 && dev_->wait_vblank(&s, &t); i++) write_lines(0, t, P);
        dev_->wait_vblank(&s, &t);
        release();
    }
}
