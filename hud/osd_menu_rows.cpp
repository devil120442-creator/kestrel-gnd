// The menu's rows this receiver has of its own (its screen, its DVR, its
// trick score, its build, the air unit as it reads it), each as a control on
// the model every receiver shares (ui/): its value, its choices, its help,
// and what a change to it does. What each tab offers (the caps) and the
// HUD's preferences to and from what it draws are here too.
#include "hud/osd_detail.hpp"
#include "ui/receiver_rows.hpp"
#include "ui/menu_rows.hpp"
#include "ui/channel_controls.hpp"
#include "ui/bind_guard.hpp"
#include "hud/analog_rows.hpp"
#include "display/sync_verified.hpp"
#include "display/mode_key.h"
#include "display/screen_profile.hpp"
#include "display/screen_rescue.hpp"
#include "base/camera_lead.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstring>

// The RADIO tab's rows (ui/menu_rows.hpp), each with the item id every
// consumer switches on (.second), so the list's order is free to change.
// Radio Frame (12) and Steady Latency (15) are not listed: their settings
// (ar8030_frame_mode, ar8030_steady) still apply from the yaml, and their
// handlers stay. MCS, Bandwidth and LNA Mode were removed rather than left
// visible: the video MCS is the air unit's choice, BB_SET_BANDWIDTH is not
// how this firmware sets bandwidth, and LNA only trims our own front end.
// Auto Standby is the air unit's setting (sky command 0x23), offered while
// the link is up - not whether it is in standby now, which the canopy's
// STANDBY label shows.
kestrel_ui::RadioCaps OSD::radio_caps() const {
    kestrel_ui::RadioCaps caps;
    caps.analog = analog_offered();   // Receiver: HD or ANALOG
    caps.linked = osd_vars.radio_link.state == 2;
    caps.channel = rf_caps & 16;     // RF_CHAN, RF_HOP
    caps.power = rf_caps & 1;        // RF_TX_POWER
    // Max MCS and Link Profile listed on the stock firmware too, greyed with
    // its reason (Requires Open8030), as on every receiver.
    caps.max_mcs = caps.link_profile = true;
    caps.open8030 = link_->radio_fw == 1;
    caps.max_bw = true;
    caps.firmware_switch = true;
    return caps;
}

// DISPLAY > Screen Mode's choices: the modes the connector in use advertises,
// progressive only (interlaced ones do not composite here), each size and
// rate once, largest and fastest first. Read without probing the connector -
// a probe re-reads the EDID - and made at the first frame after a menu open
// (frame_take, under osd_mutex): made here, lazily, it was filled on the HUD's
// thread while drawing, unlocked, as the keys' thread cleared it.
const std::vector<OSD::ScreenModeOpt>& OSD::screen_modes() { return screen_modes_; }

namespace {
std::string text(const char* f, ...) __attribute__((format(printf, 1, 2)));
}  // namespace

std::string OSD::ScreenModeOpt::key() const {
    char k[40];
    kms_format_mode_key(k, sizeof(k), (unsigned)w, (unsigned)h, (unsigned)hz, fast ? 2 : unlisted ? 1 : 0, fast_base);
    return k;
}

void OSD::refill_screen_modes() {
    if (!dev || !dev->has_output()) return;      // no connector yet: asked again next frame
    screen_modes_stale_ = false;
    screen_modes_.clear();
    // Only what this screen was seen to show (sync_verified.hpp): a mode it
    // lists unless calibration saw it black, any other only once calibration
    // saw it - a screen with no EDID ID keeps no answers, so only its list.
    const display::ScreenProfile prof = profile();
    auto verified = [&](const ScreenModeOpt& o) { return prof.usable(o.key()); };
    for (const display::Mode& m : dev->modes()) {
        const ScreenModeOpt o{m.w, m.h, m.hz};
        if (!verified(o)) continue;
        if (std::none_of(screen_modes_.begin(), screen_modes_.end(), [&](const ScreenModeOpt& x) {
                return x.w == o.w && x.h == o.h && x.hz == o.hz; }))
            screen_modes_.push_back(o);
    }
    // And the standard timings it does not list, at its sizes: Caddx's stock
    // app drives them whatever the EDID says, and many screens show them
    // (1080p100 on glasses that list only 60 and 120). Listed once Calibrate
    // Screen saw them, and then picked on trial.
    for (const display::Mode& m : dev->unlisted_modes()) {
        const ScreenModeOpt o{m.w, m.h, m.hz, true, m.fast, m.scan_ms, m.fast_base};
        if (verified(o)) screen_modes_.push_back(o);
    }
    // Back held 8 s left it in one it does not list (display/screen_rescue.hpp):
    // shown as what it is, not as Auto.
    if (const std::string saved = settings_.get(display::setting::screen_mode(screen_id_));
        display::is_screen_rescue_key(saved)) {
        struct kms_mode_key k;
        kms_parse_mode_key(saved.c_str(), &k);
        if (std::none_of(screen_modes_.begin(), screen_modes_.end(), [&](const ScreenModeOpt& x) {
                return x.w == (int)k.w && x.h == (int)k.h && x.hz == (int)k.hz && !x.fast; }))
            screen_modes_.push_back({(int)k.w, (int)k.h, (int)k.hz, true});
    }
    std::sort(screen_modes_.begin(), screen_modes_.end(), [](const ScreenModeOpt& a, const ScreenModeOpt& b) {
        if (a.w * a.h != b.w * b.h) return a.w * a.h > b.w * b.h;
        if (a.hz != b.hz) return a.hz > b.hz;
        if (a.fast != b.fast) return a.fast < b.fast;   // each rate, then its FAST ones
        return a.scan_ms < b.scan_ms; });
}

// screen_mode as a menu index: 0 when unset (Auto). A mode the screen does not
// advertise - set by hand, or from another display - reads as the mode the
// display was actually given, which is what kestrel fell back to.
int OSD::screen_mode_saved() {
    const std::vector<ScreenModeOpt>& modes = screen_modes();
    const std::string s = screen_confirm_
        ? (screen_confirm_mode_ == "auto" ? std::string() : screen_confirm_mode_)
        : settings_.get(display::setting::screen_mode(screen_id_));
    struct kms_mode_key mk;
    if (!kms_parse_mode_key(s.c_str(), &mk)) return 0;
    const unsigned w = mk.w, h = mk.h, hz = mk.hz;
    // "@120F" FAST ("@100F120" from the listed 120), "@120!" the standard
    // timing - beside a listed "@120" where the screen's own 120 Hz is a
    // little off it.
    for (size_t i = 0; i < modes.size(); i++)
        if (modes[i].key() == s) return (int)i + 1;
    // Saved as unlisted where it is now listed (another screen, a new EDID): the listed one.
    for (size_t i = 0; i < modes.size(); i++)
        if (modes[i].w == (int)w && modes[i].h == (int)h && modes[i].hz == (int)hz && !modes[i].unlisted)
            return (int)i + 1;
    if (dev && dev->has_output())
        for (size_t i = 0; i < modes.size(); i++)
            if (modes[i].w == dev->mode().w && modes[i].h == dev->mode().h &&
                modes[i].hz == (int)dev->mode().hz)
                return (int)i + 1;
    return 0;
}

int OSD::screen_rescue() {
    const bool armed = kestrel_ui::bind_refused(msp_osd.get_telem(), kestrel_ui::monotonic_us(), false);
    pthread_mutex_lock(&osd_mutex);
    const char* no = armed ? "armed" : cal_run_ ? "Calibrate Screen is running"
                     : format_card_.formatting() ? "the card is being formatted"
                     : !dev || !dev->has_output() ? "no screen" : nullptr;
    if (no) {
        pthread_mutex_unlock(&osd_mutex);
        printf("panel: Back held - screen mode left alone (%s)\n", no);
        return 0;
    }
    const display::AscentMode next = display::screen_rescue_mode(dev->mode().h, dev->mode().hz);
    screen_confirm_ = false;   // a trial it is held in: this one instead
    settings_.remove(display::setting::screen_mode_try);
    settings_.set(display::setting::screen_mode(screen_id_), display::screen_rescue_key(next));
    pthread_mutex_unlock(&osd_mutex);
    settings_.flush();
    printf("panel: Back held - screen mode %s for %s\n", next.label().c_str(),
           screen_id_.empty() ? "this screen" : screen_id_.c_str());
    return next.height;
}

void OSD::begin_screen_mode_confirm(const std::string& mode) {
    pthread_mutex_lock(&osd_mutex);
    screen_confirm_ = true;
    screen_confirm_mode_ = mode;
    // Long enough to find the button once the picture is back; short enough
    // that a black screen is not a long wait.
    screen_confirm_deadline_ms_ = (uint64_t)(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count()) + 15000;
    // It asks in a panel (hud/osd_prompt.cpp), the menu shut.
    render_requested = true;
    hud_wake_.poke();
    pthread_mutex_unlock(&osd_mutex);
}

int OSD::sync_confirm_left_s() {
    const uint64_t now = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    return now >= sync_confirm_deadline_ms_ ? 0 : (int)((sync_confirm_deadline_ms_ - now + 999) / 1000);
}

int OSD::screen_confirm_left_s() {
    const uint64_t now = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    return now >= screen_confirm_deadline_ms_ ? 0 : (int)((screen_confirm_deadline_ms_ - now + 999) / 1000);
}

std::string OSD::screen_mode_label(int idx) {
    const std::vector<ScreenModeOpt>& modes = screen_modes();
    if (idx <= 0 || idx > (int)modes.size()) return "Auto";
    char b[32];
    // Not listed (*, the help says so): how long the picture takes to draw, "(3.9 ms)".
    char scan[16] = "";
    if (modes[idx - 1].unlisted && modes[idx - 1].scan_ms > 0) snprintf(scan, sizeof(scan), " (%.1f ms)", modes[idx - 1].scan_ms);
    snprintf(b, sizeof(b), "%dx%d @ %d Hz%s%s", modes[idx - 1].w, modes[idx - 1].h, modes[idx - 1].hz, scan,
             modes[idx - 1].unlisted ? "*" : "");
    return b;
}

// The HUD tab (ui/menu_rows.hpp): what this VRX Pro's offers, its defaults,
// and the HUD's preferences to and from what it draws.
kestrel_ui::HudCaps OSD::hud_caps() const {
    kestrel_ui::HudCaps caps;
    caps.styles = kestrel_ui::canopy_arena_styles();
    caps.link_edge_warning = true;
    // ALERTS > GROUND UNIT > Battery, Battery Type and Cells, Voltage Offset: its
    // own supply warning, its reading handed in as every receiver's is
    // (ui_update). Resources: the HUD's frames (hud/osd.cpp run()).
    caps.receiver_battery = true;
    caps.fps_counter = true;
    // Debug: the logs on the card too (ui_save above starts and stops them).
    caps.card_logs = true;
    // ANALOG: its own HUD Style and the clock (ui/menu_rows.hpp).
    caps.analog = analog_on();
    return caps;
}

// The analog receiver's tabs (ui/menu_rows.hpp analog_rows): while it is on,
// its Antenna where its radio image can hold one, Diversity where it can
// switch per line, and Hue but on a PAL picture.
kestrel_ui::AnalogCaps OSD::analog_caps() const {
    kestrel_ui::AnalogCaps caps;
    caps.on = analog_on();
    caps.hold_antenna = analog_.can_hold_antenna;
    caps.diversity = analog_.can_diversity;
    caps.fusion = analog_.can_fusion;
    caps.hue = !(analog_.pal && analog_.locked);
    return caps;
}

kestrel_ui::UiPreferences OSD::hud_defaults() {
    kestrel_ui::UiPreferences p;
    p.hud = kHudCanopy; p.bf_osd = true; p.per_cell = true;
    p.clock = 2;      // IDLE ONLY 24H
    p.dynamic = 2;    // MEDIUM
    p.debug = false; p.link_edge_warning = true;
    return p;
}

void OSD::prefs_take(const kestrel_ui::UiPreferences& p) {
    kestrel_ui::UiPreferences n = p;
    if (n.hud < 0 || n.hud >= kHudStyleCount) n.hud = kHudCanopy;
    if (n.theme < 0 || n.theme >= hud_theme_count()) n.theme = 0;
    prefs_ = n;
    hud_theme_set(prefs_.theme);
}

// The VIDEO tab's rows (ui/menu_rows.hpp): each where both ends can have it,
// Scene not where the air unit does not apply it (the P1 Air).
kestrel_ui::VideoCaps OSD::video_caps() const {
    const uint32_t feat = air_feat_.load();
    kestrel_ui::VideoCaps caps;
    caps.strips = feat & kAirStripsFeat;
    caps.max_exposure = feat & kAirMaxExpFeat;
    caps.anti_flicker = feat & kAirAntiFlickerFeat;
    caps.scene = cam_row_ok(2);
    caps.aspect = feat & air::kFeat4x3;
    caps.field_of_view = ui_.backend.controls.count("Field of View");   // receiver_controls lists it
    return caps;
}

kestrel_ui::DisplayCaps OSD::disp_caps() const {
    kestrel_ui::DisplayCaps caps;
    caps.no_signal = true;
    caps.refresh_sync = platform::caps().phase_lock;
    caps.sync_margin = refresh_sync().mode != 0;
    caps.calibrate_screen = true;   // with it OFF the margin does nothing
    return caps;
}

kestrel_ui::DvrCaps OSD::dvr_caps() const {
    kestrel_ui::DvrCaps caps;
    // A reading where the screen cannot be recorded: FPV is all there is.
    caps.screen_source = platform::caps().screen_enc;
    // REC starts and stops; the gallery has its own side of the menu.
    // When Signal Lost: where the analog receiver is (its screen recordings).
    caps.on_loss = analog_offered();
    return caps;
}

// The room left where recordings are written: statvfs, held for a couple of
// seconds (the menu asks four times a second; free space moves slower).
static int64_t dvr_free_bytes(const char* dir) {
    static int64_t bytes = -1;
    static uint64_t last_us = 0;
    const uint64_t now = get_time_us();
    if (last_us == 0 || now - last_us > 2000000) {
        last_us = now;
        struct statvfs st;
        bytes = statvfs(dir, &st) == 0 ? int64_t(st.f_bavail) * int64_t(st.f_frsize) : -1;   // -1: not mounted
    }
    return bytes;
}

// The sections each blade holds, as menu_tab numbers, in the order its tabs
// are listed. VIDEO is the air unit's camera and needs a link to reach.
std::vector<int> OSD::ui_side_tabs(int side) const {
    if (side == 0) return { 2, 3, kTabDvr, 8, kTabSystem };   // ALERTS before SYSTEM (Model::side_tabs)
    std::vector<int> v;
    if (osd_vars.radio_link.state == 2) v.push_back(0);
    v.push_back(1);
    v.push_back(+kTabAirSerial);   // by value: a static const int has no definition to bind to
    v.push_back(+kTabAirInfo);
    return v;
}

// Where a folded blade is, in pixels from the top left: its side of the
// picture, from the canopy's top rail (canopy_top_y_, frustum units) down.
void OSD::ui_blade_rect(int side, int W, int H, float fh, float& x, float& y, float& w, float& h) {
    int px, py, pw, ph;
    dev->picture_rect(W, H, px, py, pw, ph);
    const float top = py + (fh - canopy_top_y_) / (2.0f * fh) * ph;
    w = 0.31f * pw;
    x = side == 0 ? (float)px : px + pw - w;
    y = top;
    h = py + ph - top;
}

namespace {
using Choices = std::vector<kestrel_ui::ReceiverChoice>;
std::string text(const char* f, ...) {
    char b[256];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof(b), f, ap);
    va_end(ap);
    return b;
}
}  // namespace

// What DISPLAY > Refresh Sync's row is made from (screen/refresh_sync_menu.hpp,
// the same on the AR9311s): this screen's modes at its size now, its
// calibration, the air unit, and what the display lock runs.
screen::SyncFacts OSD::sync_facts() {
    screen::SyncFacts f;
    const display::ScreenProfile prof = profile();
    f.bits = prof.sync;
    f.calibrated = prof.calibrated();
    f.lead_capable = g_camera_lead_mfps.load(std::memory_order_relaxed) != 0;
    f.camera_fps = (float)g_camera_fps.load(std::memory_order_relaxed);
    f.now = refresh_sync();
    const int h = dev && dev->has_output() ? dev->mode().h : 0;
    const std::vector<ScreenModeOpt>& modes = screen_modes();
    for (size_t i = 0; i < modes.size(); i++) {
        const ScreenModeOpt& o = modes[i];
        if (o.h != h) continue;
        f.modes.push_back({screen_mode_label((int)i + 1), o.hz, !o.unlisted, prof.native(o.key()), o.fast});
    }
    const int saved = screen_id_.empty() ? f.now.mode
                      : display::sync_verified::menu_value(settings_.get(display::setting::display_lock(screen_id_)));
    f.shown = sync_confirm_ ? f.now.mode : saved;
    return f;
}

bool OSD::ui_row_selected(const char* id) {
    if (!ui_.menu_open || ui_.stage != kestrel_ui::MenuStage::Browse) return false;
    const std::vector<kestrel_ui::MenuRow> rows = ui_.rows(kestrel_ui::monotonic_us());
    return ui_.selected >= 0 && ui_.selected < (int)rows.size() && rows[ui_.selected].id == id;
}

display::ScreenProfile OSD::profile() { return display::ScreenProfile::load(settings_, screen_id_); }
bool OSD::cal_offered(int fps) { return profile().was_offered(fps); }
void OSD::cal_mark_offered(int fps) {
    display::ScreenProfile p = profile();
    p.offered |= display::ScreenProfile::offered_bit(fps);
    p.save(settings_);
}

// The offer to calibrate, made by itself (frame_timers, under osd_mutex): a
// screen with an EDID ID never calibrated (ScreenProfile::calibrated), the
// pictures coming for 5 s - required, whatever its listed modes: calibration
// is what finds the refresh LEAD needs (docs/screen-calibration.md). Its
// intro in the middle of the screen: Enter runs it, Back or kCalOfferMs
// leave everything as it was - offered again at the next run, until it is
// done. Once a run. Not armed, not over the open menu or the gallery.
void OSD::startup_cal_offer(int arm) {
    const uint64_t now = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const int fps = g_camera_fps.load(std::memory_order_relaxed);
    const bool live = reveal_.state() == VideoState::Live;
    if (!live || fps <= 0) {
        cal_offer_video_ms_ = 0;
        return;
    }
    if (!cal_offer_video_ms_) cal_offer_video_ms_ = now;
    if (cal_offer_fps_checked_ || now < cal_offer_video_ms_ + 5000) return;
    if (arm == 1 || menu_open || gallery_.active() || screen_confirm_ || sync_confirm_ || cal_intro_ || cal_run_ ||
        !cal_result_.empty())
        return;
    cal_offer_fps_checked_ = fps;   // once a run
    if (screen_id_.empty()) return;
    if (profile().calibrated()) return;
    cal_mark_offered(fps);
    printf("menu: new screen %s - calibration offered\n", screen_id_.c_str());
    open_cal_intro("New screen", now + kCalOfferMs);
}

void OSD::ui_own_controls(kestrel_ui::BackendState& b) {
    using kestrel_ui::ReceiverControl;
    auto reading = [&](const char* id, std::string value, std::string help = "") -> ReceiverControl& {
        ReceiverControl& c = b.controls[id];
        c = {};
        c.known = c.enabled = true;
        c.text = std::move(value);
        c.help = std::move(help);
        return c;
    };
    auto setting = [&](const char* id, int value, Choices choices, bool live) -> ReceiverControl& {
        ReceiverControl& c = b.controls[id];
        c = {};
        c.known = c.enabled = true;
        c.value = value;
        c.live = live;
        c.choices = std::move(choices);
        for (const auto& x : c.choices) if (x.value == value) c.text = x.label;
        return c;
    };
    auto action = [&](const char* id, std::string hint, std::string status) -> ReceiverControl& {
        ReceiverControl& c = b.controls[id];
        c = {};
        c.known = c.enabled = c.action = true;
        c.hint = std::move(hint);
        c.reason = std::move(status);
        return c;
    };
    const bool linked = osd_vars.radio_link.state == 2;

    // RADIO: Receiver (HD or ANALOG, where the analog receiver is), Channel
    // (where the link is; OK opens the channel page), Channel Hop, the VRX's
    // own radio firmware. While ANALOG the air unit's tabs are the analog
    // receiver's (hud/analog_rows): its settings, its readings, its Channel.
    if (parts_.analog) {
        hud::analog_controls(b, analog_);
        ReceiverControl& rx = b.controls["analog_rx"];
        if (analog_.mode == gnd::ANALOG_ENTERING || analog_.mode == gnd::ANALOG_LEAVING) {
            rx.text = "SWITCHING";
            rx.enabled = false;
        } else if (!analog_result_.empty()) rx.warning = analog_result_;
        else if (analog_.error[0]) rx.warning = analog_.error;
        if (analog_on()) {
            ReceiverControl& reset = action("analog_reset", "ENTER: RESET", "");
            if (an_reset_us_ && get_time_us() - an_reset_us_ < 3000000) reset.text = "RESET";
            // Save / Load Preset: what was done, a moment; Load on a preset
            // that holds none says so.
            const int preset = analog_.opt[gnd::kOptPreset];
            const bool saved = analog_.presets_saved & (1u << (preset - 1));
            ReceiverControl& psave = action("analog_preset_save", "ENTER: SAVE", "");
            ReceiverControl& pload = action("analog_preset_load", "ENTER: LOAD", "");
            if (!saved) pload.text = "EMPTY";
            if (an_preset_us_ && get_time_us() - an_preset_us_ < 3000000) {
                if (an_preset_done_ == 1) psave.text = "SAVED";
                else if (an_preset_done_ == 2) pload.text = "LOADED";
            }
            ReceiverControl& diag = action("analog_diag", "ENTER: CAPTURE", "");
            if (analog_.diag == 1) { diag.text = "CAPTURING"; diag.enabled = false; }
            else if (analog_.diag == 2) diag.text = std::string("SAVED ") + analog_.diag_file;
            else if (analog_.diag == 3) diag.text = analog_.diag_file;
            // SYSTEM > ANALOG RECEIVER > Version: the engine, by its name.
            ReceiverControl& ver = b.controls["analog_version"];
            ver = {};
            ver.known = ver.enabled = true;
            ver.text = std::string(gnd::kAnalogEngineName) + " " + gnd::kAnalogEngineVersion;
            // HUD Style in ANALOG, its own (HD's is the UI's preferences').
            setting("analog_hud", analog_hud, {{kAnalogHudOff, "OFF"}, {kAnalogHudCanopy, "CANOPY"}, {kAnalogHudWings, "WINGS"}}, true);
        }
    }
    {
        // The page's state as every receiver's (ui/channel_controls.hpp): the
        // scan with each channel's 30 s peak, judged by the region's rules.
        const gnd::ScanSample& cs = osd_vars.chan_scan;
        const uint64_t now_ms = kestrel_ui::monotonic_us() / 1000;
        const bool fresh = cs.last_update_ms && now_ms >= cs.last_update_ms && now_ms - cs.last_update_ms < 6000;
        kestrel_ui::fill_channels(b.channels, cs, scan_peak_dbm, fresh,
                                  kestrel_ui::channel_link_mhz(cs, osd_vars.radio_link.tx_freq),
                                  link_view().chan_hop, chan_bw_mhz());
        ReceiverControl& channel = action("channel", "ENTER: OPEN", "");
        channel.text = kestrel_ui::channel_row_text(b.channels.current_mhz, b.channels.mode);
        // Opened only with the link up and a fresh scan, as on every receiver.
        kestrel_ui::channel_row_state(channel, true, linked, fresh, rf_caps & 16);
        kestrel_ui::channel_hop_control(b, linked, "Connect an air unit.");
    }
    {
        Choices fw;
        for (int i = 0; i < kArFwCount; i++) fw.push_back({i, kArFwLabels[i]});
        setting("radio_firmware", link_->radio_fw, fw, false);
    }

    // HUD: Trick Score and Trick Library, as every receiver makes them.
    kestrel_ui::trick_score::controls(b);

    // DISPLAY: the screen's.
    setting("bg_video", bg_video_enabled ? 1 : 0, {{0, "OFF"}, {1, "ON"}}, false);
    {
        Choices sizes;
        for (int v = 60; v <= 100; v += 5) sizes.push_back({v, text("%d%%", v)});
        setting("picture_size", std::min(100, std::max(60, dev ? dev->picture_scale() / 5 * 5 : 100)), sizes, true);
    }
    kestrel_ui::no_signal_control(b, no_signal_.load(), analog_offered());   // SNOW where the analog receiver is
    {
        const std::vector<ScreenModeOpt>& modes = screen_modes();
        std::string help = kestrel_ui::kScreenModeHelp;
        // The camera's rate on no listed mode, but on an unlisted one: say so -
        // the smooth way on screens that take no Refresh Sync (with LEAD on it).
        const int fps = g_camera_fps.load(std::memory_order_relaxed);
        if (dev && dev->has_output() && fps > 0 && !display::in_step(dev->mode().hz, fps)) {
            bool listed = false;
            for (const ScreenModeOpt& o : modes)
                if (!o.unlisted && o.hz == fps && o.h == dev->mode().h) listed = true;
            for (const ScreenModeOpt& o : modes)
                if (!listed && o.unlisted && !o.fast && o.hz == fps && o.h == dev->mode().h) {
                    help += text(" The camera runs %d fps: %dx%d @ %d Hz* may show it smoothly.", fps, o.w, o.h, o.hz);
                    break;
                }
        }
        if (modes.empty()) reading("screen_mode", "--", help);
        else {
            Choices c{{0, "Auto"}};
            for (size_t i = 0; i < modes.size(); i++) c.push_back({(int)i + 1, screen_mode_label((int)i + 1)});
            ReceiverControl& sm = setting("screen_mode", screen_mode_saved(), c, false);
            sm.help = help;
            // A timing the screen does not list says so while it is picked.
            sm.choice_help.assign(c.size(), "");
            for (size_t i = 0; i < modes.size(); i++)
                if (modes[i].fast)
                    sm.choice_help[i + 1] = "*FAST: drawn in that many ms at a faster listed mode's speed. OK tries it.";
                else if (modes[i].unlisted)
                    sm.choice_help[i + 1] = "*: a standard timing this screen does not list. OK tries it.";
        }
    }
    {
        const display::RefreshSync rs = refresh_sync();
        // Applied on OK, not as it is stepped: from OFF to LEAD would put the
        // screen through NUDGE and FOLLOW on the way, and a screen that blanks
        // on a frame-length change (XR glasses, the AW3225QF) went dark while
        // the pilot was still stepping. Only what this screen was seen to take
        // (screen/refresh_sync_menu.hpp).
        const screen::SyncRow row = screen::sync_row(sync_facts());
        setting("refresh_sync", row.value, row.choices, false).choice_help = row.helps;
        Choices margins;
        for (int ms = 0; ms <= 4; ms++) margins.push_back({ms, text("%d MS", ms)});
        setting("sync_margin", rs.margin_us / 1000, margins, true).help =
            "Refresh Sync's refresh this much later. Fewer pictures miss their refresh (a hitch each), "
            "for that much latency: 2 MS, about a third fewer.";
    }
    {
        Choices modes;
        for (int m = 0; m < kFrameModeCount; m++) modes.push_back({m, frame_mode_label(m)});
        ReceiverControl& fm = setting("frame_mode", g_frame_mode.load(), modes, true);
        // Lowest latency first; what each one costs.
        fm.choice_help.resize(kFrameModeCount);
        for (int m = 0; m < kFrameModeCount; m++)
            fm.choice_help[m] = m == kFrameSplit
                ? "Lowest latency: the top of the picture goes up before the bottom.\n"
                  "May tear in the middle on fast motion. No gain on a screen that buffers frames."
                : m == kFrameWholeDecode
                ? "Highest latency, the most conservative: the decoder only gets\nwhole pictures."
                : "Low latency, whole pictures: slices are decoded as they land, and\n"
                  "only whole pictures go up. No tearing. The default.";
    }

    // DVR: what is recorded, where, the room left, and Format, as every
    // receiver makes them.
    kestrel_ui::dvr_source_control(b, dvr_caps().screen_source && !analog_on(), dvr_screen);
    if (analog_on()) {
        // An analog picture has no FPV stream to keep: REC records the screen
        // (analog_dvr), DVR > Source's own setting back in HD.
        ReceiverControl& src = b.controls["dvr_source"];
        src.text = "SCREEN";
        src.help = "Records the screen - the analog picture and the HUD, as you see them. The only source while the "
                   "receiver is ANALOG: there is no FPV stream.";
    }
    if (analog_offered())
        setting("dvr_on_loss", dvr_on_loss_, {{0, "KEEP"}, {1, "PAUSE"}}, true);
    kestrel_ui::dvr_storage_controls(b, dvr_dir_, dvr_free_bytes(dvr_dir_.c_str()));
    {
        const bool dvr_tab = ui_.menu_open && ui_.side == 0 && ui_.tab == kTabDvr;
        format_card_.update(dvr_tab, dvr_tab && ui_selected_id() == "format_card", kestrel_ui::monotonic_us());
        format_card_.control(b, kestrel_ui::monotonic_us());
        usb_storage_.control(b);
    }

    // SYSTEM: the build, and the WiFi AP (its name, password and channel the help).
    reading("build", KESTREL_GND_BUILD_TIME);
    // The version and the source it was built from, as on the AR9311s.
    reading("version", std::string(KESTREL_GND_VERSION) + " (" + KESTREL_GND_GIT_HASH + ")");
    reading("decoder", decoder_name);
    if (platform::caps().wifi_ap) {
        ReceiverControl& w = setting("wifi", wifi_ap_on() ? 1 : 0, {{0, "OFF"}, {1, "ON"}}, false);
        w.help = wifi_ap_describe();
        w.warning = "Warning: Before enabling, plug an external antenna to the wifi uFL connector.";
    } else reading("wifi", "N/A");
    {
        ReceiverControl& cal = action("calibrate_screen", "ENTER: START", "");
        cal.text = profile().calibrated() ? "DONE" : "NOT DONE";   // as the AR9311s' (app/ascent_controls.cpp)
        if (!cal_summary_.empty())
            cal.warning = cal_summary_;
        else if (screen_id_.empty())
            cal.warning = kestrel_ui::kNoScreenIdWarning;
    }

    // SERIAL: counted here from the telemetry stream the air unit relays,
    // rated while its tab is open (serial_rate_, serial_bps_).
    {
        const MspOsd::MspCounts g = msp_osd.msp_counts();
        // Fresh: MSP coming in now. The last frame's own time (the same
        // monotonic clock), not the time of this fill: stamped "now" here it
        // was often later than the now the row is read with, which read as
        // not fresh, so Receiving flickered between MSP and NOTHING.
        b.serial.stamp_us = g.active ? g.last_us : 0;
        b.serial.frames = g.frames;
        b.serial.frame_rate = serial_rate_;
        b.serial.byte_rate = serial_bps_;
    }
}

// A change to one of this receiver's own rows (false: not one of them).
bool OSD::ui_own_apply(const std::string& id, int value) {
    // The analog receiver's rows (hud/analog_rows), and those of the OSD's own.
    if (id == "analog_rx") { analog_switch(value != 0); return true; }
    if (id == "analog_channel") { achan_open(); return true; }
    if (id == "analog_reset") {
        if (parts_.analog) parts_.analog->picture_reset();
        an_reset_us_ = get_time_us();
        return true;
    }
    if (id == "analog_preset_save" || id == "analog_preset_load") {
        if (!parts_.analog) return true;
        const int n = analog_.opt[gnd::kOptPreset];
        if (id == "analog_preset_save") { parts_.analog->preset_save(n); an_preset_done_ = 1; }
        else an_preset_done_ = parts_.analog->preset_load(n) ? 2 : 0;
        an_preset_us_ = get_time_us();
        return true;
    }
    if (id == "analog_diag") { if (parts_.analog) parts_.analog->diag_capture(); return true; }
    if (id == "analog_hud") {
        analog_hud = std::clamp(value, 0, kAnalogHudCount - 1);
        settings_.set(hud::setting::hud_analog, analog_hud);
        return true;
    }
    if (id == "dvr_on_loss") {
        dvr_on_loss_ = value != 0;
        settings_.set(dvr::setting::dvr_on_loss, dvr_on_loss_);
        return true;
    }
    if (parts_.analog && hud::analog_apply(id, value, *parts_.analog)) return true;
    if (id == "channel" || id == "channel_hop") {
        // OK on the channel page (Controller::key: AUTO or a channel, not
        // what is in force already), or RADIO > Channel Hop. AUTO or AUTO HOP
        // is saved and its pick made now; from a picked channel the ground
        // searches again. A channel picked: both ends move (Ar8030Link::set_rf_channel),
        // FIXED and saved - after a start or a lost link the ground searches,
        // then moves the link back there (Ar8030Link::chan_fixed_mhz).
        // Channel Hop OFF on a picked channel: already off, the channel kept.
        if (id == "channel_hop" && !value && !osd_vars.chan_scan.auto_mode) return true;
        if (id == "channel_hop" || value <= 0) {
            const bool hop = id == "channel_hop" && value != 0;
            printf("channel page: %s\n", hop ? "AUTO HOP" : "AUTO");
            asked_.hop = parts_.radio.set_channel_auto(hop);
            if (!osd_vars.chan_scan.auto_mode) parts_.radio.search_channels();
        } else {
            printf("channel page: moving the link to %d MHz\n", value);
            const Ticket t = parts_.radio.set_channel(value);   // Channel Hop off with it
            if (t.seq) asked_.hop = t;
        }
        return true;
    }
    if (id == "radio_firmware") { asked_.fw = parts_.radio.set_firmware(value); return true; }
    if (id == "trick_mode") { kestrel_ui::trick_score::apply(settings_, value); return true; }
    if (id == "bg_video") {
        // Switching it starts or stops a player: after the lock is let go.
        bg_video_enabled = value != 0;
        settings_.set(hud::setting::bg_video_enabled, bg_video_enabled);
        // Only in idle (BACKGROUND): once FPV has come the frozen last frame stays.
        ui_player_start_ = bg_video_enabled && (reveal_.state() == VideoState::Background);
        ui_player_stop_ = !bg_video_enabled;
        return true;
    }
    if (id == "picture_size") {
        // Video and HUD shrink together, black all round: for optics that clip the frame.
        if (dev) dev->set_picture_scale(value);
        settings_.set(hud::setting::picture_scale, value);
        return true;
    }
    if (id == "no_signal") {
        no_signal_ = value;
        settings_.set(base::setting::no_signal, value);
        if (parts_.analog) parts_.analog->set_no_signal(value);   // the running receiver told too
        return true;
    }
    if (id == "screen_mode") {
        // Only a trial: main.cpp applies it at the restart and asks
        // (begin_screen_mode_confirm); the screen's screen_mode is written
        // once it is kept.
        if (value == screen_mode_saved()) return true;
        std::string v = "auto";
        if (value > 0 && value <= (int)screen_modes().size()) {
            const ScreenModeOpt& o = screen_modes()[value - 1];
            // "!": its standard timing, which the screen does not list.
            v = o.key();
        }
        settings_.set(display::setting::screen_mode_try, (screen_id_.empty() ? std::string("-") : screen_id_) + " " + v);
        printf("menu: screen mode %s on trial - restarting to apply it\n", v.c_str());
        kestrel_request_restart();
        return true;
    }
    if (id == "refresh_sync") {
        // The screen's own, like its mode. FOLLOW picked by hand goes on trial
        // (sync_confirm_): live at once, kept on Enter, the kept value back
        // after 10 s without it. OFF, the kept value itself, LEAD - which
        // changes nothing of the screen's timing, so no screen blanks on it -
        // or AUTO is kept at once.
        const int was = refresh_sync().mode;
        // Only what the screen was seen to take (the row lists nothing else).
        const screen::SyncFacts facts = sync_facts();
        if (!screen::sync_takes(value, facts)) {
            printf("menu: refresh sync %s not taken - not seen on this screen\n", refresh_sync_label(value));
            return true;
        }
        if (!sync_confirm_) sync_confirm_prev_ = was;
        // AUTO runs FOLLOW where calibration saw it, else LEAD.
        const int run = screen::sync_run(value, facts);
        if (dev) {
            dev->set_sync_mode(run);
            dev->refollow();
        }
        // OFF, LEAD and AUTO (which picks only what this screen was seen to
        // take) are kept at once; FOLLOW by hand goes on trial.
        if (value == 0 || value == 3 || value == 4 || value == sync_confirm_prev_) {
            settings_.set(display::setting::display_lock(screen_id_), value);
            sync_confirm_ = false;
            printf("menu: refresh sync %s\n", refresh_sync_label(value));
            // LEAD (by hand or AUTO's) with nothing in step with the camera:
            // offer to calibrate the screen, once a screen.
            const float fps = (float)g_camera_fps.load(std::memory_order_relaxed);
            if ((run == 3) && !screen_id_.empty() && screen::needs_calibration(facts.modes, fps, facts.calibrated) &&
                !cal_offered((int)fps)) {
                cal_mark_offered((int)fps);
                printf("menu: no screen mode in step with the camera's %.0f fps - calibration offered\n", fps);
                open_cal_intro(text("Nothing in step with %.0f fps", fps), 0);
            }
        } else {
            sync_confirm_ = true;
            sync_confirm_deadline_ms_ = (uint64_t)(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count()) + 10000;
            printf("menu: refresh sync %s on trial - Enter keeps it\n", refresh_sync_label(value));
        }
        return true;
    }
    if (id == "sync_margin") {
        if (dev) dev->set_sync_margin_us(value * 1000);
        settings_.set(display::setting::display_lock_margin_ms, value);
        printf("menu: refresh sync margin %d ms\n", value);
        return true;
    }
    if (id == "frame_mode") {
        g_frame_mode = value;
        settings_.set(base::setting::frame_mode, value);
        printf("menu: frame mode %s\n", frame_mode_label(value));
        return true;
    }
    if (id == "dvr_source") {
        // A mode flag: the REC button starts and stops.
        dvr_screen = value > 0;
        settings_.set(dvr::setting::dvr_screen, dvr_screen);
        DvrRecorder::instance().set_screen_mode(dvr_screen);
        return true;
    }
    if (id == "usb_storage") {
        // The card's files let go of first (usb_storage_.on_card); not
        // while recording, nor in the air.
        const std::string said = usb_storage_.enter(DvrRecorder::instance().is_recording() ? "STOP RECORDING FIRST"
            : arm_seen_ == 1 ? "DISARM FIRST" : format_card_.formatting() ? "WAIT FOR THE FORMAT" : "");
        printf("menu: DVR > USB Storage: %s\n", said.c_str());
        return true;
    }
    if (id == "format_card") {
        if (usb_storage_.active()) throw std::runtime_error(dvr::usb_storage::kRefusal);
        // Not while recording: that file would be cut off. Not in the air:
        // the format stops kestrel-gnd, and the picture with it (the flight
        // controller's last word; one gone quiet while armed still counts).
        const std::string said = format_card_.enter(kestrel_ui::monotonic_us(),
            DvrRecorder::instance().is_recording() ? "STOP RECORDING FIRST" : arm_seen_ == 1 ? "DISARM FIRST" : "");
        printf("menu: DVR > Format: %s\n", said.c_str());
        return true;
    }
    if (id == "wifi") { wifi_ap_set(value != 0); return true; }   // for this session only
    if (id == "calibrate_screen") { open_cal_intro("", 0); return true; }
    return false;
}
