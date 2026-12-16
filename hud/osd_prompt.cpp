// The panel in the middle of the screen (ui/prompt.hpp): what asks, the keys
// it takes, and its drawing over everything. One at a time, in this order:
// Calibrate Screen running, its intro, its result, a screen mode on trial,
// Refresh Sync on trial. While one shows it has every key: Enter and Back
// answer it, the rest do nothing (calibration: stop it).
#include "hud/osd_detail.hpp"

#include <chrono>
#include <cstdarg>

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
}  // namespace

// Under osd_mutex, on the HUD's thread (screen_modes_ is made there).
kestrel_ui::Prompt OSD::prompt_now() {
    if (cal_run_) return calibration_prompt();
    if (cal_intro_) {
        int left = -1;
        if (cal_intro_deadline_ms_) {
            const uint64_t now = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            left = (int)((cal_intro_deadline_ms_ > now ? cal_intro_deadline_ms_ - now : 0) + 999) / 1000;
        }
        return screen::cal_intro(cal_plan_.get(), cal_intro_reason_, left);
    }
    if (!cal_result_.empty()) return cal_result_;
    if (screen_confirm_) {
        if (screen_modes_stale_) refill_screen_modes();
        const int i = screen_mode_saved();
        std::string what = screen_mode_label(i);
        if (!i && dev && dev->has_output())
            what = text("Auto: %dx%d @ %d Hz", dev->mode().w, dev->mode().h, dev->mode().hz);
        return {"保留此螢幕模式？", what, {"畫面不對時不用做任何事：會自行返回。"},
                {{"ENTER", "保留"}, {"BACK", "返回"}}, text("%d s", screen_confirm_left_s()), ""};
    }
    if (sync_confirm_)
        return {"保留此刷新同步？", refresh_sync_label(refresh_sync().mode),
                {text("畫面不對時不用做任何事：會自行返回 %s。",
                      refresh_sync_label(sync_confirm_prev_))},
                {{"ENTER", "保留"}, {"BACK", "返回"}}, text("%d s", sync_confirm_left_s()), ""};
    return {};
}

// Under osd_mutex: true if a panel took the key.
bool OSD::prompt_key(int key) {
    const bool enter = key == 13 || key == '\n', back = key == kKeyBack || key == 27;
    if (cal_intro_) {
        // Not on the Enter that opened it, held or bounced: read first.
        const uint64_t now = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (enter && now - cal_intro_ms_ >= kCalIntroGuardMs) request_calibration();
        else if (back) {
            printf("menu: screen calibration - not now\n");
            close_cal_panel();
        }
        return true;
    }
    if (!cal_result_.empty()) {
        if (enter || back) close_cal_panel();
        return true;
    }
    if (screen_confirm_) {
        if (enter) {
            screen_confirm_ = false;
            settings_.set(display::setting::screen_mode(screen_id_),
                screen_confirm_mode_ == "auto" ? std::string() : screen_confirm_mode_);
            printf("menu: screen mode %s kept for %s\n", screen_confirm_mode_.c_str(),
                   screen_id_.empty() ? "this screen" : screen_id_.c_str());
            menu_open = false;
        } else if (back) {
            // The previous mode at once, as when the time runs out (osd_frame.cpp).
            screen_confirm_ = false;
            printf("menu: screen mode %s turned down - restarting in the previous one\n",
                   screen_confirm_mode_.c_str());
            kestrel_request_restart();
        }
        return true;
    }
    if (sync_confirm_) {
        if (enter) {
            sync_confirm_ = false;
            settings_.set(display::setting::display_lock(screen_id_), refresh_sync().mode);
            printf("menu: refresh sync %s kept for %s\n", refresh_sync_label(refresh_sync().mode),
                   screen_id_.empty() ? "this screen" : screen_id_.c_str());
        } else if (back) {
            sync_confirm_ = false;
            printf("menu: refresh sync %s turned down - back to %s\n", refresh_sync_label(refresh_sync().mode),
                   refresh_sync_label(sync_confirm_prev_));
            if (dev) {
                dev->set_sync_mode(sync_confirm_prev_);
                dev->refollow();
            }
        }
        return true;
    }
    return false;
}

// Over everything, last in the frame.
void OSD::draw_prompt(int W, int H) {
    pthread_mutex_lock(&osd_mutex);
    const kestrel_ui::Prompt p = prompt_now();
    const bool calibrating = cal_run_ != nullptr;
    pthread_mutex_unlock(&osd_mutex);
    if (p.empty()) return;
    // A calibration step at a smaller size than the HUD is drawn at (720p
    // from 1080p): the HUD's plane has no scaler, so the screen shows its
    // top-left corner at that size - the panel goes in the middle of that.
    int SW = W, SH = H;
    if (calibrating && dev && dev->has_output()) {
        SW = std::min(W, dev->mode().w);
        SH = std::min(H, dev->mode().h);
    }
    int px = 0, py = 0, pw = SW, ph = SH;
    if (dev) dev->picture_rect(SW, SH, px, py, pw, ph);
    const float u = ph / 1080.0f * osd_vars.ui_scale;
    const float cx = px + pw * 0.5f, cy = py + ph * 0.5f;
    px_begin(W, H, cx, cy, 1.0f, 1.0f);
    auto measure = [&](const std::string& s, float size) { return px_text_w(s.c_str(), size); };
    for (const kestrel_ui::PromptOp& o : kestrel_ui::prompt_layout(p, cx, cy, u, pw * 0.92f, ph * 0.94f, hud_theme_current(), measure)) {
        if (o.text) px_text(o.s.c_str(), o.x, o.y, o.size, o.align, o.rgb, o.alpha);
        else px_fill(o.x, o.y, o.w, o.h, o.rgb, o.alpha);
    }
    px_flush();
    canvas_->set_fade(1.0f);
}
