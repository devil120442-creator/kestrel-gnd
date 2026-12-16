#include "platform/status_led.hpp"
#include <pthread.h>
#include <atomic>
#include <malloc.h>
// Shared native AR9311 composition root: existing radio, software HUD, platform media.
#include "base/ltrace.hpp"
#include "base/no_signal.hpp"
#include "base/scheduling_helper.hpp"
#include "base/video_pool.hpp"
#include "display/mode_trial.hpp"
#include "display/ascent_calibration.hpp"
#include "display/screen_id.h"
#include "display/screen_watch.hpp"
#include "display/kms/edid_caps.h"
#include "display/ascent_kms_mode.hpp"
#include "screen/refresh_sync_menu.hpp"
#include "screen/calibration_panel.hpp"
#include "base/camera_lead.hpp"
#include "base/frame_mode.hpp"
#include "dvr/format_card.hpp"
#include "ui/flight_script.hpp"
#include "ui/format_card_flow.hpp"
#include "dvr/usb_storage.hpp"
#include "ui/usb_storage_flow.hpp"
#include "ui/receiver_rows.hpp"
#include "display/settings.hpp"
#include "platform/software.hpp"
#include "platform/native_panel.hpp"
#include "platform/supply.hpp"
#include "platform/temperature.hpp"
#include "ui/battery_alarm.hpp"
#include "ui/frame_rate.hpp"
#include "ui/resources.hpp"
#include "hal/video_counts.hpp"
#include "ui/hud_battery.hpp"
#include "bsp/ascent_board.hpp"
#include "bsp/bsp.hpp"
#include "kestrel_gnd_config.h"
#include "radio/ar8030_link.hpp"
#include "radio/native_pairing.hpp"
#include "radio/ar8030_policy.hpp"
#include "system/air/power.hpp"
#include "ui_lvgl/display.hpp"
#include "ui_lvgl/input.hpp"
#include "ui/preferences.hpp"
#include "ui/receiver_controls.hpp"
#include "ui/channel_controls.hpp"
#include "ui/region_controls.hpp"
#include "base/sd_log.hpp"
#include "app/ascent_controls.hpp"
#include "dvr/dvr_sink.hpp"
#include "dvr/stream_recorder.hpp"
#include "ui/bind_guard.hpp"
#include "ui/record_on_arm.hpp"
#include "ui/stick_keys.hpp"
#include "dvr/thumbnails.hpp"
#include "dvr/screenshot.hpp"
#include "dvr/dvr_library.hpp"
#include "httpd/server.hpp"
#include "httpd/settings.hpp"
#include "app/recorded_hud.hpp"
#include "ui_lvgl/hud_protocol.hpp"
#include "app/overlay_recording.hpp"
#include "app/recording_header.hpp"
#include "dvr/settings.hpp"
#include "msp/msp_osd.hpp"
#include "motion/imu_reader.hpp"
#include "motion/trick_moves.hpp"
#include "motion/tricks.hpp"
#include "ui/trick_score.hpp"
#include "hud/settings.hpp"
#include "hal/source_decoder.hpp"
#include "hal/artosyn/wave5_strips.hpp"
#include "hal/artosyn/wave5_rec_encoder.hpp"
#include "dvr/strips_recording.hpp"
#include "hal/v4l2/vdec_v4l2.hpp"
#include "dvr/stream_player.hpp"
#include "ui_lvgl/view.hpp"
#include "app/ascent_stats.hpp"
#include "ui/frame_cadence.hpp"
#include <condition_variable>
#include <csignal>
#include <exception>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <mutex>
#include "ui/remote_config.hpp"
#include <stdexcept>
#include <thread>
#include <utility>
#include <cstdarg>
#include <cstdlib>
#include <sys/prctl.h>
#include <unistd.h>

namespace {
volatile sig_atomic_t interrupted = 0, menu_requested = 0;

// DISPLAY > Calibrate Screen's panel (display/ascent_calibration.hpp), in the
// VRX Pro's words (hud/osd_calibrate.cpp, hud/osd_prompt.cpp): its intro, each
// step, the result, the list of modes and how each went throughout.
kestrel_ui::Prompt cal_prompt(const display::AscentCalibration& cal, uint64_t now) {
    using Phase = display::AscentCalibration::Phase;
    const uint64_t t = now > cal.since_us ? now - cal.since_us : 0;
    if (cal.phase == Phase::Intro) return screen::cal_intro(cal.run.get(), "", -1, cal.skipped, cal.retry);
    if (cal.phase == Phase::Run && cal.run) {
        const uint64_t window = uint64_t(cal.run->answer_ms()) * 1000;
        const int left = int((window - std::min(t, window) + 999999) / 1000000);
        if (cal.in_follow()) return screen::cal_follow(*cal.run, cal.follow_on, 0, cal.follow_on, left, true);
        if (cal.run->stage() == display::CalibrationRun::Stage::Check) return screen::cal_check(*cal.run, left);
        return screen::cal_step(*cal.run, left);
    }
    if (cal.stuck) return screen::cal_stuck(cal.run.get(), cal.stuck_after, cal.stuck_skipped);
    if (cal.stopped) return screen::cal_stopped(cal.run.get());
    const size_t seen = cal.run ? cal.run->seen().size() : 0, all = cal.run ? cal.run->count() : 0;
    const int run = cal.run ? display::sync_verified::effective(display::sync_verified::kAuto, cal.run->sync())
                            : display::sync_verified::kLead;
    return screen::cal_done(cal.run.get(), seen, all,
        {"Screen Mode: " + cal.back_to.label() + ", as before.",
         screen::sync_text("Refresh Sync: AUTO, running %s", screen::refresh_sync_label(run))});
}
// Copies each UI frame's damage to the overlay plane on the other core while
// LVGL draws the next frame into its other buffer. The only overlay producer.
class OverlayCopier {
public:
    OverlayCopier(display::PlaneScreen& screen, unsigned width, unsigned height)
        : screen_(screen), width_(width), height_(height), thread_([this] { run(); }) {}
    ~OverlayCopier() {
        { std::lock_guard<std::mutex> lock(mutex_); stop_ = true; }
        wake_.notify_all();
        thread_.join();
    }
    // Waits for the previous copy: it reads the buffer LVGL draws into next.
    void submit(const uint32_t* pixels, std::vector<base::Damage> damage) {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait(lock, [this] { return !pending_; });
        if (error_) std::rethrow_exception(std::exchange(error_, nullptr));
        pixels_ = pixels; damage_ = std::move(damage); pending_ = true;
        wake_.notify_all();
    }
    uint64_t copy_us() const { return copy_us_.load(); }
private:
    void run() {
        pthread_setname_np(pthread_self(), "ui-copy");
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stop_ || pending_; });
            if (!pending_) return;
            const uint32_t* pixels = pixels_;
            const auto damage = std::move(damage_);
            lock.unlock();
            const auto started = kestrel_ui::monotonic_us();
            std::exception_ptr error;
            try { screen_.overlay_damage(pixels, width_, height_, damage); }
            catch (...) { error = std::current_exception(); }
            copy_us_ += kestrel_ui::monotonic_us() - started;
            lock.lock();
            if (error) error_ = error;
            pending_ = false;
            wake_.notify_all();
        }
    }
    display::PlaneScreen& screen_;
    const unsigned width_, height_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool pending_ = false, stop_ = false;
    const uint32_t* pixels_ = nullptr;
    std::vector<base::Damage> damage_;
    std::exception_ptr error_;
    std::atomic<uint64_t> copy_us_{0};
    std::thread thread_;
};
// A crash: what Debug's card log holds is written out first, as the VRX
// Pro's handler does (app/signals.cpp, not linked here), then a line saying
// which signal in which thread, on the card and the service's log; then the
// default action (a core, if enabled). Async-signal-safe only.
void crash_handler(int sig) {
    sd_log::flush(false);
    int fds[2] = {-1, -1};
    sd_log::crash_fds(&fds[0], &fds[1]);
    char name[17] = {0};
    prctl(PR_GET_NAME, name);
    const char* what = sig == SIGSEGV ? "SIGSEGV" : sig == SIGBUS ? "SIGBUS" : "SIGABRT";
    char line[64];
    size_t n = 0;
    for (const char* part : {"\n### ", what, " in thread ", static_cast<const char*>(name), " ###\n"})
        for (; *part && n < sizeof line; ++part) line[n++] = *part;   // no stdio in a handler
    for (int fd : fds)
        if (fd >= 0) { ssize_t w = write(fd, line, n); (void)w; }
    if (fds[1] >= 0) fsync(fds[1]);
    signal(sig, SIG_DFL);
    raise(sig);
}
void signal_handler(int signal) {
    if (signal == SIGUSR1)
        menu_requested = 1;
    else
        interrupted = 1;
}
struct Options {
    platform::SoftwareSetup platform;
    std::string trace_dir, settings_file, recordings;
    std::string assets = "/usr/share/kestrel/ui", input, control, preferences, command, screenshot;
    std::string flight_script;   // --flight-script: a recorded flight over the live picture (ui/flight_script.hpp)
    bool radio = true, menu = false, vector = false, profile = false;
    unsigned seconds = 0;
    bool explicit_mode = false;
    Ar8030Config link;
};
Options options(int argc, char **argv) {
    Options o;
    // Our radio's own power for each level: the board's list (gnd::uplink_load).
    o.link.uplink = gnd::uplink_load();
    o.link.native_sdio = true;
    o.link.pairing_file = "/var/lib/kestrel/peer";
    o.link.radio_fw = 1;
    o.link.decode_enabled = true;
    o.link.stream_decode = false;
    o.link.replay_stock_rf = 0;
    o.link.tx_power_dbm = gnd::uplink_dbm(o.link.uplink, kArPwrDefaultMw);
    o.link.tx_power_mw = o.link.tx_power_want_mw = kArPwrDefaultMw;
    o.link.mode_w = 1920;
    o.link.mode_h = 1080;
    o.link.mode_fps = 60;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&]() -> std::string {
            if (++i == argc)
                throw std::invalid_argument("missing value for " + arg);
            return argv[i];
        };
        if (arg == "--assets")
            o.assets = value();
        else if (arg == "--screen-mode") {
            o.explicit_mode = true;
            const auto mode=display::parse_ascent_mode(value());
            o.platform.display_width=mode.width();
            o.platform.display_height=mode.height;
            o.platform.display_hz=mode.hz;
        }
        else if (arg == "--drm")
            o.platform.display_device = value();
        else if (arg == "--decoder")
            o.platform.decoder_device = value();
        else if (arg == "--input")
            o.input = value();
        else if (arg == "--control")
            o.control = value();
        else if (arg == "--screenshot")
            o.screenshot = value();
        else if (arg == "--preferences")
            o.preferences = value();
        else if (arg == "--send-key")
            o.command = value();
        else if (arg == "--force-display")
            o.platform.force_display = true;
        else if (arg == "--no-radio")
            o.radio = false;
        else if (arg == "--show-menu")
            o.menu = true;
        else if (arg == "--trace-dir")
            o.trace_dir = value();
        else if (arg == "--pairing")
            o.link.pairing_file = value();
        else if (arg == "--settings")
            o.settings_file = value();
        else if (arg == "--recordings")
            o.recordings = value();
        else if (arg == "--profile")
            o.profile = true;
        else if (arg == "--vector")
            o.vector = true;
        else if (arg == "--replay")
            o.link.replay_path = value();
        else if (arg == "--flight-script")
            o.flight_script = value();
        else if (arg == "--seconds") {
            auto s = value();
            size_t end = 0;
            auto n = std::stoul(s, &end);
            if (end != s.size() || n > 86400)
                throw std::invalid_argument("seconds must be 0..86400");
            o.seconds = n;
        } else if (arg == "--peer") {
            auto s = value();
            unsigned a, b, c, d;
            int used = 0;
            if (sscanf(s.c_str(), "%2x:%2x:%2x:%2x%n", &a, &b, &c, &d, &used) != 4 || used != int(s.size()))
                throw std::invalid_argument("peer must be a four-byte radio MAC: AA:BB:CC:DD");
            o.link.peer = std::array<uint8_t, 4>{uint8_t(a), uint8_t(b), uint8_t(c), uint8_t(d)};
        } else if (arg == "--help") {
            printf("%s receiver (native fpvOS, V4L2/DRM)\n"
                 "  --peer AA:BB:CC:DD   Air unit radio MAC, for this session\n"
                 "  --screen-mode MODE  1280x720@50/60/100/120 or 1920x1080@50/60\n"
                 "  --assets DIR        Generated LVGL assets\n"
                 "  --force-display     Bypass connector detection; retain driver mode checks\n"
                 "  --input /dev/input/eventN  Optional evdev buttons\n"
                 "  --control PATH      Optional local UI control socket\n"
                 "  --send-key KEY      Send menu/up/down/left/right/enter/back/quit to that socket\n"
                 "  --preferences FILE  Older UI preferences, moved into --settings once\n"
                 "  --show-menu --vector --no-radio --seconds N\n"
                 "  --pairing FILE      Persistent native pairing file\n"
                 "  --settings FILE     Save receiver, UI and per-air-unit settings\n"
                 "  --recordings DIR    Existing folder for received-stream MP4 recordings\n"
                 "  --profile           Log UI and display timing every five seconds\n"
                 "  --trace-dir DIR     Watch DIR/ltrace.req; write frame timing to DIR/ltrace.bin\n"
                 "  --flight-script FILE  A recorded flight's telemetry over the live picture, looped\n"
                 "                      (tools/flight_script.py; the bench: tools/bench/flight_replay.sh)\n"
                 "  --drm DEVICE --decoder DEVICE --replay FILE", bsp::board().name);
            exit(0);
        } else
            throw std::invalid_argument("unknown option: " + arg);
    }
    return o;
}

constexpr useconds_t kRescueBeepUs = 500000;   // two beeps heard before a mode change

display::SessionResult run_session(Options o, Settings& settings, display::ModeTrial& mode, display::AscentCalibration& cal) {
    try {
        platform::StatusLed status_led;
        // The screen, by the ID in its EDID - or, for a built-in panel
        // that sends none, the fixed ID the board fact gives it
        // (bsp/ascent_board.hpp), so its calibration profile and Refresh
        // Sync choice are kept like any screen's. "" with neither:
        // nothing kept for it. And what calibration found of it: modes
        // its EDID leaves out that it showed may be set, as may the one
        // calibration is trying.
        const bsp::AscentBoardFacts board = bsp::ascent_board();
        std::string screen;
        {
            // Probed: the P1 Nano VRX's HDMI bridge holds no EDID until the
            // display is opened, below.
            char id[64];
            if (::screen_id_probe(id, sizeof(id))) screen = id;
            printf("display: screen %s\n", screen.empty() ? "(no EDID ID)" : screen.c_str());
        }
        if (screen.empty()) screen = mode.arrived;   // seen by the last session's watch, not by this read
        mode.arrived.clear();
        if (screen.empty()) screen = board.fixed_screen_id;
        // DISPLAY > Screen Mode belongs to the screen, as on the VRX Pro:
        // screen_mode_<ID> ("1280x720@60"), unset for Auto - so a screen not
        // seen before starts in Auto, a mode it lists. A screen with no ID
        // and no fixed board ID cannot be told from another: it keeps the
        // one mode saved for all
        // (ascent_screen_height/hz). --screen-mode and a calibration step
        // keep the mode they asked for.
        if (!o.explicit_mode && cal.phase != display::AscentCalibration::Phase::Run) {
            std::optional<display::AscentMode> saved;
            bool rescued = false;   // by Back held 8 s (display/screen_rescue.hpp)
            if (screen.empty()) {
                saved = display::AscentMode{settings.get(display::setting::ascent_screen_height),
                                            settings.get(display::setting::ascent_screen_hz)};
                rescued = settings.get(display::setting::ascent_screen_rescued);
            } else if (const std::string s = settings.get(display::setting::screen_mode(screen)); !s.empty()) {
                saved = display::ascent_mode_of_key(s);
                rescued = display::is_screen_rescue_key(s);
                if (!saved) fprintf(stderr, "screen: saved mode %s not one of this receiver's: Auto\n", s.c_str());
            }
            if (mode.for_screen(screen, saved)) {
                if (rescued && !mode.automatic) mode.rescued = mode.current;
                printf("screen: mode for this screen %s%s\n", mode.automatic ? "Auto" : mode.current.label().c_str(),
                       mode.rescued ? " (Back held)" : "");
            }
        }
        // Kept in DISPLAY > Screen Mode or by arming: the screen's own.
        auto save_mode = [&] {
            mode.automatic = false;
            const bool rescued = mode.rescued && *mode.rescued == mode.current;
            if (screen.empty()) {
                settings.set(display::setting::ascent_screen_height, mode.current.height);
                settings.set(display::setting::ascent_screen_hz, mode.current.hz);
                settings.set(display::setting::ascent_screen_rescued, rescued);
            } else
                settings.set(display::setting::screen_mode(screen),
                             rescued ? display::screen_rescue_key(mode.current) : mode.current.name());
            settings.flush();
        };
        display::ScreenProfile screen_profile = display::ScreenProfile::load(settings, screen);
        o.platform.extra_modes.clear();
        for (const std::string& key : screen_profile.ok)
            if (auto m = display::ascent_mode_of_key(key)) o.platform.extra_modes.push_back(m->id());
        o.platform.extra_modes.push_back(mode.current.id());
        o.platform.display_height = mode.current.height;
        o.platform.display_hz = mode.current.hz;
        o.platform.display_width = mode.current.width();
        // DISPLAY > Picture Size: the decoder shrinks the picture and the UI
        // is drawn at its size over it (a change restarts the session).
        o.platform.picture_scale = std::clamp(settings.get(hud::setting::picture_scale) / 5 * 5, 60, 100);
        zones::load(settings);
        o.link.max_kbps=settings.get(radio::setting::ar8030_max_kbps);
        ar8030_load_policy(o.link, settings, bsp::board().radio.default_max_bw_mhz);
        // Asked of an air unit that has them (the P1's); and its exposure cap.
        o.link.strips=settings.get(radio::setting::ar8030_strips);
        o.link.max_exp_us=settings.get(radio::setting::ar8030_max_exp_us);
        o.link.antiflicker_hz=settings.get(radio::setting::ar8030_antiflicker_hz);
        o.link.tx_power_mw=o.link.tx_power_want_mw=settings.get(radio::setting::tx_power_mw);
        radio::Model radio_model(settings);
        bus::Waker updates;
        radio_model.radio().watch(&updates);
        bus::Waker fc_updates;
        radio_model.fc().watch(&fc_updates);
        // The freestyle tricks (HUD > Trick Score, motion/tricks.hpp): their mode, the best flight and
        // each trick's record, as the settings keep them; drawn by the view (view_tricks.cpp).
        // The trick library's tricks, each flown once here for its animation, handed to the view.
        std::shared_ptr<const std::vector<kestrel_ui::TrickLibraryMove>> trick_library;
        {
            auto lib=std::make_shared<std::vector<kestrel_ui::TrickLibraryMove>>();
            for(const auto& m:motion::trick_moves()) {
                kestrel_ui::TrickLibraryMove e;
                char name[48];
                motion::trick_move_name(m,name,sizeof(name));
                e.name=name; e.how=m.how; e.reads=m.reads; e.multi=m.multi; e.level=motion::trick_move_level(m);
                for(int k=0;k<3;k++) e.points[k]=motion::trick_move_points(m,k+1);
                for(const auto& q:motion::fly_move(m,60)) {
                    e.poses.insert(e.poses.end(),q.R,q.R+9);
                    e.poses.insert(e.poses.end(),q.p,q.p+3);
                    e.poses.insert(e.poses.end(),{q.pitch,q.yaw,q.roll,q.thrust});
                }
                lib->push_back(std::move(e));
            }
            trick_library=lib;
        }
        kestrel_ui::trick_score::load(settings);   // HUD > Trick Score
        motion::ImuReader imu_reader(radio_model.imu());
        MspOsd flight_controller;
        // --flight-script: the flight's MSP to the decoder in place of the
        // air unit's flight controller (its bytes dropped), its readings over
        // the radio's before the UI's tick, looped.
        std::unique_ptr<kestrel_ui::FlightReplay> flight_replay;
        uint64_t flight_replay_t0 = 0;
        if (!o.flight_script.empty()) {
            kestrel_ui::FlightScript script; std::string error;
            if (!script.load(o.flight_script, error)) throw std::runtime_error("--flight-script: " + error);
            printf("flight script: %s, %zu events, %.0f s, looped\n", o.flight_script.c_str(), script.events.size(),
                   (script.end_us() - script.start_us()) / 1e6);
            flight_replay = std::make_unique<kestrel_ui::FlightReplay>(std::move(script));
        }
        // Resources outlive every thread, including when creating one fails.
        std::atomic<bool> stop = false;
        const auto assets_root = std::filesystem::path(o.assets);
        const int screen_w=o.platform.display_width,screen_h=o.platform.display_height;
        const auto profile=std::filesystem::path(o.assets)/(std::to_string(screen_w)+"x"+std::to_string(screen_h));
        if(std::filesystem::is_directory(profile)) o.assets=profile.string();
        else if(screen_h!=1080)throw display::ScreenError("Install generated 720p UI assets before selecting this mode");
        const VideoCodec codec = VideoCodec::H265;
        dvr::Thumbnails thumbnails(o.recordings.empty()?settings.get(dvr::setting::dvr_dir):o.recordings);
        struct PreviewSink : hal::FrameSink {
            dvr::Thumbnails& thumbnails; std::shared_ptr<hal::FrameSink> screen;
            std::atomic<uint64_t> playback_floor{0};
            std::atomic<uint64_t> decoded_pts{0};
            PreviewSink(dvr::Thumbnails& t,std::shared_ptr<hal::FrameSink> s):thumbnails(t),screen(std::move(s)) {}
            void queue_frame(std::shared_ptr<DecodedUnit> frame) override {
                decoded_pts=uint64_t(frame->pts)+1;
                if(uint64_t(frame->pts)<playback_floor.load())return;
                thumbnails.capture(frame);thumbnails.live_frame(frame,kestrel_ui::monotonic_us());
                if(shot::box().wants_video())shot::box().give_video(frame);
                screen->queue_frame(std::move(frame));
            }
            void request_flush() override {screen->request_flush();decoded_pts=0;}
        };
        auto receiver = platform::make_software_receiver(o.platform, codec, &stop);
        // The screen opened (its modes read and probed), nothing shown yet.
        // Auto: the first mode it lists, in the VRX Pro's order
        // (display::screen_auto_mode). A saved mode it neither lists nor
        // showed in calibration would leave it black and its menu out of
        // sight (a goggle that takes only 720p): the first it does take, for
        // this run (display::screen_start_fallback). Neither for --screen-mode,
        // a trial, a calibration step, or once a display failure moved the mode.
        const auto has_assets = [&](display::AscentMode m) {
            return std::filesystem::is_directory(assets_root / (m.height == 720 ? "1280x720" : "1920x1080"));
        };
        // What the screen's EDID says it takes (display/kms/edid_caps.h), as on
        // the VRX Pro: a mode past its clock, line rate or refresh is not
        // Auto's, listed or not, while another one is there.
        kms_edid_caps edid_caps;
        {
            unsigned char edid[512];
            kms_edid_parse(edid, ::screen_edid(edid, sizeof(edid)), &edid_caps);
        }
        const auto edid_allows = [&](display::AscentMode m) {
            const auto t = display::ascent_kms_mode(m);
            return kms_edid_allows(&edid_caps, t.clock, t.htotal, t.vtotal) != 0;
        };
        const auto auto_listed = [&](display::AscentMode m) {
            return receiver.screen->lists_mode(m) && receiver.screen->supports_mode(m) && has_assets(m) &&
                   screen_profile.usable(display::ascent_cal_key(m, true));
        };
        // Not listed by its standard timing, but the screen lists the same by
        // others, or calibration saw it.
        const auto near = [&](display::AscentMode m) {
            const std::string key = display::ascent_cal_key(m, receiver.screen->lists_mode(m));
            return screen_profile.seen(key) || (receiver.screen->lists_near(m) && !screen_profile.said_no(key));
        };
        const auto auto_pick = [&]() -> std::optional<display::AscentMode> {
            if (auto m = display::screen_auto_mode([&](display::AscentMode x) { return auto_listed(x) && edid_allows(x); }))
                return m;
            if (auto m = display::screen_auto_mode(auto_listed)) return m;
            if (!edid_caps.read) return std::nullopt;   // no EDID to go by: as it is
            return display::screen_auto_guess(near, [&](display::AscentMode m) {
                return receiver.screen->can_drive(m) && has_assets(m) && edid_allows(m) &&
                       !screen_profile.said_no(display::ascent_cal_key(m, receiver.screen->lists_mode(m)));
            });
        };
        const auto rescued = [&](display::AscentMode m) { return mode.rescued && *mode.rescued == m; };
        if (!o.explicit_mode && !mode.pending && !mode.recovered && cal.phase != display::AscentCalibration::Phase::Run) {
            const auto usable = [&](display::AscentMode m) {
                return receiver.screen->supports_mode(m) && has_assets(m) &&
                       (rescued(m) || near(m) ||
                        screen_profile.usable(display::ascent_cal_key(m, receiver.screen->lists_mode(m))));
            };
            const auto start = mode.automatic ? auto_pick()
                                              : display::screen_start_fallback(mode.current, usable);
            if (start && *start != mode.current) {
                const char* id = screen.empty() ? "(no EDID ID)" : screen.c_str();
                if (mode.automatic) printf("screen: Auto - %s on screen %s\n", start->label().c_str(), id);
                else printf("screen: %s not listed by screen %s; %s instead\n", mode.current.label().c_str(), id,
                            start->label().c_str());
                mode.current = mode.confirmed = *start;
                mode.restart = true;
                return display::SessionResult::Stopped;
            }
        }
        // DISPLAY > Refresh Sync before the screen's first modeset: FOLLOW (its
        // clock trimmed) only where calibration saw this screen take it.
        auto saved_sync=[&]{
            return screen.empty()?display::sync_verified::kAuto
                :display::sync_verified::menu_value(settings.get(display::setting::display_lock(screen)));
        };
        receiver.screen->set_sync_mode(saved_sync(),screen_profile.follow_ok());
        auto preview_sink=std::make_shared<PreviewSink>(thumbnails,receiver.screen);
        if(o.recordings.empty()) o.recordings=settings.get(dvr::setting::dvr_dir);
        dvr::StreamRecorder recorder(o.recordings,codec,1920,1080,60);
        // The recording (dvr/strips_recording): the decoded pictures - whole
        // or joined strips - coded again by this receiver's own encoder, the
        // screen served first. Without an encoder the stream is recorded as
        // it comes (recording_sink below).
        auto decoded_rec=std::make_shared<dvr::StripsRecording>(preview_sink,recorder,
            [](dvr::PictureEncoder::Output out) {
                return std::unique_ptr<dvr::PictureEncoder>(new hal::Wave5RecEncoder("",std::move(out)));
            });
        dvr::SeiTap decoded_rec_sei(decoded_rec);
        auto source_decoder=std::make_shared<hal::SourceDecoder>([&] {
            return platform::make_software_decoder(o.platform,codec,decoded_rec,&stop);
        },&stop,o.radio);
        receiver.decoder=source_decoder;
        // The web server every receiver runs (httpd/server.hpp): the recordings
        // over the USB network, for the fpvOS Companion. Thumbnails are the
        // ones this box made while recording (dvr::Thumbnails, same folder);
        // none made on asking - no software decode here for that. Small
        // chunks and few clients: RAM is tight on the SteadyDigital. Stopped
        // before the recorder goes (declared after it).
        dvr_lib::set_dir(o.recordings);
        httpd::Server web;
        if(settings.get(httpd::setting::web_stream)) {
            httpd::Dvr dvr;
            dvr.active=[&recorder]{return recorder.active_file();};
            // SYSTEM > Debug's logs on the card, for the fpvOS Companion's
            // Save logs, as the VRX Pro's (web/webstream.cpp).
            dvr.debug=[]{return sd_log::wanted();};
            dvr.log=[]{return sd_log::current_path();};
            dvr.sync_log=[]{sd_log::flush();};
            // A picture of the screen, for its Diagnostics: the UI's frame,
            // then the next decoded picture under it (dvr/screenshot.hpp).
            dvr.screenshot=[](const std::string& id){return shot::box().ask(id);};
            httpd::Options opt;
            opt.max_clients=8;
            opt.file_chunk=64u<<10;
            opt.sndbuf=128<<10;   // the kernel doubles it: ~256 KiB a client
            opt.send_budget=1<<20;   // file bodies together: one alone at ~11 MB/s over USB
            web.start(settings.get(httpd::setting::web_port),dvr,nullptr,opt);
        }
        kestrel_ui::RecordOnArm record_on_arm;
        kestrel_ui::StickKeys stick_keys;
        dvr::StreamPlayer player(o.recordings,{
            [&](bool playing){thumbnails.cancel();preview_sink->playback_floor=0;receiver.screen->hold_video(playing);source_decoder->playback(playing);},
            [&]{return source_decoder->playback_ready();},
            [&]{return source_decoder->playback_failed() || source_decoder->failed();},
            [&](const std::vector<uint8_t>& data,uint64_t pts,uint8_t nal,bool key) {
                source_decoder->feed_playback(const_cast<uint8_t*>(data.data()),int(data.size()),pts,kestrel_ui::monotonic_us(),nal,key);
            },[&](bool paused){source_decoder->pause_input(paused);},
            [&](const std::string& name){thumbnails.arm(name,kestrel_ui::monotonic_us());},
            [&](uint64_t pts){preview_sink->playback_floor=pts;source_decoder->restart_playback();},
            [&]{return preview_sink->decoded_pts.load();}});
        DvrSink recording_sink(codec,recorder,[decoded_rec]{return decoded_rec->available();});
        Ar8030Link link(radio_model, o.link, settings, codec, receiver.decoder, &stop);
        link.add_video_sink(&recording_sink);
        link.add_video_sink(&decoded_rec_sei);
        // The unified recording (dvr/camera_track.hpp): each file's JSON
        // header - build, settings, HUD, air unit, IMU - and the FC's raw MSP
        // responses into its JSON track. Let go before link and recorder.
        app::set_recording_header(recorder.inbox(),settings,radio_model,bsp::board().name,link);
        flight_controller.set_frame_tap([&recorder](uint16_t f,const uint8_t* p,size_t n){recorder.inbox().put_msp(f,p,n,dvr::rec_now_us());});
        struct RecordingTaps {
            dvr::StreamRecorder& r;MspOsd& fc;
            ~RecordingTaps(){app::clear_recording_header(r.inbox());fc.set_frame_tap(nullptr);}
        } recording_taps{recorder,flight_controller};
        // DVR audio: air-unit microphone packets to the recorder. The
        // menu switch is read at REC start, and the loop below scans
        // for packets and sends sky cmd 43 en=1/0 with the recording
        // itself - nothing is scanned for while it is off. Stock and
        // kestrel-air units speak the same fmt 3 G.726 packets.
        recorder.set_audio_enabled(settings.get(dvr::setting::dvr_audio_record));
        link.set_audio_sink([&recorder](const uint8_t* data,size_t len,int port) {
            recorder.feed_audio(data,len,port);
        });
        // Strips (kestrel-air's, the P1's): each decoded by a Wave5 decoder of
        // its own straight into its rows of the whole picture (fpvOS kernel
        // patch 0037), the live decoder letting go of the hardware meanwhile.
        // Not offered (VIDEO > Strips not listed) without the patch.
        // Nor where the screen cannot shrink (720p100/120): the strips'
        // decoders write the whole picture at its own size. Nor at a Picture
        // Size under 100%, for the same reason: the picture would stay full
        // size under the smaller UI.
        const display::AscentMode screen_mode{o.platform.display_height,o.platform.display_hz};
        // Recordings of the stream as it comes in a camera mode the codec has
        // no time to encode beside the live picture (1080p100).
        link.set_on_video_mode([decoded_rec](int lines,int fps){decoded_rec->camera_mode(lines,fps);});
        if (!screen_mode.scales_down())
            printf("strips: not offered at %s (whole pictures, the decoder shrinking them to the screen)\n",
                   screen_mode.name().c_str());
        else if (o.platform.picture_scale<100)
            printf("strips: not offered at Picture Size %d%% (whole pictures, the decoder shrinking them)\n",
                   o.platform.picture_scale);
        else if (hal::Wave5Strips::available(o.platform.decoder_device)) {
            const std::string device=o.platform.decoder_device;
            // Their joined pictures recorded as the whole ones are - the air
            // unit keeps its strips and REC changes nothing on the screen.
            auto strips_rec=decoded_rec;
            link.set_strips_recording([strips_rec]{return strips_rec->available();},
                [strips_rec](int64_t pic,const uint8_t* nal,size_t len){strips_rec->sei(pic,nal,len);});
            link.set_strips(
                // Unused: the strips' decoders are the joiner's own.
                [](std::function<void(std::shared_ptr<DecodedUnit>)>, std::atomic<bool>*) { return std::unique_ptr<Vdec>(); },
                [strips_rec,source_decoder,device,codec,&link] {
                    return std::unique_ptr<hal::StripJoiner>(new hal::Wave5Strips(codec, device, strips_rec,
                        {[source_decoder](bool on) { source_decoder->hold_live(on); },
                         [source_decoder] { return source_decoder->live_released(); },
                         [source_decoder] { return source_decoder->playback_wanted(); },
                         // More strips than the decoder has memory for: the
                         // link asks the air unit for what fits.
                         [&link](int n) { link.strips_fit(n); }}));
                });
            printf("strips: offered (decoded in place)\n");
        }
        std::atomic<bool> source_exited{false}, worker_failed{false};
        struct Join {
            std::atomic<bool> &stop;
            std::thread display, decoder, radio;
            ~Join() { finish(); }
            void finish() {
                stop = true;
                if (radio.joinable())
                    radio.join();
                if (decoder.joinable())
                    decoder.join();
                if (display.joinable())
                    display.join();
            }
        } workers{stop, {}, {}, {}};
        workers.display = std::thread([&] { receiver.screen->run(); });
        // The decoder's thread hands the hardware each picture and takes it
        // back: on the live picture's path, between the radio's thread (20)
        // and the screen's (15). At ordinary priority it shared the cores
        // with the UI and a recording's threads (P1 Nano VRX bench, 12-19,
        // a flight replayed: the screen's expected wait 9.2 ms with REC on
        // against 7.6 without, 7.9 with this and the radio's kernel thread
        // raised - radio/ar8030_link.cpp).
        workers.decoder = std::thread([&] {
            SchedulingHelper::set_thread_params_max_realtime("decoder", 18);
            receiver.decoder->run_frame();
        });
        if (o.radio) {
            workers.radio = std::thread([&] {
                try {
                    link.run();
                } catch (const std::exception &e) {
                    fprintf(stderr, "radio: %s\n", e.what());
                    worker_failed = true;
                }
                source_exited = true;
            });
        }
        lv_init();
        struct LvLifetime { ~LvLifetime() { lv_deinit(); } } lv_lifetime;
        lv_tick_set_cb([] { return uint32_t(kestrel_ui::monotonic_us() / 1000); });
        // Picture Size: the UI the picture's size, where the decoder puts it.
        int ui_w=screen_w,ui_h=screen_h;
        if(o.platform.picture_scale<100) {
            const auto at=VdecV4l2::place(unsigned(screen_w),unsigned(screen_h),o.platform.picture_scale);
            if(receiver.screen->place_ui(at.x,at.y,at.w,at.h)) {ui_w=int(at.w);ui_h=int(at.h);}
            printf("screen: Picture Size %d%%: UI %dx%d at %u,%u\n",o.platform.picture_scale,ui_w,ui_h,at.x,at.y);
        }
        kestrel_ui::Display display(ui_w, ui_h, "", 0, 2);
        OverlayCopier copier(*receiver.screen, unsigned(ui_w), unsigned(ui_h));
        kestrel_ui::Model model;
        model.build = kestrel_gnd_build_time;
        model.version = std::string(kestrel_gnd_version) + " (" + kestrel_gnd_git_hash + ")";
        model.decoder = "V4L2 / Wave5";
        // As the VRX Pro's row reads: "Auto" while Auto's mode is shown.
        model.screen_mode = mode.automatic && !mode.pending ? std::string("Auto") : mode.current.label();
        model.backend.media.video_monitored = o.radio;
        model.backend.service.adapter = std::string("fpvOS native ") + bsp::board().name;
        model.backend.service.hardware_delegated = false;
        model.backend.vrx.freshness_us = 6000000; // native full radio poll is every three seconds
        // The UI's preferences are in the settings file, as on every receiver
        // (ui/settings.hpp); the older file of their own moves in once.
        if (!o.settings_file.empty()) {
            try { if (kestrel_ui::migrate_preferences_file(o.preferences, settings, o.settings_file))
                      fprintf(stderr,"preferences: %s moved into %s\n",o.preferences.c_str(),o.settings_file.c_str()); }
            catch(const std::exception& error) { fprintf(stderr,"preferences: %s; left where it is\n",error.what()); }
        }
        try { model.set_preferences(kestrel_ui::load_preferences(settings)); }
        catch(const std::exception& error) {
            fprintf(stderr,"preferences: %s; starting with defaults\n",error.what());
        }
        kestrel_ui::Controller controller(model);
        // The bench's comparison (tools/bench/flight_replay.sh HOLD_US=0): the
        // canopy figures' hold, in us, in place of 4 Hz's.
        if (const char* hold = getenv("KESTREL_FIGURE_HOLD_US")) {
            controller.set_figure_hold_us(strtoull(hold, nullptr, 10));
            printf("hud: figure hold %s us (KESTREL_FIGURE_HOLD_US)\n", hold);
        }
        ascent::Stats stats;
        stats.screen_mode(screen_w, screen_h, float(mode.current.hz));
        dvr::StreamPlayer::State playback;
        uint64_t playback_checked=0;
        // The menu's rows of this receiver's own (app/ascent_controls.hpp,
        // the UI simulator's too).
        ascent::Controls controls(radio_model.camera(),radio_model.encoder(),radio_model.air_radio(),radio_model.air_unit(),radio_model.radio(),
                                  sky::menu_modes());
        std::vector<kestrel_ui::ReceiverChoice> screen_choices;
        // Auto first, as on the VRX Pro: for a screen that can be told from
        // another (its mode is saved by its ID).
        if (!screen.empty()) screen_choices.push_back({0, "Auto"});
        auto assets_for=[&](display::AscentMode m){
            return std::filesystem::is_directory(assets_root/(m.height==720?"1280x720":"1920x1080"));
        };
        for(const auto candidate:display::ascent_modes) if(receiver.screen->supports_mode(candidate) && assets_for(candidate) &&
            (candidate==mode.current || near(candidate) || screen_profile.usable(display::ascent_cal_key(candidate,receiver.screen->lists_mode(candidate)))))
            screen_choices.push_back({candidate.id(),candidate.label()});
        // DISPLAY > Refresh Sync, as on the VRX Pro (screen/refresh_sync_menu.hpp):
        // FOLLOW is the screen's clock trimmed to the camera, offered once
        // calibration saw the screen take it; LEAD the camera held to the
        // screen; AUTO FOLLOW where seen (LEAD where the clock cannot reach),
        // else LEAD. The screen's own, saved by its EDID ID.
        auto sync_facts=[&]{
            screen::SyncFacts f;
            f.bits=screen_profile.sync;
            f.clock_follow=true;
            f.pixel_clock_trim=board.pixel_clock_trim;
            f.calibrated=screen_profile.calibrated();
            f.has_auto=false;   // Auto here picks by the screen alone, never the camera
            f.lead_capable=g_camera_lead_mfps.load(std::memory_order_relaxed)!=0;
            f.camera_fps=float(g_camera_fps.load(std::memory_order_relaxed));
            f.now=receiver.screen->sync_status();
            for(const auto& c:screen_choices)
                for(const auto m:display::ascent_modes)
                    if(m.id()==c.value && m.height==mode.current.height)
                        f.modes.push_back({c.label,m.hz,receiver.screen->lists_mode(m),true,false});
            f.shown=saved_sync();
            return f;
        };
        // DVR > Format Card: what the firmware would erase, checked again when
        // the DVR tab opens; a first OK arms it, a second within 5 s starts it.
        kestrel_ui::FormatCardFlow<dvr::format_card::Card> format_card;
        // DVR > USB Storage: the card as a USB drive (ui/usb_storage_flow.hpp);
        // read from the helper's status at the start, never saved.
        kestrel_ui::UsbStorageFlow<dvr::usb_storage::Helper> usb_storage;
        kestrel_ui::SerialRate serial_rate;
        platform::SupplyReader supply(bsp::board());
        platform::TemperatureReader temperature(bsp::board());
        uint64_t local_next=0,pool_trim_next=0;
        // DISPLAY > No Signal, one setting with the VRX Pro's (base/no_signal.hpp):
        // SNOW (nothing to draw here) keeps the last picture, as it does there.
        int no_signal = settings.get(base::setting::no_signal);
        receiver.screen->keep_last_picture(no_signal != base::kNoSignalIdle);
        // The pairing window, from the menu or the bind button: not opened
        // while the quad is armed (ui/bind_guard.hpp).
        auto bind_refused=[&] {
            return kestrel_ui::bind_refused(model.backend.flight,kestrel_ui::monotonic_us(),
                                            radio_model.radio().state().bind_state==gnd::BIND_RUNNING);
        };
        controller.apply_receiver=[&](const std::string& id,int value) {
            // Nothing opens a file on the card while it is being formatted
            // under a receiver that keeps running.
            if(format_card.formatting() && (id=="record" || id.compare(0,5,"play:")==0 || id.compare(0,7,"delete:")==0))
                throw std::runtime_error("Wait for the format to finish");
            // RADIO > Bind opens no pairing window while the quad is armed
            // (ui/bind_guard.hpp).
            if(id=="bind" && bind_refused()) throw std::runtime_error(kestrel_ui::kBindRefusal);
            // Nor while it is the computer's.
            if(usb_storage.active() && (id=="record" || id=="format_card" || id.compare(0,5,"play:")==0 || id.compare(0,7,"delete:")==0))
                throw std::runtime_error(dvr::usb_storage::kRefusal);
            if(id=="usb_storage") {
                const uint64_t t=kestrel_ui::monotonic_us();
                const bool busy=recorder.is_recording() || recorder.state().finishing || player.state().busy || player.state().deleting;
                return usb_storage.enter(busy?"Stop recording and playback first":
                                         controller.armed(t)?"Disarm first":
                                         format_card.formatting()?"Wait for the format to finish":
                                         mode.pending?"Keep or revert the new screen mode first":"");
            }
            if(id=="calibrate_screen") {
                if(cal.phase!=display::AscentCalibration::Phase::Off) return std::string();
                if(recorder.is_recording() || recorder.state().finishing || player.state().busy || player.state().deleting)
                    throw std::runtime_error("Wait for recording or playback to finish first");
                if(mode.pending)throw std::runtime_error("Keep or revert the new screen mode first");
                if(controller.armed(kestrel_ui::monotonic_us()))throw std::runtime_error("Disarm before calibrating the screen");
                // A screen with no EDID ID: nothing would tell it from the
                // next such screen, so nothing found could be kept for it.
                if(screen.empty())throw std::runtime_error("This screen sends no EDID ID: nothing found could be kept");
                std::vector<display::CalMode> modes;
                for(const auto m:display::ascent_cal_order)
                    if(receiver.screen->can_drive(m) && assets_for(m))
                        modes.push_back(display::ascent_cal_mode(m,receiver.screen->lists_mode(m)));
                if(modes.empty())throw std::runtime_error("No screen mode to try here");
                // Refresh Sync FOLLOW tried last, in the mode the screen is in,
                // where this firmware can trim its clock.
                const std::string follow=receiver.screen->can_follow()
                    ?display::ascent_cal_key(mode.current,receiver.screen->lists_mode(mode.current)):std::string();
                printf("menu: screen calibration of %s: %zu modes%s, its intro\n",screen.c_str(),modes.size(),
                       follow.empty()?"":" and FOLLOW");
                // After a no, back to the mode it is in now - seen working -
                // and asked about: a screen that stays black there is stuck.
                auto run=std::make_unique<display::CalibrationRun>(std::move(modes),follow);
                run->set_home(display::ascent_cal_key(mode.current,receiver.screen->lists_mode(mode.current)),
                              mode.current.label());
                cal.open(std::move(run),screen,mode.current,kestrel_ui::monotonic_us(),screen_profile.skip);
                cal.menu_was_open=model.menu_open;
                model.menu_open=false;
                return std::string();
            }
            if(id=="refresh_sync") {
                // None of these changes the screen's timing (the clock is
                // moved by a fraction of a percent at most), so no trial:
                // kept at once.
                if(!screen::sync_takes(value,sync_facts()))
                    throw std::runtime_error("Not offered on this screen");
                receiver.screen->set_sync_mode(value,screen_profile.follow_ok());
                if(!screen.empty()) {settings.set(display::setting::display_lock(screen),value);settings.flush();}
                printf("menu: refresh sync %s\n",screen::refresh_sync_label(value));
                return std::string();
            }
            if(id=="screen_mode") {
                if(cal.phase!=display::AscentCalibration::Phase::Off)throw std::runtime_error("Calibrate Screen is running");
                if(mode.pending) {
                    mode.keep();
                    save_mode();
                    return std::string("Screen mode saved");
                }
                if(recorder.is_recording() || recorder.state().finishing || player.state().busy || player.state().deleting)
                    throw std::runtime_error("Wait for recording, playback or deletion to finish before changing screen mode");
                if(std::none_of(screen_choices.begin(),screen_choices.end(),[&](const auto& choice){return choice.value==value;}))
                    throw std::runtime_error("Screen mode or compiled assets unavailable");
                if(value==0) {
                    // Auto: the screen's own mode forgotten; a mode it lists,
                    // so no trial. A restart only if that is another mode.
                    settings.remove(display::setting::screen_mode(screen));
                    settings.flush();
                    mode.automatic=true; mode.recovered=false; mode.rescued.reset();
                    const auto pick=auto_pick();
                    printf("menu: screen mode Auto%s\n",pick?(" - "+pick->label()).c_str():"");
                    if(pick && *pick!=mode.current) {mode.current=mode.confirmed=*pick; mode.restart=true; model.quit=true;}
                    else model.screen_mode="Auto";
                    return std::string("Screen mode: Auto");
                }
                mode.select(display::AscentMode::from_id(value)); model.quit=mode.restart;
                return std::string("Testing screen mode");
            }
            if(id=="no_signal") {
                if(value!=base::kNoSignalIdle && value!=base::kNoSignalLast)throw std::runtime_error("No Signal is IDLE SCREEN or LAST PICTURE");
                no_signal=value;settings.set(base::setting::no_signal,value);settings.flush();
                receiver.screen->keep_last_picture(value != base::kNoSignalIdle);
                return std::string(value==base::kNoSignalIdle?"No Signal: idle screen":"No Signal: last picture");
            }
            if(id=="picture_size") {
                if(value<60 || value>100 || value%5)throw std::runtime_error("Picture Size is 60% to 100%");
                if(controller.armed(kestrel_ui::monotonic_us()))throw std::runtime_error("Disarm before changing Picture Size");
                if(recorder.is_recording() || recorder.state().finishing || player.state().busy || player.state().deleting)
                    throw std::runtime_error("Wait for recording or playback to finish first");
                if(mode.pending)throw std::runtime_error("Keep or revert the new screen mode first");
                settings.set(hud::setting::picture_scale,value);settings.flush();
                // The decoder and the UI take a new size from the start.
                if(value!=o.platform.picture_scale){mode.restart=true;model.quit=true;}
                return "Picture Size " + std::to_string(value) + "%";
            }
            if(id=="dvr_audio_record") {
                settings.set(dvr::setting::dvr_audio_record,value!=0);
                settings.flush();
                recorder.set_audio_enabled(value!=0);
                printf("menu: audio record %s (next recording)\n",value?"ON":"OFF");
                return std::string(value?"Audio Record ON (next recording)":"Audio Record OFF");
            }
            if(id=="format_card") {
                const uint64_t t=kestrel_ui::monotonic_us();
                const bool busy=recorder.is_recording() || recorder.state().finishing || player.state().busy || player.state().deleting;
                // Where the helper does not restart the receiver, it reads the outcome (below).
                return format_card.enter(t,busy?"Stop recording and playback before formatting":
                                         controller.armed(t)?"Disarm before formatting":"");
            }
            if(id=="record") {
                if(player.state().deleting)throw std::runtime_error("Wait for recording deletion to finish");
                // A trial that runs out restarts the session, which would end
                // a recording started during it.
                if(!recorder.is_recording() && mode.pending)
                    throw std::runtime_error("Keep or revert the new screen mode first");
                if(!recorder.is_recording() && (player.state().busy || !model.backend.media.video_fresh(kestrel_ui::monotonic_us()) || !recorder.state().storage_ready))
                    throw std::runtime_error("Recording needs live video and writable storage");
                recorder.toggle(); return std::string("Recording change requested");
            }
            if(id.compare(0,5,"play:")==0) {
                const auto rec=recorder.state();
                if(recorder.is_recording() || rec.finishing)throw std::runtime_error("Stop recording and wait for it to finish saving first");
                if(mode.pending)throw std::runtime_error("Keep or revert the new screen mode first");
                player.play(id.substr(5));playback=player.state();playback_checked=0;return std::string("Opening recording");
            }
            if(id.compare(0,7,"delete:")==0) {
                const auto rec=recorder.state();
                if(recorder.is_recording() || rec.finishing)throw std::runtime_error("Stop recording and wait for saving before deleting");
                player.erase(id.substr(7));playback_checked=0;
                return std::string("Deleting recording...");
            }
            if(id=="playback_stop") {player.stop();return std::string("Playback stopped");}
            if(id=="playback_pause") {player.pause();return std::string("Playback pause changed");}
            if(id=="playback_seek") {
                player.seek_relative(value,model.backend.playback_position_us);
                playback_checked=0;return std::string("Playback seek requested");
            }
            if (id=="trick_mode") return kestrel_ui::trick_score::apply(settings,value);
            return controls.apply(id,value,model,kestrel_ui::monotonic_us());
        };
        // SYSTEM > Debug, as the VRX Pro's (hud/osd_ui.cpp): this receiver's
        // log on the card, from now on while on, and the air unit's.
        sd_log::init(o.recordings);
        sd_log::set_enabled(model.debug);
        radio_model.air_unit().set_logs(model.debug);
        bool debug_on = model.debug;
        // The card given to the computer: this receiver's log on it closed
        // first (the helper could not unmount it), opened again once back.
        usb_storage.on_card = [&](bool back) { sd_log::set_enabled(back && debug_on); };
        // The same while it is formatted.
        format_card.on_card = [&](bool back) { sd_log::set_enabled(back && debug_on); };
        controller.save_preferences = [&](const auto &p) {
            if (p.debug != debug_on) {
                debug_on = p.debug;
                // (The card away or being formatted: on_card opens it once back.)
                sd_log::set_enabled(p.debug && !usb_storage.active() && !format_card.formatting());
                radio_model.air_unit().set_logs(p.debug);
            }
            if (!o.settings_file.empty()) kestrel_ui::store_preferences(settings, p);
        };
        // The fpvOS configurator's changes (ui/remote_config.hpp): the canopy's spots.
        std::unique_ptr<kestrel_ui::remote_config::Watcher> configurator;
        if (!o.settings_file.empty()) {
            configurator = std::make_unique<kestrel_ui::remote_config::Watcher>(settings);
            configurator->publish(model.preferences());
        }
        kestrel_ui::Input input(o.input, o.control, false);
        auto panel = platform::make_native_panel();
        model.input_sources = input.sources() + panel->sources();
        ascent::Controls::menu_caps(model, panel->has_buzzer());
        // A sound of kind (ui/beeps.hpp), where ALERTS has it on.
        auto beep = [&](int kind, platform::PanelTone tone = platform::PanelTone::Click) {
            if (kestrel_ui::beep_on(model.beeps, kind)) panel->beep(tone);
        };
        // The start-up tone, where ALERTS > Startup Tone has it: once per
        // process - a session recreated in place (a new Picture Size, a
        // screen mode trial) builds a new panel but is no new start.
        static bool started = false;
        if (!started && model.startup_beep) panel->beep(platform::PanelTone::Startup);
        started = true;
        model.control_path = o.control;
        model.hud_style = o.vector ? "vector" : "canopy";
        // Passive HUD telemetry can rebuild large canopy images. Keep that
        // work off the menu thread; completed shared-memory images are leased
        // until the UI has finished drawing them.
        const auto hud_executable=std::filesystem::read_symlink("/proc/self/exe").parent_path() /
            (o.vector ? "kestrel-hud-vector" : "kestrel-hud");
        kestrel_ui::HudClient hud(ui_w,ui_h,o.assets,hud_executable.string(),model.ui_scale,model.arena_style()!=0,
                                  model.hud_placement());
        kestrel_ui::View view(controller, ui_w, ui_h, o.assets, &hud);
        // The HUD overlay track of each FPV recording (app/overlay_recording.hpp),
        // the same as the VRX Pro's: the View's layers into the recorder's file.
        // The bench's comparison (tools/bench/flight_replay.sh OVERLAY_LEVEL=):
        // the overlay track's zlib level, in place of overlay::Encoder's.
        overlay::Encoder::Options overlay_options;
        if (const char* level = getenv("KESTREL_OVERLAY_LEVEL")) {
            overlay_options.level = std::clamp(atoi(level), 0, 9);
            printf("overlay: zlib level %d (KESTREL_OVERLAY_LEVEL)\n", overlay_options.level);
        }
        app::OverlayRecording<kestrel_ui::View> overlay_recording(recorder.inbox(), view, overlay_options);
        // A played recording's HUD from its overlay track (the unified
        // recording's; older ones replay their sidecar's below).
        overlay::Player replay_overlay;
        view.set_replay_overlay(&replay_overlay);
        uint64_t replay_generation=~uint64_t(0);
        bool replay_layers=false;   // replay_overlay holds a clip's layers
        std::vector<std::vector<uint8_t>> replay_samples;
        model.backend.bf_available=view.betaflight_available();
        uint32_t bf_version=~uint32_t(0);
        uint32_t fc_last_frames=0;
        flight_controller.set_cell_size(1,1);
        if (o.menu)
            controller.open_menu();
        const auto start = kestrel_ui::monotonic_us();
        mode.started(start);
        // A built-in panel (the goggles') takes one mode and stays what it is.
        const bool built_in = *board.fixed_screen_id || !receiver.screen->can_drive({720, 60});
        std::unique_ptr<display::ScreenWatcher> screen_watch;
        if (!o.explicit_mode && !built_in)
            screen_watch = std::make_unique<display::ScreenWatcher>(screen, [](std::string& id, bool probe) {
                char text[64];
                id.clear();
                if (probe) ::screen_reprobe();
                if (::screen_id(text, sizeof(text))) id = text;
                return ::screen_connected() != 0;
            });
        // A calibration step's answer window opens with the session that shows it.
        // A step's session with the screen's EDID ID gone or another's: the
        // screen stuck (or swapped) - the run ends, nothing saved.
        if(cal.screen_now(screen,mode,settings,start) && mode.restart) model.quit=true;
        if(cal.phase==display::AscentCalibration::Phase::Run) {
            cal.since_us=start;
            cal.follow_on=false;
            if(cal.in_follow()) printf("calibrate: %s, its own mode first\n",cal.run->follow_label().c_str());
            else if(cal.run && cal.run->stage()==display::CalibrationRun::Stage::Check)
                printf("calibrate: back to %s - is the picture back?\n",cal.run->home_label().c_str());
            else if(cal.run) printf("calibrate: %zu of %zu - %s\n",cal.run->index()+1,cal.run->count(),cal.run->mode().label.c_str());
            if(panel->has_buzzer()) panel->beep(platform::PanelTone::Click);   // for a screen gone black
        }
        // A mode on trial asks in the middle of the screen (below), menu shut.
        uint64_t drawn = 0, frame_deadline=start;
        bool was_browsing=false,was_gallery=false; int recording_listed=0;
        std::shared_ptr<const media::Thumbnail> live_tile_frozen; bool live_tile_sampling=false;
        std::string recording_listed_file;
        int previous_bind = gnd::BIND_IDLE;
        std::string recording_error,thumbnail_session,unsupported_video,held_notice;
        kestrel_ui::BatteryAlarms battery_alarms;
        // How a format (which restarted us) went, said once the screen is up.
        // Not held for a disarmed flight controller as held_notice is: after
        // a format there is often none linked, and it would never be said.
        std::string start_notice=format_card.result();
        std::vector<uint8_t> playback_hud_bytes;
        std::shared_ptr<const kestrel_ui::HudData> playback_hud;
        uint64_t profile_start = start, profile_loops = 0, profile_drawn = 0, profile_presented = 0, profile_ui_flips = 0;
        uint64_t render_us = 0, overlay_us = 0, longest_loop_us = 0;
        uint64_t longest_render_us = 0, longest_overlay_us = 0;
        std::array<uint64_t, 4> profile_parts{};
        uint64_t reveal_frames = 0;   // the screen's picture count the reveal last saw
        uint64_t hud_recorded_us = 0;  // the recording's last HUD snapshot (record_hud)
        uint64_t frame_bytes = 0;
        uint64_t profile_copy_us = 0, profile_bytes = 0;
        kestrel_ui::FrameRate frame_rate;
        // SYSTEM > Debug's figures (ui/resources.hpp): /proc and the video counts
        // (hal/video_counts.hpp) read once a second on its own thread. The
        // encoder's only where this receiver has one (else recordings are
        // of the stream as it comes, and it would read 0/s).
        const bool rec_encoder=!hal::Wave5RecEncoder::find_device().empty();
        kestrel_ui::ResourceMonitor resources([rec_encoder] {
            using namespace hal::video_counts;
            return kestrel_ui::VideoCounts{(long long)decoded.load(std::memory_order_relaxed),
                                           (long long)dropped.load(std::memory_order_relaxed),
                                           rec_encoder?(long long)encoded.load(std::memory_order_relaxed):-1};
        });
        uint64_t resources_seen = 0;
        unsigned screen_source = 0;  // the air unit the screen was last told of
        while (!interrupted && !model.quit && !source_exited && !receiver.screen->failed() &&
               !receiver.decoder->failed()) {
            const auto now = kestrel_ui::monotonic_us();
            if (configurator && configurator->poll(now)) {
                auto p = model.preferences();
                try {
                    // What the configurator sets: the canopy's spots, its place and its size.
                    const auto set = kestrel_ui::load_preferences(settings);
                    p.canopy_layout = set.canopy_layout; p.hud_height = set.hud_height; p.hud_inset = set.hud_inset;
                    p.ui_scale = set.ui_scale;
                    model.set_preferences(p);
                }
                catch (const std::exception& error) { fprintf(stderr, "configurator: %s\n", error.what()); }
                configurator->publish(model.preferences());
            }
            // A screen mode on trial is kept when the craft arms, as on the VRX
            // Pro; one tried while armed is not reverted in the air (that
            // restarts the session, radio and HDMI included) but once it has
            // landed.
            const bool arming=controller.take_arming();
            if(arming && mode.pending) {
                mode.keep();
                save_mode();
                printf("menu: screen mode %s kept (armed)\n",mode.current.label().c_str());
            }
            if(mode.pending && mode.deadline && now>=mode.deadline && controller.armed(now)) mode.deadline=now+1000000;
            if(mode.tick(now)) break;
            // Another screen plugged in, or its EDID there at last: the session
            // again, in that screen's own mode - not in flight, nor over
            // something that a restart would cut short.
            if(screen_watch && screen_watch->changed() && !controller.armed(now) && !mode.pending &&
               cal.phase==display::AscentCalibration::Phase::Off && !recorder.is_recording() && !recorder.state().finishing &&
               !player.state().busy && !player.state().deleting && !format_card.formatting() && !usb_storage.active()) {
                mode.arrived=screen_watch->changed_id();
                printf("screen: now %s, was %s - starting again to set it up\n",mode.arrived.c_str(),screen.empty()?"none read":screen.c_str());
                mode.restart=true;
                break;
            }
            // Calibrate Screen: armed, it stops (the picture is needed); a
            // step not answered in time is a no; the result goes by itself.
            // FOLLOW's step: the screen's clock moved once its own mode has
            // held kFollowSettleMs, with a beep; still otherwise.
            {
                const bool follow=cal.in_follow() && cal.follow_ready(now);
                if(follow!=cal.follow_on) {
                    cal.follow_on=follow;
                    receiver.screen->calibrate_follow(follow);
                    if(follow && panel->has_buzzer()) panel->beep(platform::PanelTone::Click);
                }
            }
            // Done and kept: Refresh Sync as calibration found it, now.
            if(cal.phase==display::AscentCalibration::Phase::Result && cal.saved) {
                cal.saved=false;
                screen_profile=display::ScreenProfile::load(settings,screen);
                receiver.screen->set_sync_mode(saved_sync(),screen_profile.follow_ok());
            }
            if(cal.phase==display::AscentCalibration::Phase::Run) {
                if(arming || controller.armed(now)) cal.stop(mode,now);
                else if(now-std::min(now,cal.since_us)>=uint64_t(cal.run->answer_ms())*1000) {
                    printf("calibrate: no answer\n");
                    cal.answer(false,mode,settings,now);
                }
                if(mode.restart) break;
            } else if(cal.phase==display::AscentCalibration::Phase::Result && now-cal.since_us>=cal.kResultUs) {
                cal.close();
            }
            air::FcChunk chunk;
            while(radio_model.fc().take(chunk)) {
                if(chunk.screen_reset) {
                    flight_controller.reset_screen();
                    model.backend.serial={}; model.backend.flight={};
                    fc_last_frames=flight_controller.msp_counts().frames;
                }
                // --flight-script: the script is the flight controller; the live one's bytes are dropped.
                if(chunk.n && !flight_replay) flight_controller.parse_bytes(chunk.b,chunk.n);
            }
            if (flight_replay) {
                // Its clock starts with the live picture: armed before it,
                // Record on Arm would refuse (no video yet).
                if (!flight_replay_t0 && model.backend.media.video_fresh(now)) {
                    flight_replay_t0 = now; printf("flight script: started\n");
                }
                if (flight_replay->done()) { flight_replay->restart(); flight_replay_t0 = now; printf("flight script: again\n"); }
                if (flight_replay_t0) flight_replay->step(now - flight_replay_t0, now,
                    [&](uint16_t f, const uint8_t* p, size_t n) { flight_controller.handle_msp_frame(f, p, n); }, model.backend);
            }
            const auto fc_counts=flight_controller.msp_counts();
            model.backend.serial.frames=fc_counts.frames;
            model.backend.serial.bytes=fc_counts.bytes;
            if(fc_counts.frames!=fc_last_frames) model.backend.serial.stamp_us=now;
            serial_rate.update(model.backend.serial,now,model.menu_open&&model.tab==7);   // AIR UNIT > SERIAL open
            fc_last_frames=fc_counts.frames;
            // Betaflight's canvas is cleared on the idle screen and drawn
            // nothing while it is up (MspOsd::set_idle): the last flight's
            // characters are not left over the background. The same rule as
            // the VRX Pro's GLES HUD (draw_betaflight).
            flight_controller.set_idle(model.reveal.state()==kestrel_ui::VideoReveal::State::Background);
            model.backend.flight=flight_controller.get_telem();
            model.backend.flight_version=flight_controller.content_version();
            if(bf_version!=model.backend.flight_version) {
                bf_version=model.backend.flight_version; model.backend.bf_grid.fill(0);
                flight_controller.draw_region(0,0,20,53,0,0,[&](float x,float y,const std::vector<uint16_t>& span) {
                    const int row=int(-y),col=int(x);
                    if(row<0 || row>=20)return;
                    for(size_t i=0;i<span.size() && col+int(i)<53;++i) if(col+int(i)>=0)
                        model.backend.bf_grid[row*53+col+i]=span[i];
                });
            }
            if (o.seconds && now - start >= uint64_t(o.seconds) * 1000000)
                break;
            if (menu_requested) {
                menu_requested = 0;
                controller.key(kestrel_ui::Key::Menu);
            }
            // The radio names each paired air unit as it links (before its
            // pictures): the screen keeps each one's camera rate.
            if (const unsigned peer = unsigned(settings.get(radio::setting::ar8030_last_peer)); peer != screen_source) {
                screen_source = peer;
                char id[16];
                std::snprintf(id, sizeof id, "%08X", peer);
                if (peer) receiver.screen->set_source(id);
            }
            const auto video = receiver.screen->video_stats();
            // The live decoder's last picture, or the screen's last one put up:
            // strips are decoded by the joiner's own decoders while the live
            // one lets go, so only the screen sees those.
            model.backend.media.video_stamp_us = std::max(receiver.decoder->last_frame_us(), video.stamp_us);
            // The idle screen gives way to the picture as on every receiver
            // (ui/video_reveal.hpp): the screen's pictures, each one clean
            // (the decoder starts at a keyframe), at the video's rate.
            if (video.frames > reveal_frames) {
                const int cap_kbps = settings.get(radio::setting::ar8030_max_kbps);
                const auto edge = model.reveal.picture(now, true, model.backend.link.video_mbps, cap_kbps);
                if (edge == kestrel_ui::VideoReveal::Edge::Waiting)
                    printf("[UI] first picture - live once the video is above %.0f Mbit/s\n",
                           kestrel_ui::VideoReveal::reveal_mbps(cap_kbps));
                else if (edge == kestrel_ui::VideoReveal::Edge::Started)
                    printf("[UI] zoom into the picture after %.1f s: video %.1f Mbit/s%s\n", model.reveal.waited_us() / 1e6,
                           model.backend.link.video_mbps, model.reveal.timed_out() ? " (timed out)" : "");
            }
            reveal_frames = video.frames;
            // Decoded pictures the display drops (another size) are no video
            // on the screen: the idle status shows, not RECEIVING VIDEO.
            if(video.rejected_us && now>=video.rejected_us && now-video.rejected_us<2000000)
                model.backend.media.video_stamp_us=0;
            model.backend.video = {};
            model.backend.video.stamp_us = video.stamp_us;
            model.backend.video.width = video.width;
            model.backend.video.height = video.height;
            model.backend.video.fps = video.fps;
            model.backend.video.camera_lines = g_camera_lines.load(std::memory_order_relaxed);
            model.backend.video.camera_fps = g_camera_fps.load(std::memory_order_acquire);
            model.backend.video.latency_ms = video.latency_ms;
            model.backend.video.nslices = std::min(video.nslices, int(model.backend.video.slice_ms.size()));
            for (int k = 0; k < model.backend.video.nslices; k++) model.backend.video.slice_ms[size_t(k)] = video.slice_ms[k];
            if (const auto timing = radio_model.timing().state(); timing.air_delay_valid)
                model.backend.video.air_ms = timing.air_delay_ms;
            const auto state = radio_model.radio().state();
            // HUD > Stats: the pictures shown, always (the page opens on the
            // last three minutes); its view only while it is open.
            stats.take(*receiver.screen, state, radio_model.air_radio(), now);
            auto stats_view = [&] {
                const auto &t = model.backend.vrx;
                const float vrx_c = t.cpu_temperature_x100 != kestrel_ui::Telemetry::unavailable ? t.cpu_temperature_x100 / 100.0f : -1;
                const float vtx_c = model.backend.link.vtx_temperature_valid ? model.backend.link.vtx_temperature_c : -1;
                return stats.view(model.stats_window, now, *receiver.screen, state,
                                  radio_model.air_radio().state().resend_known, vtx_c, vrx_c);
            };
            if (model.stats_open) {
                model.backend.stats_still.reset();
                if (auto view = stats_view()) {
                    model.backend.stats = std::move(view);
                    ++model.backend.stats_revision;
                }
            } else {
                if (model.backend.stats) {
                    model.backend.stats.reset();
                    stats.closed();
                }
                // The strip's STATS tile: one view as the strip opens, held still
                // (the page itself moves; this tile is drawn once).
                if (model.scene == kestrel_ui::SceneMode::GalleryBrowse) {
                    if (!model.backend.stats_still)
                        if (auto view = stats_view()) {
                            model.backend.stats_still = std::move(view);
                            ++model.backend.stats_still_revision;
                            stats.closed();
                        }
                } else if (model.backend.stats_still) {
                    model.backend.stats_still.reset();
                }
            }
            auto &telemetry = model.backend.vrx;
            // Video buffers a stall or a relink filled go back to the kernel
            // once free again; steady video cycles through the first few.
            if(now>=pool_trim_next) {pool_trim_next=now+5000000;video_pool::trim(8);}
            // The receiver's SoC temperature and its supply (RX SUPPLY on the
            // HUD), once a second, from wherever this box's BSP says they are
            // (platform/temperature.hpp, platform/supply.hpp). Each is found
            // and shown on its own: one missing never hides the other.
            if(now>=local_next) {
                local_next=now+1000000;
                const int millidegrees=temperature.millidegrees(now/1000);
                telemetry.cpu_temperature_x100=millidegrees==platform::TemperatureReader::none
                    ? kestrel_ui::Telemetry::unavailable : millidegrees/10;
                if(millidegrees!=platform::TemperatureReader::none) telemetry.local_stamp_us=now;
                telemetry.voltage_mv=supply.millivolts(now/1000);
                if(telemetry.voltage_mv) telemetry.local_stamp_us=now;
            }
            telemetry.stamp_us = state.link.last_update_ms * 1000;
            telemetry.connected = state.link.active && state.link.state == gnd::kLinkUp;
            // The video arrives on RX; link.mcs is this receiver's uplink TX MCS.
            telemetry.mcs = telemetry.connected ? state.link.rx_mcs_val : -1;
            telemetry.frequency_mhz = state.link.tx_freq;
            flight_controller.set_motion_wanted(model.dynamic>0 && telemetry.link_valid(now));
            if(model.dynamic && telemetry.link_valid(now) && model.backend.media.video_fresh(now) && !model.menu_open) {
                constexpr float scale[]={0,.5f,1,3};bool moving=false;
                flight_controller.get_hud_offset(model.backend.hud_dx,model.backend.hud_dy,model.backend.hud_bank,scale[model.dynamic],moving);
            } else {
                flight_controller.reset_hud_motion();model.backend.hud_dx=model.backend.hud_dy=model.backend.hud_bank=0;
            }
            // Native ranging is metres; the legacy raw field is not reused.
            telemetry.distance_raw = kestrel_ui::Telemetry::unavailable;
            model.backend.service.connected = o.radio;
            model.backend.service.provider_connected = telemetry.fresh(now);
            if(cal.phase!=display::AscentCalibration::Phase::Off) {
                model.prompt=cal_prompt(cal,now);
            } else if(mode.pending) {
                const int left=int((mode.deadline>now?mode.deadline-now:0)+999999)/1000000;
                model.prompt={"KEEP THIS SCREEN MODE?",mode.current.label(),
                    {"Nothing to do if the picture is wrong: it goes back by itself."},
                    {{"ENTER","Keep"},{"BACK","Go back"}},std::to_string(left)+" s",""};
            } else if(usb_storage.showing()) {
                // DVR > USB Storage: the card is the computer's while it shows.
                model.prompt=usb_storage.prompt();
            } else model.prompt={};
            {
                // HUD > Trick Library: the tricks, and each one's record.
                model.backend.trick_library=trick_library;
                // Only its page shows the record (opened from the menu): 13-20
                // takes of the tricks' lock a frame, shared with the IMU thread,
                // for nothing in flight.
                if(model.menu_open || model.library_open || model.backend.trick_library_stats.empty())
                    kestrel_ui::trick_score::library_stats(model.backend);
                // HUD > Trick Score: what to draw, and what to save.
                const int64_t now_ms=int64_t(kestrel_ui::monotonic_us()/1000);
                const motion::TrickView tv=motion::Tricks::get().view(now_ms);
                auto& ts=model.backend.tricks;
                ts.on=tv.on;ts.flying=tv.flying;ts.have_last=tv.have_last;ts.summary=tv.summary;
                ts.new_best=tv.ended.new_best;ts.stats_page=flight_controller.stats_page();
                ts.score=tv.score;ts.best=tv.best;ts.tricks=tv.tricks;
                ts.combo_n=tv.combo_n;ts.combo_mult=motion::TrickScore::mult(std::max(1,tv.combo_n));ts.combo_points=tv.combo_points;
                ts.last_points=tv.last.points;ts.last_name=tv.have_last?tv.last.name:"";
                ts.banked_points=tv.banked_points;ts.banked_n=tv.banked_n;ts.banked_mult=motion::TrickScore::mult(std::max(1,tv.banked_n));
                ts.score_before=tv.score_before;
                ts.ended_score=tv.ended.score;ts.ended_tricks=tv.ended.tricks;ts.ended_best_combo=tv.ended.best_combo;
                ts.best_trick=tv.ended.best_trick;
                ts.now_ms=now_ms;ts.combo_until_ms=tv.combo_until_ms;ts.combo_ms=motion::TrickScore::kComboMs;
                ts.last_ms=tv.last_ms;ts.banked_ms=tv.banked_ms;ts.summary_ms=tv.summary_ms;
                ts.summary_for_ms=motion::Tricks::kSummaryMs;
                kestrel_ui::trick_score::save(settings);
            }
            if(!playback_checked || now-playback_checked>=250000) {
                const bool was_busy=playback.busy;
                const auto deletion_revision=playback.deletion_revision;
                playback=player.state();playback_checked=now;
                model.backend.recordings.clear();
                for(size_t i=0;i<playback.recordings.size();++i) {
                    const auto& clip=playback.recordings[i];
                    model.backend.recordings.push_back({clip.name,clip.size,nullptr,i<playback.durations.size()?playback.durations[i]:0.0});
                }
                controller.gallery_listed();
                if(playback.deletion_revision!=deletion_revision && model.scene==kestrel_ui::SceneMode::GalleryBrowse)
                    model.feedback=playback.deletion_message;
                if(was_busy && !playback.busy && model.scene==kestrel_ui::SceneMode::GalleryPlayback) {
                    controller.set_scene(kestrel_ui::SceneMode::GalleryBrowse);
                    model.feedback=playback.error.empty()?"Playback finished":playback.error;
                }
            }
            model.backend.media.playback_known=true;model.backend.media.playing=playback.playing;
            model.backend.media.playback_id=playback.file;
            model.backend.playback_busy=playback.busy;model.backend.playback_paused=playback.paused;
            model.backend.playback_seeking=playback.seeking;
            model.backend.playback_position_us=playback.seeking?playback.seek_target_us:playback.position_us;
            model.backend.playback_duration_us=playback.duration_us;
            model.backend.playback_error=playback.error;
            const auto recording=recorder.state();
            // The recordings' folder is listed when someone looks at it (the
            // menu or the gallery opens) or a recording starts or is saved,
            // not twice a second from boot.
            const bool browsing=model.menu_open || model.scene==kestrel_ui::SceneMode::GalleryBrowse;
            const int listed_state=(recording.recording?1:0)|(recording.finishing?2:0);
            // A recording that went on in a new file (the camera's mode
            // changed under it) lists the one it finished.
            if((browsing && !was_browsing) || listed_state!=recording_listed ||
               (recording.recording && recording.file!=recording_listed_file)) player.refresh();
            was_browsing=browsing; recording_listed=listed_state; recording_listed_file=recording.file;
            const auto thumbnail_id=recording.recording && recording.frames?recording.file:std::string();
            if(thumbnail_id!=thumbnail_session) {
                thumbnails.cancel();thumbnail_session=thumbnail_id;
                if(!thumbnail_id.empty())thumbnails.arm(std::filesystem::path(recording.file).filename().string(),now);
            }
            if(model.scene==kestrel_ui::SceneMode::GalleryBrowse) {
                // The strip's previews: the tiles on the screen and one more
                // either side (at most five), at their saved size - the view scales
                // them to the tile.
                const float scroll=float(model.gallery_selected);
                for(int tile=0;tile<model.gallery_live();++tile) {
                    auto& clip=model.backend.recordings[size_t(model.gallery_live()-1-tile)];
                    clip.thumbnail=std::fabs(float(tile)-scroll)<2.2f?thumbnails.get(clip.name,320,180):nullptr;
                }
            }
            // The live tile: one picture of the live video, the first decoded
            // after the strip opens, held still while it is up (sampling it
            // on goes on the CPU, and the decoder's scaler needs a new decoder
            // and keyframe each way, ~1.6 s). Not under the stats page, whose
            // live picture is the video itself; Back from it takes a new one.
            {
                const bool want=model.scene==kestrel_ui::SceneMode::GalleryBrowse && !playback.busy && !model.stats_open;
                if(!want) {
                    if(live_tile_frozen || live_tile_sampling) thumbnails.want_live(false);
                    live_tile_frozen=nullptr;live_tile_sampling=false;model.backend.live_picture_us=0;
                } else if(!live_tile_frozen) {
                    // want_live(false) dropped the last session's picture: what
                    // comes now was decoded since the strip opened.
                    if(!live_tile_sampling) {thumbnails.want_live(true,480*ui_h/1080,270*ui_h/1080);live_tile_sampling=true;}
                    uint64_t at=0;
                    if(auto p=thumbnails.live(&at)) {
                        live_tile_frozen=p;model.backend.live_picture_us=at;
                        thumbnails.want_live(false);live_tile_sampling=false;
                    }
                }
                model.backend.live_picture=live_tile_frozen;
            }
            // The gallery closed: its decoded previews (up to 12 at 320x180
            // ARGB) go, not only at the next capture.
            const bool in_gallery=model.scene==kestrel_ui::SceneMode::GalleryBrowse ||
                                  model.scene==kestrel_ui::SceneMode::GalleryPlayback;
            if(was_gallery && !in_gallery) {
                for(auto& clip:model.backend.recordings) clip.thumbnail=nullptr;
                thumbnails.drop();
            }
            was_gallery=in_gallery;
            model.backend.media.recording_known=true; model.backend.media.recording=recording.recording;
            model.backend.media.recording_id=recording.file;
            model.backend.media.recording_direct=recording.recording && !decoded_rec->available();
            {
                // DVR > Record on Arm (ui/record_on_arm.hpp, the VRX Pro's too):
                // started and stopped as the REC button does. The flight
                // controller quiet for 2 s is not known (-1), and stops nothing.
                const auto act=record_on_arm.update(now/1000,controller.arm_state(now),model.rec_on_arm,recording.recording,recording.file);
                // A start the recorder is already carrying out (its file not
                // open yet) is not asked again: "record" toggles, and would stop it.
                if(act!=kestrel_ui::RecordOnArm::Action::None &&
                   !(act==kestrel_ui::RecordOnArm::Action::Start && recorder.is_recording())) {
                    const bool start=act==kestrel_ui::RecordOnArm::Action::Start;
                    const bool again=start && record_on_arm.starts()>1;
                    if(again) printf("dvr: armed - recording, asked again (%d)\n",record_on_arm.starts());
                    else if(start) printf("dvr: armed - recording\n");
                    else printf("dvr: disarmed 3 s - recording %s stopped\n",recording.file.c_str());
                    // As the REC button: one beep as it starts, two as it
                    // ends, the failure tone when it would not start.
                    try {controller.apply_receiver("record",0);
                         beep(kestrel_ui::kBeepRecording,start?platform::PanelTone::RecordStart:platform::PanelTone::RecordStop);}
                    catch(const std::exception& e) {printf("dvr: record on arm: %s\n",e.what());
                         if(!again) beep(kestrel_ui::kBeepRecording,platform::PanelTone::Failure);}
                }
            }
            {
                // Every row of the receiver's own, from what it is doing now.
                ascent::ControlFacts f;
                f.screen_mode_id=mode.automatic && !mode.pending ? 0 : mode.current.id();
                f.screen_choices=screen_choices;
                f.mode_pending=mode.pending; f.mode_deadline_us=mode.deadline;
                f.calibrating=cal.phase!=display::AscentCalibration::Phase::Off;
                f.calibrated=screen_profile.calibrated();
                f.screen_has_id=!screen.empty();
                f.sync=sync_facts();
                f.picture_scale=o.platform.picture_scale;
                f.no_signal=no_signal==base::kNoSignalIdle?base::kNoSignalIdle:base::kNoSignalLast;
                f.picture_full_size=VdecV4l2::picture_state()==2;
                f.recordings=playback.recordings.size();
                f.recording=recorder.is_recording(); f.finishing=recording.finishing;
                f.storage_ready=recording.storage_ready; f.playback_busy=playback.busy;
                f.video_fresh=model.backend.media.video_fresh(now);
                f.free_bytes=int64_t(recording.free_bytes);
                f.recordings_dir=o.recordings; f.recording_error=recording.error;
                f.trick_mode=kestrel_ui::trick_score::mode(); f.trick_best=motion::Tricks::get().best();
                controls.update(model,f,now);
                // DVR > Audio Record's value, and sky cmd 43 with the
                // recording that actually has an audio session: scan
                // first when turning on (the air unit starts sending
                // on the command), stop scanning after it when off.
                auto& audiorec=model.backend.controls["dvr_audio_record"]; audiorec={};
                audiorec.known=audiorec.enabled=true;
                audiorec.value=settings.get(dvr::setting::dvr_audio_record)?1:0;
                audiorec.choices={{0,"OFF"},{1,"ON"}};
                static bool audio_sent=false;
                const bool want=recorder.is_recording() && recorder.audio_session();
                if(want!=audio_sent) {
                    audio_sent=want;
                    if(want) link.set_audio_scan(true);
                    link.set_audio_send(want);
                    if(!want) link.set_audio_scan(false);
                    printf("audio: send %s (sky cmd 43)\n",want?"ON":"OFF");
                }
            }
            {
                // Armed only while its row stays selected: leaving it, the tab
                // or the menu takes the first press back. A format that ended
                // while we kept running (the helper leaves a receiver up when
                // nothing of its own is on the card), or failed before it
                // stopped us: said, the row usable again, the gallery listing
                // the new card.
                const bool dvr_tab=model.menu_open && model.side==0 && model.tab==4;
                bool on_row=false;
                if(dvr_tab && model.stage!=kestrel_ui::MenuStage::Pick) {
                    const auto rows=model.rows(now);
                    on_row=model.selected>=0 && model.selected<int(rows.size()) && rows[size_t(model.selected)].id=="format_card";
                }
                if(format_card.update(dvr_tab,on_row,now)) {
                    start_notice=format_card.result();
                    player.refresh();playback_checked=0;
                }
                format_card.control(model.backend,now);
                // USB Storage on or off, whatever ended it (ejected, unplugged,
                // failed: its panel says): the gallery lists the card again.
                if(usb_storage.update(dvr_tab,now)!=decltype(usb_storage)::Event::None) {
                    player.refresh();playback_checked=0;
                }
                usb_storage.control(model.backend);
            }
            // A recording stopped with no picture after it (the link gone):
            // its encoder closed all the same. So is one a camera mode has no
            // time for (camera_mode).
            decoded_rec->ended();
            // And opened ahead of the next, while nothing else needs the
            // codec's memory: the gallery (playback has its decoder), the
            // card given away or being formatted, Calibrate Screen.
            decoded_rec->allow_ahead(recorder.state().storage_ready && !playback.busy &&
                                     model.scene!=kestrel_ui::SceneMode::GalleryBrowse &&
                                     model.scene!=kestrel_ui::SceneMode::GalleryPlayback &&
                                     !usb_storage.active() && !format_card.formatting() &&
                                     cal.phase==display::AscentCalibration::Phase::Off);
            input.poll(controller, now);
            // The trial's question answered: Enter keeps the mode, Back goes
            // back to the kept one now (the session starts again in it).
            if(model.prompt_answered) {
                model.prompt_answered=false;
                using Phase=display::AscentCalibration::Phase;
                const auto key=model.prompt_answer;
                const bool enter=key==kestrel_ui::Key::Enter, back=key==kestrel_ui::Key::Back;
                if(cal.phase==Phase::Intro) {
                    if(enter && now-cal.since_us>=cal.kIntroGuardUs) {
                        printf("calibrate: started\n");
                        cal.start(mode,now);
                    } else if(back) {
                        cal.close();
                        if(cal.menu_was_open) controller.open_menu();
                    } else if(key==kestrel_ui::Key::Right) cal.toggle_retry();
                } else if(cal.phase==Phase::Run) {
                    // FOLLOW's step: answered once it has run a while.
                    if(enter || back) {if(!cal.in_follow() || cal.follow_on) cal.answer(enter,mode,settings,now);}
                    else cal.stop(mode,now);
                } else if(cal.phase==Phase::Result) {
                    if(enter || back) {cal.close(); if(cal.menu_was_open) controller.open_menu();}
                } else if(mode.pending && enter) {
                    mode.keep();
                    save_mode();
                    printf("menu: screen mode %s kept\n",mode.current.label().c_str());
                } else if(mode.pending && back) {
                    printf("menu: screen mode %s turned down\n",mode.current.label().c_str());
                    mode.revert(); model.quit=true;
                } else if(usb_storage.showing()) usb_storage.key(enter,back);
                if(mode.restart) model.quit=true;   // a calibration step in another mode
            }
            // A notice opens the menu with it - but not over the picture in
            // flight: armed, the last one waits, and shows once disarmed.
            auto notice = [&](const char* text) {
                printf("panel: %s\n", text);
                if (controller.armed(now)) { held_notice = text; return; }
                // Over the gallery it is said there: opening the menu would
                // leave a recording playing behind it with no way to stop it.
                const bool gallery = model.scene == kestrel_ui::SceneMode::GalleryBrowse ||
                                     model.scene == kestrel_ui::SceneMode::GalleryPlayback;
                if (!model.menu_open && !gallery) controller.open_menu();
                model.feedback = text;
                ++model.menu_version;
            };
            if (!held_notice.empty() && controller.arm_state(now) == 0) {
                const std::string text = std::move(held_notice);
                held_notice.clear();
                notice(text.c_str());
            }
            if (!start_notice.empty() && !controller.armed(now)) {
                const std::string text = std::move(start_notice);
                start_notice.clear();
                notice(text.c_str());
            }
            const std::string unsupported=video.rejected_us ?
                std::to_string(video.rejected_width)+"x"+std::to_string(video.rejected_height) : std::string();
            if(unsupported!=unsupported_video) {
                unsupported_video=unsupported;
                if(!unsupported.empty()) notice(("Video "+unsupported+" cannot be shown on this screen").c_str());
            }
            if(recording.error!=recording_error) {
                recording_error=recording.error;
                if(!recording_error.empty()) {notice(recording_error.c_str());beep(kestrel_ui::kBeepRecording,platform::PanelTone::Failure);
                    model.backend.media.recording_failure=recording_error;model.backend.media.recording_failure_us=kestrel_ui::monotonic_us();}
            }
            {
                // Both batteries, as every receiver sounds them (ui/battery_alarm.hpp).
                const auto alarm_now = kestrel_ui::monotonic_us();
                const int vrx_mv = model.backend.vrx.local_fresh(alarm_now) ? model.calibrated_voltage_mv() : 0;
                const int beep_level = battery_alarms.update(alarm_now, vrx_mv, model.battery_cells, model.battery == 1,
                                                             model.backend.flight, model.beeps);
                if (beep_level >= 2) beep(kestrel_ui::kBeepBatteries, platform::PanelTone::Critical);
                else if (beep_level == 1) beep(kestrel_ui::kBeepBatteries, platform::PanelTone::Warning);
            }
            for (const auto& event : panel->take()) {
                if (event.repeat && !model.key_repeat) continue;
                printf("panel: key=%s%s\n", bsp::ascent_panel::name(event.key), event.repeat ? " repeat" : "");
                if (event.key == platform::PanelKey::Rec) {
                    if(event.repeat)continue;
                    if(model.scene==kestrel_ui::SceneMode::GalleryBrowse) {
                        controller.key(kestrel_ui::Key::Record);beep(kestrel_ui::kBeepKeys);continue;
                    }
                    // Recording cannot start during playback.
                    if(model.scene==kestrel_ui::SceneMode::GalleryPlayback) continue;
                    // One beep as a recording starts, two as it ends.
                    try {const bool was=recorder.is_recording();model.feedback=controller.apply_receiver("record",0);
                         beep(kestrel_ui::kBeepRecording,was?platform::PanelTone::RecordStop:platform::PanelTone::RecordStart);}
                    catch(const std::exception& e) {notice(e.what());beep(kestrel_ui::kBeepRecording,platform::PanelTone::Failure);}
                } else if (event.key == platform::PanelKey::Screen) {
                    // Back held 8 s: 720p60 and 1080p60 in turn, for a screen
                    // that shows nothing (display/screen_rescue.hpp). A beep
                    // for 720p60, two for 1080p60, whatever ALERTS says: all
                    // there is to go by. Not in flight, nor where the panel is
                    // built in and takes one mode only.
                    const auto next = display::screen_rescue_mode(mode.current.height, mode.current.hz);
                    const char* no = controller.armed(kestrel_ui::monotonic_us()) ? "armed" :
                        built_in || !receiver.screen->can_drive(next) || !has_assets(next) ? "this display has one mode" :
                        cal.phase == display::AscentCalibration::Phase::Run ? "Calibrate Screen is running" :
                        format_card.formatting() ? "the card is being formatted" : nullptr;
                    if (no) {
                        printf("panel: Back held - screen mode left alone (%s)\n", no);
                        panel->beep(platform::PanelTone::Failure);
                    } else {
                        cal.close();   // its intro or its result
                        mode.rescue();
                        save_mode();
                        printf("panel: Back held - screen mode %s\n", mode.current.label().c_str());
                        panel->beep(next.height == 720 ? platform::PanelTone::RecordStart : platform::PanelTone::RecordStop);
                        usleep(kRescueBeepUs);   // the session takes the beeper with it
                        model.quit = true;
                    }
                    break;
                } else if (event.key == platform::PanelKey::Upgrade) {
                    notice("Button-triggered upgrade is not available yet");
                    beep(kestrel_ui::kBeepKeys, platform::PanelTone::Failure);
                } else if (event.key == platform::PanelKey::Link) {
                    // The over-video bind overlay (model.bind_state) shows the
                    // progress; the bind button must not open the menu.
                    if (o.radio && o.link.replay_path.empty() && bind_refused()) {
                        printf("panel: bind button refused - the quad is armed\n");
                        beep(kestrel_ui::kBeepPairing, platform::PanelTone::Failure);
                    } else if (o.radio && o.link.replay_path.empty()) {
                        radio_model.radio().bind();
                        printf("panel: bind button -> binding\n");
                        beep(kestrel_ui::kBeepKeys);
                    } else {
                        notice("Binding requires a running radio");
                        beep(kestrel_ui::kBeepPairing, platform::PanelTone::Failure);
                    }
                } else {
                    kestrel_ui::Key key;
                    if (kestrel_ui::parse_key(bsp::ascent_panel::name(event.key), key)) {
                        controller.key(key, event.repeat);
                        if (!event.repeat) beep(kestrel_ui::kBeepKeys);
                    }
                }
            }
            {
                // SYSTEM > RC Stick control (ui/stick_keys.hpp, the VRX Pro's too):
                // the radio's sticks, through the flight controller.
                using What = kestrel_ui::StickKeys::What;
                const bool ui_open = model.menu_open || !model.prompt.empty() ||
                                     model.scene == kestrel_ui::SceneMode::GalleryBrowse ||
                                     model.scene == kestrel_ui::SceneMode::GalleryPlayback;
                const auto act = stick_keys.update(flight_controller.sticks(), model.stick_menu, ui_open,
                                                   kestrel_ui::monotonic_us() / 1000);
                if (act.what == What::Press && (!act.repeat || model.key_repeat)) {
                    if (!act.repeat) printf("sticks: key %s\n", kestrel_ui::key_name(act.key));
                    controller.key(act.key, act.repeat);
                    if (!act.repeat) beep(kestrel_ui::kBeepKeys);
                } else if (act.what == What::ThrottleUp && model.menu_open) {
                    model.feedback = kestrel_ui::kStickThrottleHint;   // in the row's help, until the next key
                    ++model.menu_version;
                }
            }
            // The bind overlay draws from these; it replaces the menu notices
            // so binding never pops the menu over the video.
            status_led.set(platform::receiver_status(
                !recording.error.empty() || !unsupported_video.empty(),
                state.bind_state == gnd::BIND_RUNNING,
                model.backend.media.video_fresh(now), recording.recording));
            model.bind_state = state.bind_state;
            model.bind_secs_left = state.bind_secs_left;
            model.bind_peer = state.bind_peer;
            if (state.bind_state != previous_bind) {
                previous_bind = state.bind_state;
                ++model.menu_version;
                switch (state.bind_state) {
                case gnd::BIND_RUNNING: printf("panel: binding (press LINK again to cancel)\n"); break;
                case gnd::BIND_OK: printf("panel: binding succeeded\n"); break;
                case gnd::BIND_FAILED: printf("panel: binding failed\n"); break;
                case gnd::BIND_IDLE: printf("panel: binding ended\n"); break;
                default: break;
                }
                // ALERTS > Pairing Tones off: the pairing window plays nothing.
                panel->follow_bind(kestrel_ui::beep_on(model.beeps, kestrel_ui::kBeepPairing) ? state.bind_state
                                                                                         : gnd::BIND_IDLE);
            }
            const auto ui_now = kestrel_ui::monotonic_us();
            // No Signal > IDLE SCREEN: the picture gone a while brings it back;
            // LAST PICTURE leaves it on the screen.
            if (model.reveal.tick(ui_now, no_signal == base::kNoSignalIdle)) printf("[UI] no picture for a while - back to the idle screen\n");
            if (flight_replay) flight_replay->reapply(model.backend, ui_now);
            controller.tick(ui_now);
            // SYSTEM > Time Zone from the Companion (its Sync time, a flash:
            // region/zones.hpp): in force on this thread, which draws the
            // clock, and AUTO's channels follow the country.
            if (zones::take_location()) {
                zones::apply_pending_tz();
                radio_model.radio().region_changed();
            }
            // The meta track keeps one snapshot per 100 ms (CameraTrack::take_inbox):
            // built every 50 ms, not every UI frame (~80 named readings each,
            // 60 a second, most of them thrown away on the muxer's thread).
            if(!recorder.is_recording()) hud_recorded_us=0;
            else if(!hud_recorded_us || ui_now-hud_recorded_us>=50000) {
                hud_recorded_us=ui_now;
                try {recorder.set_telemetry(app::record_hud(controller,model,ui_now));}
                catch(const std::exception& e) {
                    recorder.set_telemetry(std::make_shared<media::TelemetrySample>());
                    fprintf(stderr,"telemetry snapshot: %s\n",e.what());
                }
            }
            model.backend.playback_hud.reset();model.backend.playback_osd_fresh=false;
            model.backend.playback_dx=model.backend.playback_dy=model.backend.playback_bank=0;
            model.backend.playback_warning=0;model.backend.playback_clock.clear();
            model.backend.playback_telemetry_error=playback.telemetry_error;
            model.backend.playback_overlay=playback.overlay;
            if(!playback.overlay && replay_layers) {replay_overlay.reset();replay_layers=false;replay_generation=~uint64_t(0);}
            if(playback.playing && !playback.seeking && video.stamp_us>=playback.started_us && video.pts_us>=playback.present_from_us) {
                model.backend.playback_position_us=video.pts_us;
                if(playback.overlay) {
                    // The overlay samples up to the picture on the screen.
                    uint64_t generation=0;replay_samples.clear();
                    player.take_overlay(video.pts_us,replay_samples,generation);
                    if(generation!=replay_generation){replay_overlay.reset();replay_generation=generation;}
                    for(auto& sample:replay_samples)replay_overlay.push(std::move(sample));
                    replay_layers=true;
                }
                if(auto sample=player.telemetry_at(video.pts_us)) {
                    try {
                        if(sample->hud!=playback_hud_bytes) {
                            playback_hud=std::make_shared<kestrel_ui::HudData>(kestrel_ui::hud_ipc::decode_data(sample->hud));
                            playback_hud_bytes=sample->hud;
                        }
                        model.backend.playback_hud=playback_hud;
                        model.backend.playback_grid=sample->grid;
                        model.backend.playback_osd_fresh=app::reading(*sample,"osd.fresh")!=0;
                        model.backend.playback_dx=std::clamp(app::reading(*sample,"motion.dx"),-1.0,1.0);
                        model.backend.playback_dy=std::clamp(app::reading(*sample,"motion.dy"),-1.0,1.0);
                        model.backend.playback_bank=std::clamp(app::reading(*sample,"motion.bank_rad"),-1.0,1.0);
                        model.backend.playback_warning=int(std::clamp(app::reading(*sample,"link.warning"),0.0,2.0));
                        const auto clock=sample->text.find("clock");if(clock!=sample->text.end())model.backend.playback_clock=clock->second;
                    }catch(const std::exception& e){model.backend.playback_telemetry_error=e.what();}
                }
            }
            overlay_recording.tick();
            const auto render_start = kestrel_ui::monotonic_us();
            view.update(ui_now);
            const auto updated = kestrel_ui::monotonic_us();
            model.hud_pid=hud.pid();model.hud_restarts=hud.restarts();
            const auto presented = display.presentations;
            lv_timer_handler();
            // LVGL pauses its refresh timer until something is invalidated.
            // Refreshing anyway is not free with two buffers: it would copy
            // the whole last frame into the other one, which the next frame
            // does for less (leaving out what it redraws). Nor when the timer
            // has just drawn this frame itself (a layout in that refresh
            // leaves it unpaused): a second one would copy into the buffer
            // the overlay copier may still be reading.
            if (display.presentations == presented &&
                !lv_timer_get_paused(lv_display_get_refr_timer(display.lv_display())))
                lv_refr_now(display.lv_display());
            const auto overlay_start = kestrel_ui::monotonic_us();
            if (display.presentations != drawn) {
                drawn = display.presentations;
                copier.submit(display.pixels().data(), display.take_damage());
            }
            // The Companion's screenshot (dvr/screenshot.hpp): the frame just
            // drawn, copied; the video under it comes from the decoder.
            if (shot::box().wanted()) shot::box().give_hud(display.pixels().data(), display.width(), display.height());
            // "screenshot" on the control socket: the frame just drawn, as the overlay shows it.
            if (model.screenshot_requested) {
                model.screenshot_requested = false;
                try { display.dump("/tmp/kestrel-shot.pam"); printf("screenshot: /tmp/kestrel-shot.pam\n"); }
                catch (const std::exception& e) { fprintf(stderr, "screenshot: %s\n", e.what()); }
            }
            const auto rendered = kestrel_ui::monotonic_us();
            // Keep an absolute phase: sleep/wakeup overhead must not lower
            // a 60 Hz target on every frame. Skip stale deadlines on overruns.
            const uint64_t frame_us = 1000000 / std::max(1, model.fps);
            frame_deadline=kestrel_ui::next_frame_deadline(frame_deadline,rendered,frame_us);
            usleep(frame_deadline-rendered);
            const auto ended = kestrel_ui::monotonic_us();
            // The FPS counter (ui/frame_rate.hpp): loops, one a refresh while
            // they keep up, and the slowest one's work, its sleep left out.
            if (!model.fps_counter) { frame_rate.reset(); model.backend.frame_rate.clear(); }
            else if (frame_rate.frame(ended, rendered - now)) model.backend.frame_rate = frame_rate.text();
            resources.set_enabled(model.fps_counter);
            if (resources.version() != resources_seen) {
                resources_seen = resources.version();
                model.backend.resources = resources.latest();
            }
            if (o.profile) {
                ++profile_loops;
                render_us += overlay_start - render_start;
                // A slow frame on its own line: what it drew and where it went.
                const auto parts = view.take_draw_us();
                for (size_t i = 0; i < parts.size(); ++i) profile_parts[i] += parts[i];
                if (overlay_start - render_start >= 30000)
                    printf("profile: slow frame render=%.1fms update=%.1fms drawn=%.0fkpx idle %.1f hud %.1f picker %.1f rest %.1fms "
                           "menu=%d stage=%d\n", (overlay_start - render_start) / 1000.0, (updated - render_start) / 1000.0,
                           (display.bytes_written - frame_bytes) / 4000.0, parts[0] / 1000.0, parts[1] / 1000.0,
                           parts[2] / 1000.0, parts[3] / 1000.0, model.menu_open, int(model.stage));
                frame_bytes = display.bytes_written;
                overlay_us += rendered - overlay_start;
                longest_loop_us = std::max(longest_loop_us, ended - now);
                longest_render_us = std::max(longest_render_us, overlay_start - render_start);
                longest_overlay_us = std::max(longest_overlay_us, rendered - overlay_start);
                if (ended - profile_start >= 5000000) {
                    const double seconds = double(ended - profile_start) / 1000000;
                    const auto presented = receiver.screen->presented();
                    const auto ui_flips=receiver.screen->overlay_presented();
                    // overlay: the UI thread's handover (a wait for the previous
                    // copy); copy: the copier's own time, on the other core.
                    const auto copied_us = copier.copy_us();
                    // drawn: the pixels LVGL drew, a UI frame on average.
                    const uint64_t frames = drawn - profile_drawn;
                    // parts: where the drawing went (the rest of render is LVGL's own).
                    const auto parts = profile_parts; profile_parts = {};
                    const double drawn_kpx = frames ? (display.bytes_written - profile_bytes) / 4.0 / 1000.0 / double(frames) : 0;
                    printf("profile: target=%d loops=%.2f/s UI=%.2f fps UI_scanout=%.2f/s HDMI_updates=%.2f/s "
                           "render=%.1fms overlay=%.1fms copy=%.1fms max_loop=%.1fms max_render=%.1fms max_overlay=%.1fms "
                           "drawn=%.0fkpx/frame parts=idle %.1f hud %.1f picker %.1f rest %.1fms\n",
                           model.fps, profile_loops / seconds, (drawn - profile_drawn) / seconds,
                           (ui_flips-profile_ui_flips)/seconds, (presented - profile_presented) / seconds,
                           render_us / (1000.0 * profile_loops), overlay_us / (1000.0 * profile_loops),
                           (copied_us - profile_copy_us) / (1000.0 * profile_loops),
                           longest_loop_us / 1000.0, longest_render_us / 1000.0, longest_overlay_us / 1000.0,
                           drawn_kpx, parts[0] / (1000.0 * profile_loops), parts[1] / (1000.0 * profile_loops),
                           parts[2] / (1000.0 * profile_loops), parts[3] / (1000.0 * profile_loops));
                    profile_copy_us = copied_us; profile_bytes = display.bytes_written;
                    profile_start = ended; profile_drawn = drawn; profile_presented = presented;profile_ui_flips=ui_flips;
                    profile_loops = render_us = overlay_us = longest_loop_us = 0;
                    longest_render_us = longest_overlay_us = 0;
                }
            }
        }
        if (!o.screenshot.empty())
            display.dump(o.screenshot);
        const bool source_failed = source_exited.load();
        player.stop();
        workers.finish();
        printf("ar9311: display presentations=%llu UI presentations=%llu\n",
               (unsigned long long)receiver.screen->presented(), (unsigned long long)display.presentations);
        if (receiver.screen->failed()) return display::SessionResult::DisplayFailed;
        return source_failed || worker_failed || receiver.decoder->failed() ? display::SessionResult::Failed
                                                                           : display::SessionResult::Stopped;
    } catch(const display::ScreenError& e) {
        fprintf(stderr,"screen session: %s\n",e.what()); return display::SessionResult::DisplayFailed;
    } catch(const std::exception& e) {
        fprintf(stderr,"receiver session: %s\n",e.what()); return display::SessionResult::Failed;
    }
}
} // namespace

int main(int argc, char **argv) {
#ifdef M_MMAP_THRESHOLD
    // Memory freed goes back to the system. By default glibc raises its mmap
    // threshold to the largest block freed, so after one full-screen image
    // (8.3 MB at 1080p) the next ones came from the heap and stayed there;
    // and each thread's arena kept its own. With 137 MB and no swap, what
    // stays held pushed the code out of the page cache: at 1080p with REC
    // on, the SteadyDigital had 5 MB left and re-read kestrel-gnd from
    // flash ~15 times a second (12-18).
    mallopt(M_MMAP_THRESHOLD, 256 * 1024);
    mallopt(M_ARENA_MAX, 2);
#endif
    try {
        setvbuf(stdout, nullptr, _IOLBF, 0);
        auto o = options(argc, argv);
        if (!o.command.empty()) {
            if (o.control.empty()) throw std::invalid_argument("--send-key requires --control");
            puts(kestrel_ui::send_control(o.control, o.command).c_str()); return 0;
        }
        setvbuf(stdout,nullptr,_IOLBF,0);
        if (!o.trace_dir.empty()) ltrace::start(o.trace_dir);
        signal(SIGINT, signal_handler); signal(SIGTERM, signal_handler); signal(SIGUSR1, signal_handler);
        // Debug's card log keeps up to 2 s in memory: onto the card on every
        // way out - main's returns (atexit) and a crash.
        std::atexit([] { sd_log::flush(); });
        signal(SIGSEGV, crash_handler); signal(SIGBUS, crash_handler); signal(SIGABRT, crash_handler);
        Settings settings;
        if (o.settings_file.empty() && !o.preferences.empty()) o.settings_file=o.preferences+".receiver";
        if (!o.settings_file.empty()) settings.load(o.settings_file);
        display::AscentMode selected = o.explicit_mode ?
            display::AscentMode{o.platform.display_height,o.platform.display_hz} :
            display::AscentMode{settings.get(display::setting::ascent_screen_height),settings.get(display::setting::ascent_screen_hz)};
        if(!selected.valid()) selected={};
        display::ModeTrial mode(selected);
        display::AscentCalibration cal;
        for(;;) {
            mode.restart=false;
            const auto result=run_session(o,settings,mode,cal);
            const int status=result==display::SessionResult::Stopped?0:1;
            if(interrupted)return status;
            // Calibrate Screen's mode could not be set: a no, and on.
            if(cal.phase==display::AscentCalibration::Phase::Run && result==display::SessionResult::DisplayFailed &&
               mode.current!=cal.back_to) {
                fprintf(stderr,"calibrate: %s could not be set\n",mode.current.label().c_str());
                cal.answer(false,mode,settings,kestrel_ui::monotonic_us());
                mode.restart=true;
                continue;
            }
            if(mode.recover(result))
                fprintf(stderr,"screen: recovering display at %s\n",mode.current.label().c_str());
            if(!mode.restart)return status;
        }
    } catch (const std::exception &e) {
        fprintf(stderr, "ascent: %s\n", e.what()); return 1;
    }
}
