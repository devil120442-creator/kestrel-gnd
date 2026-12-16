// DISPLAY > Calibrate Screen, run with the menu shut (display/calibration.hpp): each
// mode put on the screen in turn (Display::calibrate_show), and asked about
// in a panel in the middle of the screen - seeing it is seeing the mode. Enter: seen,
// Back: not, no answer in time: not (a black screen cannot be answered from);
// an arrow stops it, nothing saved. A beep marks each new step, for a
// screen gone black. Then Refresh Sync FOLLOW, live, where the display can
// hold it and pictures are coming. What it found is the screen's profile
// (display/screen_profile.hpp); Screen Mode Auto and Refresh Sync AUTO use it
// at once - no restart. docs/screen-calibration.md.
#include "hud/osd_detail.hpp"

#include <chrono>
#include <cstdarg>

#include "display/calibration.hpp"
#include "display/sync_verified.hpp"
#include "screen/calibration_panel.hpp"

namespace {
std::string text(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string text(const char* f, ...) {
    char b[256];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof(b), f, ap);
    va_end(ap);
    return b;
}
uint64_t steady_ms() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

int OSD::take_cal_tone() { return cal_tone_.exchange(-1); }

// Before it runs (under osd_mutex): what it does and the modes it will try,
// in the middle of the screen with the menu shut. Enter runs it
// (prompt_key). Where it cannot run, why, in the same place.
void OSD::open_cal_intro(const std::string& reason, uint64_t deadline_ms) {
    if (cal_run_ || cal_intro_) return;
    cal_result_ = {};
    cal_menu_was_open_ = menu_open || ui_.menu_open;
    // Shut in the model too: the row's Enter that got here copies the
    // model's menu back over ours after (ui_to_osd).
    menu_open = false;
    ui_.menu_open = false;
    render_requested = true;
    hud_wake_.poke();
    auto cannot = [&](const char* why) {
        cal_result_ = screen::cal_not_possible(why);
        cal_result_until_ms_ = steady_ms() + 30000;
        cal_summary_ = why;
        printf("menu: screen calibration - %s\n", why);
    };
    // A screen with no EDID ID: nothing would tell it from the next such
    // screen, so nothing found could be kept for it.
    if (screen_id_.empty()) return cannot("此螢幕未傳送 EDID ID，校準結果無法為它保存。");
    if (!dev || !dev->has_output()) return cannot("未連接螢幕。");
    const int fps = g_camera_fps.load(std::memory_order_relaxed);
    std::vector<display::CalMode> modes = dev->calibration_modes(fps);
    // FOLLOW where the display can hold a lock: to the pictures, or with none
    // coming to made-up ones (calibration_begin_step).
    const std::string follow = platform::caps().phase_lock ? dev->fastest_listed_key() : std::string();
    if (modes.empty() && follow.empty()) return cannot("此螢幕沒有可試的模式。");
    cal_plan_ = std::make_unique<display::CalibrationRun>(std::move(modes), follow);
    cal_camera_fps_ = fps;
    cal_size_ = text("%dx%d", dev->mode().w, dev->mode().h);
    cal_plan_->set_follow_fps(fps > 0 ? fps : 100);   // made-up pictures, with none coming: 100 fps
    cal_intro_ = true;
    cal_intro_reason_ = reason;
    cal_intro_deadline_ms_ = deadline_ms;
    cal_intro_ms_ = steady_ms();
    printf("menu: screen calibration - its intro, Enter starts it\n");
}

// The intro or the result gone: the menu back as it was before.
void OSD::close_cal_panel() {
    cal_intro_ = false;
    cal_intro_deadline_ms_ = 0;
    cal_plan_.reset();
    cal_result_ = {};
    if (cal_menu_was_open_) menu_open = true;
    cal_menu_was_open_ = false;
    render_requested = true;
}

// Under osd_mutex (the intro's Enter): the steps the intro listed.
void OSD::request_calibration() {
    cal_intro_ = false;
    cal_intro_deadline_ms_ = 0;
    if (!cal_plan_ || !dev || !dev->has_output() || cal_run_) return;
    printf("menu: screen calibration of %s (camera %d fps): %zu modes%s\n", screen_id_.c_str(), cal_camera_fps_,
           cal_plan_->count(), cal_plan_->follow_key().empty() ? "" : ", then FOLLOW");
    cal_run_ = std::move(cal_plan_);
    cal_sync_was_ = refresh_sync().mode;
    cal_summary_.clear();
    menu_open = false;
    dev->set_sync_mode(0);   // each mode on its own timing while asked about
    calibration_begin_step();
}

void OSD::calibration_begin_step() {
    if (cal_run_->stage() == display::CalibrationRun::Stage::Done) {
        end_calibration(true);
        return;
    }
    const std::string key = cal_run_->showing();
    dev->calibrate_show(key);
    if (cal_run_->stage() == display::CalibrationRun::Stage::Follow) {
        // The mode on its own timing first, held for kFollowSettleMs so the
        // screen locks onto it ("準備中..."): a screen coming back from a
        // mode it could not show, its frames already moving, never caught
        // one. FOLLOW goes on after (calibration_follow_on).
        cal_follow_on_ = false;
        dev->set_sync_mode(0);
        printf("calibrate: Refresh Sync FOLLOW in %s - its mode first\n", key.c_str());
    } else {
        printf("calibrate: %zu of %zu - %s\n", cal_run_->index() + 1, cal_run_->count(), cal_run_->mode().label.c_str());
    }
    cal_step_ms_ = steady_ms();
    cal_tone_ = kCalToneCue;
    render_requested = true;
}

void OSD::calibration_answer(bool yes, const char* how) {
    const bool follow = cal_run_->stage() == display::CalibrationRun::Stage::Follow;
    printf("calibrate: %s - %s\n", follow ? "FOLLOW" : cal_run_->mode().key.c_str(), how);
    if (follow) {
        dev->set_sync_mode(0);
        dev->simulate_pictures(0);
    }
    cal_tone_ = yes ? kCalToneCue : kCalToneNo;
    cal_run_->answer(yes);
    calibration_begin_step();
}

// FOLLOW on, once its mode has been held (calibration_tick): to the
// pictures, or with none coming (no air unit, or no link) to made-up ones at
// the camera's rate - or 100 fps, the one that moves a 120 Hz screen's
// frames most - a little faster than named, as cameras run.
void OSD::calibration_follow_on() {
    cal_follow_on_ = true;
    cal_follow_sim_ = reveal_.state() != VideoState::Live;
    if (cal_follow_sim_) {
        const int fps = cal_camera_fps_ > 0 ? cal_camera_fps_ : 100;
        dev->simulate_pictures(fps * 1000 + fps * 13 / 10);
    }
    dev->set_sync_mode(display::sync_verified::kFollow);
    printf("calibrate: Refresh Sync FOLLOW on%s\n", cal_follow_sim_ ? ", to made-up pictures" : "");
    cal_tone_ = kCalToneCue;
    render_requested = true;
}

// Under osd_mutex: every key while it runs is its. Enter: yes, Back: no,
// any other (an arrow, M): stop, nothing saved.
bool OSD::calibration_key(int key) {
    if (!cal_run_) return false;
    const bool follow = cal_run_->stage() == display::CalibrationRun::Stage::Follow;
    if (key == 13 || key == '\n') {
        // FOLLOW is watched a while before it can be said to have held.
        if (follow && steady_ms() - cal_step_ms_ < (uint64_t)display::CalibrationRun::kFollowSettleMs) return true;
        calibration_answer(true, follow ? "the picture stayed on" : "seen");
    } else if (key == kKeyBack || key == 27) {
        if (follow && steady_ms() - cal_step_ms_ < (uint64_t)display::CalibrationRun::kFollowSettleMs) return true;
        calibration_answer(false, follow ? "blinked or went black" : "not seen");
    } else {
        printf("calibrate: stopped - nothing saved\n");
        end_calibration(false);
    }
    render_requested = true;
    hud_wake_.poke();
    return true;
}

// frame_timers, under osd_mutex: the step's time running out, the countdown,
// and the intro and the result going by themselves.
void OSD::calibration_tick() {
    const uint64_t now = steady_ms();
    if (cal_intro_ && cal_intro_deadline_ms_ && now >= cal_intro_deadline_ms_) {
        printf("menu: screen calibration offer gone (no answer)\n");
        close_cal_panel();
    }
    if (!cal_result_.empty() && now >= cal_result_until_ms_) close_cal_panel();
    if (!cal_run_ && !cal_intro_) return;
    // The display could not set the step's mode: the screen still shows the
    // one before, so asking would get a yes for the wrong mode.
    if (cal_run_ && dev) {
        const std::string refused = dev->take_calibrate_refused();
        if (!refused.empty() && refused == cal_run_->showing()) {
            calibration_answer(false, "refused by the display");
            return;
        }
    }
    const uint64_t t = now - cal_step_ms_;
    if (cal_run_ && cal_run_->stage() == display::CalibrationRun::Stage::Follow && !cal_follow_on_ &&
        t >= (uint64_t)display::CalibrationRun::kFollowSettleMs)
        calibration_follow_on();
    if (cal_run_ && t >= (uint64_t)cal_run_->answer_ms()) {
        calibration_answer(false, "no answer");
        return;
    }
    const int left = cal_run_ ? (int)((cal_run_->answer_ms() - t) / 1000)
                              : (int)((cal_intro_deadline_ms_ > now ? cal_intro_deadline_ms_ - now : 0) / 1000);
    if (left != cal_left_said_) {
        cal_left_said_ = left;
        render_requested = true;
    }
}

// The panel while it runs.
kestrel_ui::Prompt OSD::calibration_prompt() {
    const uint64_t t = steady_ms() - cal_step_ms_;
    const int left = (int)((cal_run_->answer_ms() - std::min<uint64_t>(t, cal_run_->answer_ms()) + 999) / 1000);
    if (cal_run_->stage() == display::CalibrationRun::Stage::Follow)
        return screen::cal_follow(*cal_run_, cal_follow_on_, cal_follow_sim_ ? (cal_camera_fps_ > 0 ? cal_camera_fps_ : 100) : 0,
                                  t >= (uint64_t)display::CalibrationRun::kFollowSettleMs, left);
    return screen::cal_step(*cal_run_, left);
}

// Under osd_mutex. save: what it found becomes the screen's profile, Screen
// Mode Auto (or the fastest seen, where none is at the camera's rate) and
// Refresh Sync AUTO, all at once; else everything as it was. Either way a
// panel says so.
void OSD::end_calibration(bool save) {
    if (!cal_run_) return;
    if (dev) dev->simulate_pictures(0);
    if (save) {
        display::ScreenProfile p = profile();
        cal_run_->apply(p);
        p.save(settings_);
        const std::string pick = cal_run_->pick(cal_camera_fps_, cal_size_);
        if (pick.empty()) settings_.remove(display::setting::screen_mode(screen_id_));
        else settings_.set(display::setting::screen_mode(screen_id_), pick);
        settings_.set(display::setting::display_lock(screen_id_), display::sync_verified::kAuto);
        settings_.flush();
        const int run = display::sync_verified::effective(display::sync_verified::kAuto, p.sync);
        dev->calibrate_end(pick);
        dev->set_sync_mode(run);
        dev->refollow();
        const size_t seen = cal_run_->seen().size(), all = seen + cal_run_->not_seen().size();
        cal_summary_ = text("已校準：%zu / %zu 個模式有顯示。螢幕模式 %s，刷新同步 AUTO（%s）。", seen, all,
                            pick.empty() ? "Auto" : cal_run_->label(pick).c_str(), refresh_sync_label(run));
        cal_result_ = screen::cal_done(cal_run_.get(), seen, all,
                                       {"螢幕模式：" + (pick.empty() ? std::string("Auto") : cal_run_->label(pick)),
                                        text("刷新同步：AUTO，運行 %s", refresh_sync_label(run))});
        printf("calibrate: done - shown [%s], not [%s]; Screen Mode %s, Refresh Sync AUTO runs %s\n",
               display::ScreenProfile::join(cal_run_->seen()).c_str(),
               display::ScreenProfile::join(cal_run_->not_seen()).c_str(), pick.empty() ? "Auto" : pick.c_str(),
               refresh_sync_label(run));
        cal_tone_ = kCalToneDone;
    } else {
        const std::string kept = settings_.get(display::setting::screen_mode(screen_id_));
        dev->calibrate_end(profile().usable(kept) ? kept : std::string());
        dev->set_sync_mode(cal_sync_was_);
        dev->refollow();
        cal_summary_ = "校準已停止：未保存。";
        cal_result_ = screen::cal_stopped(cal_run_.get());
        cal_tone_ = kCalToneStop;
    }
    cal_result_until_ms_ = steady_ms() + 60000;
    cal_run_.reset();
    screen_modes_stale_ = true;
    render_requested = true;
}
