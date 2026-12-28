#ifndef OSD_H
#define OSD_H

#include "display/screen_profile.hpp"
#include "display/calibration.hpp"
#include <atomic>
#include <climits>
#include <deque>
#include <vector>
#include <mutex>
#include <memory>
#include <map>

#include "base/settings.hpp"
#include "base/no_signal.hpp"
#include "display/display.hpp"
#include "display/hud_layer.hpp"
#include "display/video_listener.hpp"
#include "icons/icons.h"
#include "base/scheduling_helper.hpp"
#include "base/prof.hpp"
#include <functional>
#include "system/air/power.hpp"
#include "utils/math_utils.hpp"
#include "ui/idle_screen.hpp"
#include "ui/prompt.hpp"
#include "screen/refresh_sync_menu.hpp"
#include "ui/battery_alarm.hpp"
#include "ui/frame_rate.hpp"
#include "ui/resources.hpp"
#include <optional>
#include "ui/record_on_arm.hpp"
#include "ui/stick_keys.hpp"
#include "ui/canopy.hpp"
#include "ui/remote_config.hpp"
#include "msp/msp_osd.hpp"
#include "hud/bg_video.hpp"
#include "hud/gallery.hpp"
#include "ui/gallery_stats.hpp"
#include "hud/link_view.hpp"
#include "hud/analog_rows.hpp"
#include "hud/parts.hpp"
#include "render/canvas.hpp"
#include "motion/trick_moves.hpp"
#include "ui/menu_rows.hpp"
#include "ui/arena.hpp"
#include "ui/video_reveal.hpp"
#include "ui/receiver_controls.hpp"
#include "ui/controller.hpp"
#include "ui/format_card_flow.hpp"
#include "ui/usb_storage_flow.hpp"

namespace render { class CanvasGles; }

namespace radio { struct State; }

struct DecodedUnit;
class DVR;

// Kick off background-asset decoding (background.png + idle "KESTREL" title) on
// a worker thread so the heavy Cairo/PNG work overlaps DRM/EGL driver bring-up.
// Call once, early in main(), before the display is made. init_images()
// consumes the results (and falls back to a synchronous load if not ready).
void osd_prefetch_assets_async();
// Where the idle screen's assets are (background.png, background.mp4):
// /etc/kestrel unless set, before the prefetch and the OSD.
void osd_set_assets_dir(const std::string& dir);

// The link figures the HUD keeps (osd_vars) - wfb's, and the air unit's
// adaptation as its status channel reports it.
typedef struct  {
    uint16_t freq;
    uint8_t bandwidth;
    uint8_t mcs_index;
    int8_t rssi_min;
    int8_t rssi_max;
    int8_t rssi_avg;
    int8_t snr_min;
    int8_t snr_max;
    int8_t snr_avg;
} antenna_stats;

typedef struct  {
    uint32_t count_p_all;
    uint32_t count_p_fec_recovered;
    uint32_t count_p_lost;
    uint32_t count_p_duped;
    uint32_t p_all_rate;
    uint32_t p_fec_recovered_rate;
    uint32_t p_lost_rate;
    uint32_t p_duped_rate;
    uint32_t bandwidth_data_bps;
    uint32_t bandwidth_parity_bps;
    uint8_t fec_k;
    uint8_t fec_n;
    double wfb_fec_rate;
    std::vector<antenna_stats> antennas;
} packets_stats;

typedef struct png_closure
{
	unsigned char * iter;
	unsigned int bytes_left;
} png_closure_t;

#include "hud/latency_ring.hpp"
#include "base/bus.hpp"
#include "dvr/format_card.hpp"
#include "dvr/usb_storage.hpp"

// OSD Vars
struct osd_vars {

	// Video Decoder
	int current_framerate;
    bool enable_latency;
	float proc_latency_avg, proc_latency_min, proc_latency_max;
    std::vector<float> proc_latency_values;
	float decoding_latency_avg, decoding_latency_min, decoding_latency_max;
    std::vector<float> decoding_latency_values;
	float display_latency_avg, display_latency_min, display_latency_max;
    std::vector<float> display_latency_values;
    float tx_latency_avg, tx_latency_min, tx_latency_max;
    std::vector<float> tx_latency_values;
	float total_latency_avg, total_latency_min, total_latency_max;
    std::vector<float> total_latency_values;
	float frame_pace_avg, frame_pace_min, frame_pace_max;
    std::vector<float> frame_pace_values;
    float proc_latency_worst, decoding_latency_worst, display_latency_worst, tx_latency_worst;
	float video_bandwidth;
	uint32_t video_width;
	uint32_t video_height;

	// WFB-ng
    packets_stats link_stats;
    bool slices_received;

    // Settings
    uint8_t settings_mcs_index;
    uint8_t settings_power_lvl;
    unsigned int settings_bandwidth;
    char settings_mode;
    float ui_scale;

    // History for graphs
    std::vector<float> latency_history;
    std::vector<float> bitrate_history;
    LatencyRing latency_ring;               // see hud/latency_ring.hpp
    uint64_t latency_history_last_us = 0;   // last real/gap append (graph gap-filler)
    gnd::LinkStats radio_link;
    gnd::ScanSample chan_scan{}; // per-channel spectrum scan (channel-scan screen)
};




// Open the settings menu at startup (--menu). See the member for why.
void osd_set_menu_at_start(bool on);
void osd_set_menu_start_tab(int t);

// The recording's HUD overlay track (ui/overlay_track.hpp): hud/osd_overlay.hpp.
namespace overlay { class Encoder; }
class HudOverlay;
struct HudOverlayFree { void operator()(HudOverlay* o) const; };
HudOverlay* hud_overlay_new();

class OSD : public display::VideoListener {
    private:
        Settings& settings_;   // the HUD's and the menu's settings, and those its rows change
        std::string dvr_dir_;  // where the recordings are (DVR > Folder)
        std::shared_ptr<display::Display> dev;
        // Refresh Sync's state: the defaults without a display.
        display::RefreshSync refresh_sync() const { return dev ? dev->refresh_sync() : display::RefreshSync{}; }

        // State
        struct osd_vars osd_vars = {0};
        pthread_mutex_t osd_mutex;
        bool console_stats = false;
        std::atomic<bool>* signal_stop;
        // The HUD thread sleeps on this (OSD::run): a poke needs no lock and is
        // never lost, so the renderer and the radio wake it without osd_mutex.
        bus::Waker hud_wake_;
        std::atomic<bool> render_requested{false};
        // Where the frames go (display/hud_layer.hpp), made by the platform;
        // ready once init_images() has made its buffers - nothing is drawn
        // before, or if it could not.
        std::unique_ptr<display::HudLayer> layer_;
        bool layer_ready_ = false;

        
        // Textures
        render::ImageId fps_tex, lat_tex, net_tex, logo_tex, bg_tex;
        std::map<int, render::ImageId> rssi_texs;
        std::map<int, render::ImageId> link_texs;
        
        MspOsd msp_osd;
        render::ImageId char_tex_cache[1024] = {0};
        int char_tex_w_ = 0, char_tex_h_ = 0;   // the pixel size char_tex_cache was rendered at
        int   char_w_px_[1024] = {0};           // each cached texture's width, pixels
        float char_adv_px_[1024] = {0};         // how far the pen moves after it: a letter's own advance, an icon's cell

        float rotation_y = 0.0f;
        float wrap_depth = 3.2f;

        // --- Background video + warp-zoom transition ---
        // When the warp-zoom into live video starts and how it runs, as every
        // receiver has it (ui/video_reveal.hpp). The renderer feeds it pictures
        // (under osd_mutex while Background), the HUD ticks it under osd_mutex;
        // its state is read without the lock.
        using VideoState = kestrel_ui::VideoReveal::State;
        kestrel_ui::VideoReveal reveal_;
        std::atomic<uint64_t> last_fpv_frame_us_{0};   // last frame notify timestamp (the renderer)
        uint64_t   last_bg_signal_us_    = 0;   // throttles idle bg-video redraws
        // DISPLAY > No Signal (base::NoSignal). IDLE SCREEN: the picture gone
        // for kNoSignalIdleAfterUs takes the HUD back to the idle screen
        // (frame_video), and the next keyframe warps it in again at once.
        std::atomic<int> no_signal_{base::kNoSignalIdle};

        BgVideoPlayer* bg_player_ = nullptr;

        // Software decode: an image the frames are copied into (BGRA)
        render::ImageId         bg_video_tex_      = 0;

        // Hardware decode: a video image, each picture taken as it is (NV12)
        render::ImageId         bg_ext_tex_        = 0;
        // The background clip has put a picture in its texture: until then (or
        // with no decoder for it) the still background stands in, not black.
        bool                    bg_have_frame_     = false;

        // Idle title texture ("KESTREL" rendered at high resolution for BACKGROUND state)
        render::ImageId idle_title_tex_    = 0;   // "fpv"
        render::ImageId idle_title_os_tex_ = 0;   // "OS", drawn in the theme accent
        int    idle_title_w_   = 0;
        int    idle_title_h_   = 0;


        void draw_bg_png(float fw, float fh, const float* mvp, float warp_t = 0.0f);
        void draw_bg_video(float fw, float fh, const float* mvp, float warp_t);
        // Import a player's newest decoded picture (an NV12 DMA-BUF) as the
        // external texture `tex`, without a copy. False when there is no new one.
        bool import_drm_frame(BgVideoPlayer* player, render::ImageId tex);

        // --- Gallery (gallery.hpp has the logic, osd_gallery.cpp draws it) ---
        // Back on the live picture opens it; while it is open it draws the
        // whole frame in place of the HUD, and the key handler hands it the keys.
        Gallery gallery_;
        // The recording being played: its own decoder, its latest picture as
        // an external texture. Opened and closed on the render thread.
        std::unique_ptr<BgVideoPlayer> clip_player_;
        std::string clip_playing_;
        render::ImageId      clip_ext_tex_ = 0;
        // The live picture again, as a texture (the stats screen shows it next to the charts
        // while the video plane shows it in the strip's live tile).
        bool        live_ext_have_ = false;
        uint64_t    live_ext_pts_ = 0;
        uint32_t    live_ext_epoch_ = 0;
        bool        import_live_picture();
        bool        clip_have_frame_ = false;
        // Playback's title, timeline and key hints: shown for kPlaybackUiHoldUs
        // after a button, then faded out over kPlaybackUiFadeUs while the
        // recording plays (always shown paused or ended).
        uint64_t    playback_ui_key_us_ = 0;   // the last gallery button
        static constexpr uint64_t kPlaybackUiHoldUs = 3000000, kPlaybackUiFadeUs = 300000;
        // Thumbnails on the GPU, loaded as the strip scrolls to them.
        struct GalleryThumb {
            render::ImageId   tex = 0;
            int      w = 0, h = 0;
            uint64_t used = 0;          // frame counter, for evicting the stalest
            uint64_t next_try_us = 0;   // a thumbnail still being made is looked for again later
        };
        std::map<std::string, GalleryThumb> gallery_thumbs_;
        uint64_t gallery_frame_ = 0;
        // Where the live picture's tile is in the frame being drawn; handed to
        // the display with the frame (HudLayer::present).
        display::Tile frame_tile_;
        // Back on the live picture does not open the gallery at once: the next
        // HUD frame is drawn as usual and copied to gallery_snap_tex_ (what is on
        // the screen, whatever it is - the HUD over the picture, or the idle
        // screen), and the gallery opens after it. That copy is what shrinks into
        // the live tile with the picture, so nothing on the screen changes at the
        // moment of the press.
        std::atomic<bool> gallery_capture_{false};
        // While the gallery animates, frames are started right after a display flip lands,
        // not on a free-running timer: an OSD frame reaches the screen on the next video flip
        // (page_flip carries it), so a frame started at a fixed point in the flip cycle waits
        // a fixed time, where a timer's frames waited 0-17 ms at random - a pixel of jitter
        // on anything that moves steadily.
        std::atomic<bool> phase_lock_{false};
        std::atomic<bool> flip_tick_{false};    // a flip landed
        void on_flip();
        std::atomic<uint64_t> latency_frames_total_{0};   // pictures rendered, ever (KESTREL_PROF)
        // The renderer's latency frames on their way to osd_vars.latency_ring:
        // it pushes without a lock, the HUD drains under osd_mutex at every
        // wake of its loop and before anything reads the ring (sync_radio).
        bus::Ring<LatencyFrame, 1024> latency_in_;
        void drain_latency_frames();
        std::atomic<uint32_t> sky_exposure_us_{5000}, sky_framerate_{120};   // the camera's, for the renderer: defaults, nothing sets them
        std::atomic<uint64_t> last_flip_seen_us_{0};
        int since_flip_hist_[7] = {0, 0, 0, 0, 0, 0, 0};   // KESTREL_PROF
        render::ImageId            gallery_snap_tex_ = 0;
        bool              gallery_snap_valid_ = false;
        // The stats screen's numbers: rebuilt from the latency history and the flip log
        // about ten times a second while the stats tile or screen is showing; the
        // figures printed from it (stats_shown_) are refreshed twice a second, so the
        // text does not change - and is not re-rendered - every frame.
        StatsView stats_view_{}, stats_shown_{};
        uint64_t  stats_view_us_ = 0, stats_shown_us_ = 0;
        int       stats_view_window_ = -1;
        void stats_refresh(int window_idx, uint64_t now_us);
    void stats_prof(uint64_t now_us);
    // The history the stats screen works from, kept here and only topped up with what is new
    // (stats_history_update): up to the longest window, oldest first, from index *_head_ on.
    std::vector<StatsFrame> stats_frames_;
    std::vector<StatsFlip>  stats_flips_;
    std::vector<StatsResend> stats_resends_;              // the air radio's resends (Open8030)
    size_t   stats_frames_head_ = 0, stats_flips_head_ = 0, stats_resends_head_ = 0;
    uint64_t stats_frames_t_ = 0, stats_flips_t_ = 0, stats_resends_t_ = 0;   // the newest entry held
    void stats_history_update(uint64_t now_us);
    float stats_ymax_ = 0, stats_lmax_ = 0;     // the chart scales, eased
    float stats_dmax_ = 0;                      // the distance's (the link lane's right axis), eased
    float stats_p50_ = 0, stats_p99_ = 0;       // the p50 / p99 lines, eased
    // The stats screen's slow layer, kept as a texture (see render_gallery), and the flat
    // per-vertex-coloured program the charts are drawn with.
    struct StatsLayerKey {
        int win = -1, ymax_q = 0, lmax_q = 0, W = 0, H = 0, ox_q = 0, oy_q = 0, m_q = 0, theme_q = 0;
        uint64_t shown_us = 0;
        bool operator==(const StatsLayerKey& o) const {
            return win == o.win && ymax_q == o.ymax_q && lmax_q == o.lmax_q && W == o.W && H == o.H &&
                   ox_q == o.ox_q && oy_q == o.oy_q && m_q == o.m_q && theme_q == o.theme_q && shown_us == o.shown_us;
        }
    };
    StatsLayerKey stats_layer_key_{};
    bool   stats_layer_valid_ = false;
    render::ImageId stats_layer_tex_ = 0;
    uint64_t stats_clock_us_ = 0;               // the chart's time base (see render_gallery)
    double stats_dt_us_ = 16667.0;
    int gallery_dt_hist_[6] = {0, 0, 0, 0, 0, 0};   // KESTREL_PROF: frame intervals
        void gallery_capture_frame(int screen_w, int screen_h);
        void gallery_prewarm();
        void gallery_release();                  // closed: its textures and the stats history go
        bool render_gallery(int screen_w, int screen_h);
        void service_clip_player(const Gallery::Snapshot& s);
        render::ImageId gallery_thumb(const std::string& name, int& w, int& h, bool may_load, bool& loaded);
        void present_frame();
        std::function<void(int w, int h)> frame_hook_;   // set_frame_hook

        static const int KEY_UP = 0x101;
        static const int KEY_DOWN = 0x102;
        static const int KEY_RIGHT = 0x103;
        static const int KEY_LEFT = 0x104;

        // Menu State
        bool menu_open = false;
        // Open the menu as soon as the OSD comes up. Only --menu sets this: the
        // menu is otherwise unreachable without pressing a button on the goggle,
        // which makes it the one part of the UI that cannot be looked at from a
        // workstation. Every other screen can be captured off the DRM plane.
        bool menu_open_at_start = false;
        int menu_index = 0;
        // When the video source supplies its own mode list (the AR8030 camera
        // has a different one from the ArtLynk air unit), the VIDEO tab shows
        // these labels and cycles over them instead of the built-in four.
        std::vector<air::VideoMode> video_modes_;
        std::atomic<uint32_t> air_feat_{0};
        // The modes the air unit lists (air::UnitState::modes_said, video_modes).
        std::atomic<bool> air_modes_said_{false};
        std::atomic<uint32_t> air_modes_{0};
        // The camera rows the air unit applies (air::UnitState::cam_settings,
        // bit n for the camera row n: 1 Rotate, 2 Scene ... 9 Focus).
        std::atomic<uint16_t> air_cam_{0xffff};
        bool cam_row_ok(int row) const { return row < 1 || row > 9 || (air_cam_.load() >> row & 1); }
        kestrel_ui::VideoCaps video_caps() const;
        std::atomic<bool> air_stock_{false};
        // AR8030 camera menu: the VIDEO tab shows the camera's own settings
        // instead of the kestrel-air encoder knobs, which do not apply here.
        // Bitmask of RF controls the baseband accepted (gnd::RfCap).
        // 0 = unknown/none, which leaves the RF tab as it was for other links.
        std::atomic<unsigned> rf_caps{0};
        // Raw baseband ranging reading (metres, -1 none), and its zero below.
        // The reading with the units side by side is not 0 and differs by
        // radio firmware (stock ~110, Open8030 ~70) and bandwidth (stock
        // subtracts a per-bandwidth table, ar_ldy_gnd 0x9be20): the zero is
        // taken from the reading where the aircraft is armed instead.
        uint64_t rec_started_us = 0;   // for the REC elapsed timer
        std::atomic<int> link_distance_raw{-1};
        // The distance shown (gnd::RadioState::dist_m), metres: -1 none.
        int  dist_m_ = -1;
        // The HUD's preferences, as every receiver keeps them
        // (kestrel_ui::UiPreferences, ui/preferences.hpp): read here, by the
        // drawing and the menu alike, taken only by prefs_take and saved only
        // by ui_save. Among them: the colour theme (hud_theme.hpp), HUD Style
        // (the overlay over the video, HudStyle below), Betaflight's own OSD,
        // the canopy's voltage per cell or for the pack, the clock (OFF, IDLE
        // 12H/24H, ON 12H/24H - the time is the system clock's, from the
        // pcf8563 at boot), Dynamic HUD, Debug, the link's screen-edge
        // warning, and ALERTS: the craft's and the goggle's own low battery
        // (its Battery Type, Cells, Voltage Offset), and the beeper's sounds.
        kestrel_ui::UiPreferences prefs_;
        // The fpvOS configurator's changes to them (ui/remote_config.hpp):
        // looked for each frame (frame_timers), the canopy's spots only.
        std::unique_ptr<kestrel_ui::remote_config::Watcher> configurator_;
        // HUD Style's values, in the order the menu cycles through them: OFF
        // first, since it is where a pilot who wants only their own FC's OSD
        // lands fastest, then the two overlays from plainest to fullest.
        enum HudStyle { kHudOff = 0, kHudCanopy, kHudArena, kHudArenaFull, kHudStyleCount };
        // DVR > Format, as every receiver runs it (ui/format_card_flow.hpp).
        kestrel_ui::FormatCardFlow<dvr::format_card::Card> format_card_;
        // HUD Style in ANALOG (hud::setting::hud_analog): its own, so HD's stays as it is.
        enum AnalogHud { kAnalogHudOff = 0, kAnalogHudCanopy, kAnalogHudWings, kAnalogHudCount };
        int  analog_hud = kAnalogHudCanopy;
        // The analog receiver (parts_.analog), as sync_radio() last took it.
        // RADIO > Receiver switches the box between HD and ANALOG; while it
        // is ANALOG, the air unit's tabs are the analog receiver's (VIDEO its
        // picture, RADIO its radio, INFO its signal: hud/analog_rows.hpp), the
        // HUD shows its signal, and RADIO > Channel opens the analog channel page.
        gnd::AnalogState analog_{};
        uint32_t    analog_synced_ = 0;
        std::string analog_result_;           // why a switch was refused
        bool analog_on() const { return parts_.analog && analog_.mode != gnd::ANALOG_OFF; }
        bool analog_offered() const { return parts_.analog && analog_.installed; }
        // What the shared menu offers while ANALOG (ui/menu_caps.hpp).
        kestrel_ui::AnalogCaps analog_caps() const;
        uint64_t    an_reset_us_ = 0;         // Reset Picture pressed (its row says RESET for a moment)
        uint64_t    an_preset_us_ = 0;        // Save / Load Preset pressed (its row says what was done for a moment)
        int         an_preset_done_ = 0;      // 1 saved, 2 loaded, 0 nothing (a preset that holds none)
        // DISPLAY > No Signal IDLE SCREEN in ANALOG: no picture for 1.5 s, and
        // the HUD goes back to the idle screen - the receiver has
        // put nothing on screen since 1 s - until a picture warps in again
        // (osd_frame.cpp).
        uint64_t    analog_unlocked_us_ = 0;
        bool analog_ready_screen(uint64_t now_us) const {
            return analog_on() && no_signal_.load(std::memory_order_relaxed) == base::kNoSignalIdle && analog_unlocked_us_ &&
                   now_us >= analog_unlocked_us_ + 1500000;
        }
        void        analog_switch(bool want);   // RADIO > Receiver, on OK
        // The HUD's thread at normal priority, off core 0, while analog runs:
        // the receiver's tracking thread has core 0 (it must not wait), and
        // the HUD's redraws there would hold it up. On the HUD's thread only.
        bool        analog_sched_low_ = false;
        void        analog_sched();
        // REC records the screen while the receiver is ANALOG, whatever DVR >
        // Source says: an analog picture has no FPV stream to keep. Source's
        // own setting is left as it is, and is back in HD. On the HUD's thread.
        bool        analog_dvr_screen_ = false;
        // A recording the switch stopped: REC again once it is done (1: the
        // switch asked for, 2: seen under way), to dvr_resume_to_ (analog_dvr).
        int         dvr_resume_ = 0, dvr_resume_to_ = 0;
        uint64_t    dvr_resume_us_ = 0;
        void        analog_dvr();
        int         dvr_on_loss_ = 0;         // DVR > When Signal Lost: 0 KEEP, 1 PAUSE (dvr::setting::dvr_on_loss)
        // ---- the analog channel page (osd_analog.cpp): RADIO > Channel while
        // ANALOG (its OK), in the same band the HD page unfolds into ----
        bool     achan_open_ = false;
        int      achan_band_ = 0, achan_ch_ = 0;   // the cursor; band -1 is the SCAN row, kAchanViewRow VIEW
        static constexpr int kAchanViewRow = 11;   // below the last band (gnd::kAnalogBandCount): the VIEW switch
        int      achan_scan_sel_ = 0;              // on the SCAN row: 0 SCAN itself, k the k-th picture found, by frequency
        int      achan_mhz_ = 0;                   // the cursor's frequency: Up/Down land on the nearest channel to it
        float    achan_x_ = 0.0f, achan_y_ = 0.0f;   // the cursor, gliding (x along the axis, y the lane)
        uint64_t achan_anim_us_ = 0;                  // 0: just opened, the cursor placed at once
        int      achan_view_drawn_ = -1;              // the view last drawn: on a switch the cursor is placed at once
        // The view the page shows (gnd::kOptChannelView): the key's switch at
        // once, then the receiver's as it keeps it.
        int      achan_view_ = gnd::kChannelViewSpectrum;
        void achan_open();
        void achan_key(int key);
        bool draw_analog_band(int W, int H, float band_x, float band_y, float band_w, float band_hp, float t);
        // DVR > USB Storage, as every receiver runs it (ui/usb_storage_flow.hpp):
        // followed in frame_timers, its panel in prompt_now.
        kestrel_ui::UsbStorageFlow<dvr::usb_storage::Helper> usb_storage_;
        std::string screen_id_;
        bool        screen_confirm_ = false;          // a mode on trial, asking
        std::string screen_confirm_mode_;             // it: "WxH@R", or "auto"
        uint64_t    screen_confirm_deadline_ms_ = 0;
        int         screen_confirm_left_s();
        // DISPLAY > Refresh Sync on trial: NUDGE or FOLLOW applied but not saved
        // until Enter; no answer in 10 s puts the kept value back (a screen
        // that blanks on it cannot be answered from).
        bool        sync_confirm_ = false;
        int         sync_confirm_prev_ = 0;          // the kept value
        uint64_t    sync_confirm_deadline_ms_ = 0;
        int         sync_confirm_left_s();
        // unlisted: a standard timing the screen does not list (Display::unlisted_modes).
        // fast: drawn at the screen's fastest listed speed (Display::unlisted_modes).
        struct ScreenModeOpt {
            int w, h, hz; bool unlisted = false; bool fast = false; float scan_ms = 0;
            unsigned fast_base = 0;   // FAST from that listed rate (0: the fastest)
            // As Screen Mode saves it (display/mode_key.h).
            std::string key() const;
        };
        // Made only on the HUD's thread under osd_mutex (refill_screen_modes),
        // read there unlocked while drawing and under the lock by the keys.
        std::vector<ScreenModeOpt> screen_modes_;
        bool screen_modes_stale_ = true;       // made again at the next frame (a menu open asks)
        const std::vector<ScreenModeOpt>& screen_modes();
        void refill_screen_modes();
        int  screen_mode_saved();              // screen_mode's menu index
        std::string screen_mode_label(int idx);
        // DISPLAY > Calibrate Screen, run over the picture (hud/osd_calibrate.cpp).
        void request_calibration();
        std::unique_ptr<display::CalibrationRun> cal_run_;
        uint64_t cal_step_ms_ = 0;             // the step began, steady ms
        int cal_left_said_ = -1;               // the countdown last drawn
        int cal_camera_fps_ = 0;
        std::string cal_size_;                 // "1920x1080": the size it was started at, the one it picks at
        bool cal_follow_sim_ = false;          // FOLLOW tried to made-up pictures (none coming)
        bool cal_follow_on_ = false;           // FOLLOW on (its mode held first)
        void calibration_follow_on();
        int cal_sync_was_ = 0;                 // Refresh Sync before it (stopped: back to it)
        std::string cal_summary_;              // what it found, on its row
        std::atomic<int> cal_tone_{-1};        // a beep for the front panel's thread (take_cal_tone)
        static constexpr int kCalToneCue = 0, kCalToneStop = 1, kCalToneNo = 2, kCalToneDone = 4;   // PanelTone's
        void calibration_begin_step();
        void calibration_answer(bool yes, const char* how);
        bool calibration_key(int key);
        void calibration_tick();
        kestrel_ui::Prompt calibration_prompt();
        void end_calibration(bool save);
        void end_calibration_stuck();          // the check after a no not passed: nothing saved
        // Before it runs, what it does, in the middle of the screen with the
        // menu shut (cal_intro_): from the row, from Refresh Sync with no mode
        // in step with the camera (once a screen), or by itself on a new
        // screen (startup_cal_offer, gone after kCalOfferMs). Enter runs it.
        bool        cal_intro_ = false;
        std::string cal_intro_reason_;          // why it is offered (may be empty)
        uint64_t    cal_intro_deadline_ms_ = 0; // gone by itself then (0: never)
        bool        cal_menu_was_open_ = false; // the menu back as it was after
        uint64_t    cal_intro_ms_ = 0;          // opened, steady ms
        static constexpr uint64_t kCalIntroGuardMs = 1000;   // Enter taken after
        void open_cal_intro(const std::string& reason, uint64_t deadline_ms);
        std::unique_ptr<display::CalibrationRun> cal_plan_;   // the steps the intro lists, run on its Enter
        std::vector<std::string> cal_skipped_;  // the intro: modes a past run left this screen stuck at
        bool cal_retry_ = false;                // ... tried this time too (RIGHT)
        // What it found, or that it stopped: a panel until a key or 30 s.
        kestrel_ui::Prompt cal_result_;
        uint64_t           cal_result_until_ms_ = 0;
        void close_cal_panel();
        void toggle_cal_retry();
        // The panel in the middle of the screen (hud/osd_prompt.cpp): the one
        // asking now, its keys (true: taken), and drawn over everything.
        kestrel_ui::Prompt prompt_now();
        bool prompt_key(int key);
        void draw_prompt(int W, int H);
        uint64_t cal_offer_video_ms_ = 0;      // pictures since, steady ms (0: none)
        int      cal_offer_fps_checked_ = 0;   // looked at this run (the rate then): once a run
        static constexpr uint64_t kCalOfferMs = 20000;
        display::ScreenProfile profile();      // this screen's calibration (display/screen_profile.hpp)
        bool cal_offered(int fps);
        void cal_mark_offered(int fps);
        void startup_cal_offer(int arm);
        // The menu is open on the row `id` (ui/menu_rows.hpp), not changing it.
        bool ui_row_selected(const char* id);
        screen::SyncFacts sync_facts();        // DISPLAY > Refresh Sync's row (screen/refresh_sync_menu.hpp)
        // This board's SoC temperature as the top status row last read it
        // (platform/temperature.hpp), so the canopy panel does not read it
        // again: in degrees (the last good reading), and in millidegrees
        // (INT_MIN, platform::TemperatureReader::none, while there is none).
        float vrx_temp_cached_ = 0.0f;
        int vrx_temp_md_ = INT_MIN;
        // Same reason as vrx_temp_cached_: sampled on the status row's timer
        // so the canopy panel does not re-read the ADC every frame.
        float vrx_volts_cached_ = 0.0f;
        uint64_t rec_readings_us_ = 0;   // the recording's readings last handed over (osd_frame.cpp)
        uint64_t rec_link_us_ = 0;       // and their link.*, as last read
        kestrel_ui::LinkDetails rec_link_;
        bool test_local_ = false;   // test_set_local()
        kestrel_ui::BatteryAlarms battery_alarms_;   // battery_alarm(): the front buttons' thread only
        bool     hud_wifi_on_ = false;      // wifi_ap_on(), read once a second for the HUD
        uint64_t hud_wifi_us_ = 0;
        // Arm-transition wipe: the frame line is redrawn in the new state's
        // colour from one end, and back the other way on disarm. -2 means
        // "nothing seen yet", which starts settled rather than animating.
        int      canopy_arm_prev_   = -2;
        uint64_t canopy_arm_change_ = 0;
        uint64_t canopy_warn_since_ = 0;   // the pack warning's start (kestrel_ui::pack_warning_since)
        uint64_t canopy_heat_since_ = 0;   // the VTX heat warning's start (canopy::vtx_heat_since)
        // The left blade's state word as last drawn at rest, and as it was when
        // the arm state last changed: the word the wipe takes over.
        char     canopy_tag_shown_[24] = {0};
        char     canopy_tag_old_[24] = {0};
        // The SAG track's 10 s average of the cell (ui/hud_battery.hpp).
        kestrel_ui::CellSag canopy_sag_;
        // The fast readings, drawn at most 4 a second (ui/canopy_slots.hpp).
        canopy::FigureHold canopy_hold_;
        // Link-acquired sweep. Zero until the radio has linked at least once,
        // which is also what says "do not draw the panels yet".
        bool     canopy_link_prev_  = false;
        uint64_t canopy_link_up_    = 0;
        uint64_t canopy_link_down_  = 0;   // when CONNECTED was last left
        // Drives the STANDBY label's wipe-reveal (draw_text_wipe) - the gap
        // it sits in is fixed-size like DISARMED's, but the word itself
        // still needs its own timer since, unlike ARMED/DISARMED, nothing
        // else animates a standby toggle that happens mid-connection.
        // Settles instantly on the first frame ever seen rather than
        // sweeping in a word the goggle booted already showing.
        bool     canopy_standby_seen_   = false;
        bool     canopy_standby_prev_   = false;
        uint64_t canopy_standby_change_ = 0;
        // Top of the canopy blades, in frustum units. Written every time they
        // are drawn; the default is what they occupy at 1.0x, so the menu is
        // still placed sensibly on a frame where the canopy has not drawn.
        float canopy_top_y_ = -0.40f;

        // The one answer to "is there an aircraft", settled. Both the top strip
        // and the canopy read it, so the clock cannot disappear a beat before
        // the panels arrive.
        //
        // The timer is on the DROP. Rising must be instant, because the rebuild
        // sweep plays on it and anything drawn before that sweep is a HUD that
        // looks connected and then reassembles itself. Holding the drop gets
        // the flicker protection instead: a link that blinks never leaves
        // CONNECTED, so there is no rebuild to suppress.
        static constexpr uint64_t kLinkDropHoldUs = canopy::kLinkDropHoldUs;   // 1.5s of silence
        uint64_t hud_raw_down_us_ = 0;
        bool     hud_connected_   = false;
        // When the current connection began, and how many frames have been
        // decoded since. The acquiring screen needs to tell "no picture yet from
        // this aircraft" from "the picture stopped".
        //
        // Counted, not timestamped: on reacquire the air unit delivers a backlog
        // of buffered frames, and one of them can leak out well before the
        // stream really starts. A single frame arriving was enough to declare
        // the video acquired, which killed the lock screen for the rest of the
        // connection - and then the picture froze anyway, because that frame was
        // the whole of the backlog. Ten frames is a fifth of a second of real
        // video at 60fps and nothing a stray frame can fake.

        uint64_t hud_connected_since_us_ = 0;
        // Pictures shown (the renderer counts), and the count when the HUD
        // last saw an aircraft connect: kFramesForVideo since then is video on
        // this link (the link warning's evidence).
        static constexpr uint64_t kFramesForVideo = 10;
        std::atomic<uint64_t> video_frames_{0}, connect_frames_{0};
        int  dist_shown() const { return dist_m_; }   // metres, -1 no ranging
        render::ImageId clock_tex = 0;   // canopy icons are vectors now (vec_icons.hpp)
        // Set by the radio, read by the HUD: atomics, no lock.
        std::atomic<float> vtx_cpu_c{0.0f};   // air-side SoC, cmd 0x05 byte 1
        std::atomic<float> rsm_latency_ms{0.0f};  // AU reassembly, from Ar8030Link
        std::atomic<float> air_delay_ms{0.0f};    // air capture -> ground arrival
        std::atomic<bool>  air_delay_valid{false};
        std::atomic<bool>  vtx_temp_valid{false};
        std::atomic<bool>  vtx_camera_hot{false};   // its camera off for heat (cmd 0x05 byte 29 bit 3)
        std::atomic<bool>  vtx_fpvos{false};        // an fpvOS air unit: its heat protection (canopy::vtx_heat_warning)
        uint64_t serial_tab_us_ = 0;   // the SERIAL tab's last redraw
        uint64_t serial_rate_us_ = 0;  // its rates: the last counts, a second apart
        uint32_t serial_prev_ = 0;
        uint32_t serial_prev_bytes_ = 0;
        float    serial_bps_ = 0;               // bytes a second
        float    serial_rate_ = 0;             // frames a second
        bool menu_scan_open = false;   // AR8030 > Channel: the channel page is open
        int  menu_scan_sel = 0;        // its cursor: 0 AUTO, r + 1 the r-th channel by frequency
        std::atomic<bool> air_standby{false};   // as REPORTED by the air unit (TLV 0x12)
        // Whether the VTX is ACTUALLY drawing standby power, inferred from
        // bytes 29-30 of the cmd 0x05 VTX telemetry frame rather than from
        // the TLV 0x12 standby report above - which was confirmed stuck
        // reporting ON for an entire session while this signal correctly
        // tracked a real arm/disarm transition (temperature climbing
        // 47C->64C in lockstep). See ar8030_link.cpp and
        // vtx-standby-detection-via-cmd05-bytes2930.md.
        std::atomic<bool> vtx_low_power{false};
        // 30 s max-hold energy per radio channel index, and when it was last set
        // (0: never). As many as gnd::ScanSample carries: at 32 the radio's 42
        // channels wrote past the end of both arrays.
        int      scan_peak_dbm[64] = {0};
        uint64_t scan_peak_ts[64]  = {0};
        
        // Track what has been applied/received to only send diffs
        int applied_video_mode = -1;
        int applied_wifi_chan = -1;
        int applied_tx_power_idx = -1;
        int applied_mcs = -1;
        int applied_bitrate = -1;
        int applied_fec_idx = -1;
        int applied_ack = -1;
        int applied_intrarefresh = -1;
        int applied_slice = -1;
        int applied_stbc = -1;
        int applied_ldpc = -1;
        int applied_pkt_size_idx = -1;
        int applied_pkt_repeat = -1;
        float applied_ui_scale = -1.0f;
        int menu_tab = 0; // 0: Video, 1: RF

        bool show_all_adapters = false; // Default OFF
        bool bg_video_enabled = true;   // Default ON — use background.mp4
        // The trick HUD's effects (hud_tricks.cpp): sparks and embers in flight between frames, and
        // which landing, bank and new best they were last fired for.
        struct TrickSpark { float x, y, vx, vy, age, life, size, c[3]; int kind; };
        std::vector<TrickSpark> fx_sparks_;
        int64_t  fx_trick_ms_ = 0, fx_bank_ms_ = 0, fx_best_ms_ = 0, fx_ember_ms_ = 0;
        uint64_t fx_us_ = 0;
        uint32_t last_tricks_ver_ = 0;   // Tricks::version() last drawn (run)

        // VIDEO, AR8030, HUD, DISPLAY, DVR, SYSTEM. DVR sits next to DISPLAY
        // because it is a thing you set; SYSTEM is last because it is a thing
        // you read.
        // INFO (6) and SERIAL (7) came later: they are the air unit's, listed after RADIO on its
        // blade (ui_side_tabs: SERIAL, then INFO), and numbered last so no other tab moves.
        static const int kMenuTabs = 9;   // ALERTS (8) last, so no other tab moves
        static const int kTabDvr = 4, kTabSystem = 5, kTabAirInfo = 6, kTabAirSerial = 7;
        int  arm_seen_ = -1;      // the arm state last frame (frame_timers closes the menu on arming)
        kestrel_ui::RecordOnArm rec_on_arm_;   // DVR > Record on Arm, driven by frame_timers
        kestrel_ui::StickKeys stick_keys_;     // take_stick_key's, on its thread
        int rec_ask_ = 0;                      // its ask, under osd_mutex (take_rec_on_arm)
        std::string rec_ask_file_;
        // The HUD tab: the rows every receiver lists (ui/menu_rows.hpp), on prefs_.
        kestrel_ui::HudCaps hud_caps() const;
        static kestrel_ui::UiPreferences hud_defaults();   // a fresh VRX Pro's
        // prefs_ from `p`: HUD Style in range, and the theme drawn in.
        void prefs_take(const kestrel_ui::UiPreferences& p);
        kestrel_ui::DisplayCaps disp_caps() const;
        kestrel_ui::DvrCaps dvr_caps() const;
        bool menu_show_all_adapters = false;
        // What the menu asked of the link's parts, shown until each has
        // carried it out (hud/link_view.hpp).
        hud::Asked asked_;
        hud::LinkView link_view() const;   // the parts' settings, with what was asked on top
        // A command code nothing takes (the old air link's: 0x0E, 0x101, 0x104,
        // 0x107): logged as unknown, as it always was.
        static void unknown_command(int code, int value);
        // The link as this frame shows it: taken under osd_mutex at the start
        // of each frame, read by the drawing code and, under the same mutex,
        // by key handling's menu text.
        std::shared_ptr<hud::LinkView> link_;
        // What the screens draw their panels, text, arcs and bars with
        // (render/canvas.hpp): the platform's (CanvasGles on a GPU).
        std::unique_ptr<render::Canvas> canvas_;
        int drift_request = 0;

        std::string decoder_name;
        std::shared_ptr<DVR> dvr;
        bool dvr_screen = false;
        pthread_t tid_dvr_menu;
        bool tid_dvr_menu_active = false;
        render::ImageId live_ext_tex_ = 0;
        render::ImageId live_video_tex_ = 0;

        // Which column has focus: 0 section, 1 setting, 2 value.
        int  menu_focus = 1;
        // ---- the canopy is the settings (render_frame, hud_menu.cpp) ----
        // OK on the live picture wakes the canopy: its two blades lift, and
        // Left/Right picks one. The left blade shows the goggle and the pilot,
        // so it holds the goggle's settings (HUD, DISPLAY, DVR, SYSTEM); the
        // right one shows the link and the air unit, so it holds the air
        // unit's (VIDEO, RADIO). OK unfolds the picked blade up its side of the
        // screen into its settings, the middle of the picture left clear; on
        // RADIO > Channel, OK unfolds it the other way, along the bottom, into
        // the channel band (menu_scan_open). Back folds one step at a time.
        // Back on the live picture still pulls out to the gallery.
        int      ui_stage_ = 0;         // 0 a blade picked, 1 its settings unfolded
        int      ui_side_ = 1;          // 0 the left blade (goggle), 1 the right (air unit)
        int      ui_side_tab_[2] = { 2, 1 };   // each side's section last open (menu_tab)
        // The motion, each eased toward its target the gallery's way.
        float    ui_wake_ = 0.0f;       // the canopy awake (menu_open)
        float    ui_lift_[2] = { 0.0f, 0.0f };   // a blade lifted (picked) or lowered (not)
        float    ui_open_[2] = { 0.0f, 0.0f };   // a blade unfolded into its settings
        float    ui_band_ = 0.0f;       // the right blade unfolded into the channel band
        uint64_t menu_anim_us_ = 0;
        // The sections each side holds, in order (menu_tab numbers); VIDEO is
        // left out while nothing is linked.
        std::atomic<bool> has_beeper_{false};
        std::vector<int> ui_side_tabs(int side) const;
        // The picture's rectangle and where each blade is, in pixels.
        void ui_blade_rect(int side, int W, int H, float fh, float& x, float& y, float& w, float& h);
        // (draw_canopy_ui and draw_canopy_pick are with draw_canopy_hud: they
        // take its CanopyIn for the panel matrices.)
        void draw_side_panel(int side, float x, float y, float w, float h, float u, const kestrel_ui::MenuView& v);

        // ---- the trick library (hud_trick_library.cpp): HUD > Trick Library, a page over the
        // picture - each trick, a quad flying it, how it is flown, how often it has landed.
        // Its keys are the model's (Controller::key, library_*): these follow it (ui_to_osd).
        bool     lib_open_ = false;
        int      lib_sel_ = 0;
        float    ui_lib_ = 0.0f;                 // its page, eased in and out
        uint64_t lib_t0_us_ = 0;                 // when the chosen trick's animation started
        std::vector<std::vector<motion::MovePose>> lib_paths_;   // each trick flown, 60 poses a second
        // Draws the page in the picture's rectangle (pixels), t its fade in.
        void draw_trick_library(int W, int H, float x, float y, float w, float h, float t);
        // ---- the channel page (osd_channel.cpp) ----
        int  chan_order_[64] = {};      // radio channel indices by frequency
        int  chan_order_n_ = 0;
        // Opened and closed as the model's page is (ui_to_osd); its keys and
        // what OK does are the model's (Controller::key, ui_own_apply).
        void chan_open();
        void chan_close();
        int  chan_bw_mhz() const;
        int  chan_tx_mw() const;
        // Draws the band in the rectangle (pixels); true while something on it
        // is still gliding.
        bool draw_channel_band(int W, int H, float band_x, float band_y, float band_w, float band_hp, float t);
        // Its motion (eased toward where things belong) and the numbers it
        // prints, taken twice a second rather than at every scan update.
        float    chan_cursor_x_ = -1.0f, chan_link_x_ = -1.0f;   // slots; -1: place at once
        float    chan_bar_[64] = {}, chan_peak_[64] = {};        // dBm, by radio channel index
        bool     chan_bars_set_ = false;
        uint64_t chan_anim_us_ = 0, chan_shown_us_ = 0;
        int      chan_shown_now_[64] = {}, chan_shown_peak_[64] = {};
        int      chan_shown_snr_ = 0, chan_shown_mcs_ = 0;
        bool     chan_shown_linked_ = false;
        // ---- pixel-space pages (osd_screen.cpp) ----
        int   px_W_ = 0, px_H_ = 0;
        float px_cx_ = 0, px_cy_ = 0, px_sc_ = 1, px_a_ = 1;
        float px_mvp_[16] = {};
        void  px_begin(int W, int H, float cx, float cy, float sc, float alpha);
        // A transform of the page's pixels (y down): x' = a x + b y + tx, y' = c x + d y + ty.
        // px_about: scaled by sx, sy then turned by rot (radians, clockwise) about a point;
        // px_mul: p after q. px_begin_xf is px_begin with one (the freestyle tricks spin, flip
        // and roll their words).
        struct PxXf { float a = 1, b = 0, c = 0, d = 1, tx = 0, ty = 0; };
        static PxXf px_about(float cx, float cy, float sx, float sy, float rot);
        static PxXf px_mul(const PxXf& p, const PxXf& q);
        void  px_begin_xf(int W, int H, const PxXf& m, float alpha);
        std::vector<float> px_batch_;   // gathered flat shapes (px_flush draws them)
        void  px_flush();
        void  px_vertex(float x, float y, const float* c, float a);
        void  px_fill(float x, float y, float w, float h, const float* c, float a);
        void  px_poly(const float* p, int n, const float* c, float a);
        void  px_quad(const float* p, const float* c, float a);
        void  px_frame(float x, float y, float w, float h, float t, const float* c, float a);
        void  px_hatch(float x, float y, float w, float h, const float* c, float a, float pitch, float stripe);
        float px_text(const char* s, float x, float baseline, float font_px, int align, const float* c, float a);
        // Text that reads over anything: a dark outline round it, and a glow in `glow` (glow_a its
        // strength, 0 none) under that.
        float px_text_fx(const char* s, float x, float baseline, float font_px, int align, const float* c, float a,
                         const float* glow = nullptr, float glow_a = 0.0f);
        void  px_glow(float x, float y, float r, const float* c, float a);          // soft disc, a at the centre
        void  px_line(float x0, float y0, float x1, float y1, float w, const float* c, float a);
        void  px_arc(float x, float y, float r, float thick, float a0, float a1, const float* c, float a);
        // A glow along the inside of a rectangle's edges, `depth` deep, a at the edge.
        void  px_edge_glow(float x, float y, float w, float h, float depth, const float* c, float a);
        float px_text_w(const char* s, float font_px);
        float px_pill(const char* s, float x, float y, float font_px, const float* bg, const float* fg, float a, bool outline);
        bool  px_live(float x, float y, float w, float h);
        // A whole number, its digits each drawn on its own at one width (so a count does not
        // shift, and each digit is one string for the text cache), thousands split by commas,
        // after `prefix` ("+"; null for none). Returns the width.
        float px_number(int v, const char* prefix, float x, float baseline, float font_px, int align,
                        const float* c, float a);
    public:
        int refresh_frequency_ms;
        // The renderer asks every frame: no lock.
        int stats_period_ms() const override { return refresh_frequency_ms; }
        uint32_t get_sky_exposure_us() override {
            return sky_exposure_us_.load(std::memory_order_relaxed);
        }
        uint32_t get_sky_framerate() override {
            return sky_framerate_.load(std::memory_order_relaxed);
        }

    private:
        void init_images();
        void render_frame();
        render::ImageId load_image_from_png(const unsigned char* png, unsigned int length);
        render::ImageId load_image_from_file(const char* filename);
        void draw_debug_chart();
        // --- SIGNAL LOCK (hud_lock.cpp) ---
        // The screen between "something is out there" and "there is a picture".
        // The acquiring-video lock. Binding reuses it whole rather than
        // growing a second animation that means almost the same thing: rings
        // contracting onto an aircraft is exactly what a bind is, and the two
        // must not disagree about what the theme's colours mean.
        //
        // Defaults reproduce the full-screen acquiring behaviour exactly.
        //   scale      shrinks the whole figure (everything is sized off U)
        //   cy_frac    centre height, as a fraction of frustum_h
        //   text_scale captions only, so a small figure can keep big type
        //   head/sub   override the captions; null keeps ACQUIRING VIDEO and
        //              the live pipeline stage from lock_stage()
        //   clock      an alternative start timestamp, so a second user of
        //              this animation does not share lock_since_us_ and
        //              restart the acquiring screen mid-pass
        void draw_signal_lock(float frustum_w, float frustum_h, const float* mvp,
                              float fade, float scale = 1.0f, float cy_frac = 0.09f,
                              float text_scale = 1.0f,
                              const char* head_override = nullptr,
                              const char* sub_override = nullptr,
                              uint64_t* clock = nullptr,
                              uint64_t locked_at = 0);
        int  lock_stage(char* out, size_t out_len);
        uint64_t lock_since_us_     = 0;   // when this pass of the lock began
        uint64_t handshake_sent_us_ = 0;   // set by the source, read by lock_stage


        // --- CANOPY HUD (hud_canopy.cpp) ---
        // Everything the canopy layout draws, gathered at the one point in
        // render_frame() that already holds the snapshots. Passing a struct keeps
        // the signature from growing a parameter every time a slot is added,
        // and keeps the layout code out of the 5000-line render_frame().
        struct CanopyIn {
            float frustum_w = 0.0f, frustum_h = 0.0f;
            float overscan  = 0.0f;
            float s         = 1.0f;      // ui_scale
            hud_place::Edges place;      // where the HUD sits (ui/hud_place.hpp)
            // The picture's rectangle, GL pixels from the bottom left (the
            // clip in force as the canopy is drawn); 0 wide: none known. With
            // an inset the canopy is cut at the HUD's edges inside it.
            int clip_x = 0, clip_y = 0, clip_w = 0, clip_h = 0;
            // The panel matrices are handed over unfinished: the canopy needs
            // to insert its own in-plane slant between the model rotation and
            // the view, and the pivot for that slant is a canopy coordinate.
            const float* model_l = nullptr;
            const float* model_r = nullptr;
            const float* vp      = nullptr;   // view * projection (the left wing's: Frame::vp_l)
            const float* vp_r    = nullptr;   // the right wing's (Frame::vp_r); nullptr: vp
            const float* vp_of(bool left) const { return left || !vp_r ? vp : vp_r; }
            bool  video_active = false;
            bool  link_up      = false;
            // Right panel
            float range_norm = 0.0f;     // range left to fade, 0..1 (the VIDEO track, twelve blocks)
            float quality   = 0.0f;      // composite link health, 0..1
            int   link_warn = 0;         // 0 fine, 1 amber, 2 red (off the VIDEO track's blocks)
            int   dist_m    = -1;        // -1 = no ranging
            float snr_db    = -1.0f;     // the video link's SNR, dB (-1: no link)
            char  vtx_pwr[24] = {0};
            char  vrx_pwr[24] = {0};     // our radio's TX power as it pushes it, "" = not known
            int   link_freq_mhz = 0;     // 0 = unknown, do not show
            int   link_bw_idx = -1;      // the video link's bandwidth gear (gnd::bw_step_label), -1 = unknown
            // What the video link is actually delivering: the mode it is
            // sending, the bitrate it is spending on it, and how long a frame
            // takes to arrive. The three belong on one line because no one of
            // them means much alone - 18 Mbps is generous at 1080p60 and thin
            // at 1080p120.
            int   v_w = 0, v_h = 0, fps = 0;
            float mbps = 0.0f;
            float link_mbps = 0.0f;      // what the link carries at its MCS now (the radio's figure), 0 = unknown
            bool  have_lat = false;
            float lat_med_ms = 0.0f;
            // SPLIT: each slice of the picture on its own, top to bottom (0: none).
            int   lat_nslices = 0;
            float lat_slice_ms[kLatSlices] = {0, 0, 0, 0};
            bool  vtx_temp_valid = false;
            float vtx_temp_c = 0.0f;
            bool  vtx_camera_hot = false;   // its camera off for heat
            bool  vtx_fpvos = false;        // an fpvOS air unit (kestrel-air)
            // Live standby, not the TLV enable/disable setting - see
            // OSD::vtx_low_power and ar8030-power-and-standby-verified.md.
            bool  vtx_low_power = false;
            // Left panel
            BfTelem bf;
            float vrx_temp_c = 0.0f;
            // This goggle's own supply voltage, read from the baseband's ADC
            // (see Ar8030Link::vrx_volts). 0 = not read yet / unavailable,
            // and the HUD draws nothing rather than inventing a reading.
            float vrx_volts  = 0.0f;
            // The goggle's WiFi access point is on (SYSTEM > WiFi AP).
            bool  wifi_on    = false;
        };
        void draw_canopy_hud(const CanopyIn& in);
        // The canopy awake (osd.cpp), and the blades' names while a side is
        // being picked (hud_canopy.cpp), in the blades' own slanted space.
        // Only the frame and the panel matrices of `geo` are read.
        void draw_canopy_ui(int W, int H, const CanopyIn& geo);
        void draw_canopy_pick(const CanopyIn& in, float pick);

        // ---- a frame (render_frame, osd_frame.cpp) ----
        // What a frame takes once and works out once - the GL and the
        // matrices, the snapshot under osd_mutex, the video's state, the
        // link as measured - and each screen then draws from, in render_frame's
        // order. The screens are in their own files, each naming the fields
        // it reads at its top.
        struct Frame {
            int screen_w = 0, screen_h = 0;
            math::Mat4 projection, view, tmp;    // tmp: view * projection
            math::Mat4 model_c, model_l, model_r, model_hud_c;
            math::Mat4 mvp_c, mvp_l, mvp_r, mvp_hud_c;
            // view * projection, then each wing's move on the screen (HUD
            // Height, HUD Inset: canopy::place_shift); tmp itself at none.
            math::Mat4 vp_l, vp_r;
            math::Mat4 model_top, mvp_top;
            float hud_dx = 0.0f, hud_dy = 0.0f, hud_bank = 0.0f;   // the HUD's motion (Dynamic HUD)
            float frustum_h = 0.0f, frustum_w = 0.0f;
            float hud_margin_l = 0.02f, hud_margin_r = 0.02f, hud_margin_b = 0.02f;
            // Where the canopy sits (DISPLAY > HUD Height, HUD Inset; ui/hud_place.hpp):
            // its edges as fractions in from the screen's, and its frame in
            // frustum units - the screen's own at none. Only the wings (canopy,
            // ARENA, analog) are placed against these; the rest of the HUD stays.
            hud_place::Placement placement;
            hud_place::Edges edges;
            hud_place::World place;
            // The snapshot (frame_take).
            LatencyFrame last_latency_frame{};
            bool  have_latency_frame = false;
            float latency_median_ms = 0.0f;
            bool  have_latency_median = false;
            float latency_slice_ms[kLatSlices] = {};
            int   latency_nslices = 0;
            packets_stats link_stats_copy;
            uint32_t v_width = 0, v_height = 0;
            int   cur_fps = 0;
            float v_bw = 0.0f, lat_avg = 0.0f, lat_max = 0.0f;
            bool  slices_received = false;
            bool  menu_moving = false, is_menu_open = false;
            float s = 1.0f;                      // the UI scale
            bool  hud_panels = false, canopy_on = false, legacy_panels = false;
            bool  hud_verbose = false, legacy_verbose = false;
            CanopyIn canopy;                     // filled as the frame goes, drawn by draw_canopy
            gnd::LinkStats link_copy;
            // The palette.
            float cyan_r = 0.0f, cyan_g = 0.9f, cyan_b = 1.0f;
            float neon_r = 0.7f, neon_g = 1.0f, neon_b = 0.0f;
            float bg_r = 0.005f, bg_g = 0.015f, bg_b = 0.04f;   // deep midnight blue
            // The video (frame_video) and the lock (draw_backdrop).
            uint64_t now_us = 0;
            VideoState vs = VideoState::Background, prev_vs = VideoState::Background;
            float trans_t = 0.0f;
            bool  video_active = false;
            bool  seen_this_link = false;
            // The arena panels' layout (draw_arena_left).
            float panel_width = 0.0f, panel_height = 0.0f, slant_offset_x = 0.0f, slant_offset_y = 0.0f;
            float bx = 0.0f, rx = 0.0f, bg_bx = 0.0f, bg_rx = 0.0f, panel_bottom_y = 0.0f;
            float content_margin = 0.0f, bar_h_offset = 0.0f;
            // The link as measured (measure_link): the arena's and the canopy's.
            bool  connected = false;             // a good status in the last 3 s
            float dim = 1.0f;
            int   rung = -1;                     // the MCS rung (kMcsLadder), -1 none
            float snr_norm = 0.0f, quality = 0.0f;
            kestrel_ui::arena::View arena;       // what the arena panels say (draw_arena_left)
        };
        bool frame_begin(Frame& f);              // false: the gallery drew this frame
        void frame_take(Frame& f);
        void frame_timers();                     // the trials' reverts and the time zone, every frame
        void frame_video(Frame& f);
        void frame_wings(Frame& f);              // the side panels' matrices
        void measure_link(Frame& f);
        kestrel_ui::arena::View arena_view(Frame& f);   // hud_arena.cpp
        void air_pwr_text(const gnd::LinkStats& link, char* out, size_t n) const;
        void draw_backdrop(Frame& f);            // hud_idle.cpp
        void draw_idle_title(Frame& f);
        // The idle screen's label: the receiver ("HD", white) and its state
        // ("Ready", the theme's accent; a state in the quiet grey while it is
        // not ready).
        void idle_label(const char** word, const char** state, bool* ready) const;
        void draw_shade(Frame& f);               // hud_strip.cpp
        void draw_top_strip(Frame& f);
        void draw_resources(Frame& f);           // hud_strip.cpp
        void draw_link_edge(Frame& f);
        void draw_bind(Frame& f);                // hud_lock.cpp
        void draw_arena_left(Frame& f);          // hud_arena.cpp
        void draw_arena_right(Frame& f);
        void draw_canopy(Frame& f);              // hud_canopy.cpp
        void draw_analog_hud(Frame& f);          // ANALOG, HUD Style WINGS: signal and channel at the sides; hud_analog.cpp
        void draw_analog_canopy(const CanopyIn& in);   // ANALOG, HUD Style CANOPY: panels at the bottom; hud_canopy.cpp
        void draw_betaflight(Frame& f);          // hud_betaflight.cpp
        void draw_tricks(Frame& f);              // hud_tricks.cpp: the freestyle tricks' score
        void draw_menu(Frame& f);                // hud_menu.cpp
        // Video link warning level for this frame: 0 fine, 1 amber, 2 red.
        // Worse levels land at once; a better one has to hold before the
        // warning steps down, so a link hovering on a threshold does not
        // flash the screen edge.
        float link_edge_a_     = 0.0f;   // edge glow intensity, faded 0..1
        int   link_edge_shown_ = 0;      // level whose colour the glow wears
        canopy::EdgeBreath link_edge_breath_;   // the glow's breath, from the warning's start
        uint64_t link_edge_ts_ = 0;      // last glow update, for the fade
        // Repaint at ~30 Hz while the link is up or the glow is moving: frames
        // normally drive the repaint, and a stall - the thing being warned
        // about - is exactly when they stop.
        bool  link_watch_      = false;
        // The video link's warning (osd_frame.cpp), as every receiver judges it:
        // no hold, the blocks and their colour follow the link as it is.
        kestrel_ui::LinkWarning link_warning_{0, 3000000};
        uint64_t loop_start_us_ = 0;     // when the last frame began, for pacing
        // SYSTEM > Debug's figures: the HUD's frames (ui/frame_rate.hpp), counted by
        // run() on the OSD thread, and this box's CPU and memory
        // (ui/resources.hpp, on the monitor's own thread; no decoder or
        // encoder counts here), drawn top left by draw_resources().
        kestrel_ui::FrameRate frame_rate_;
        kestrel_ui::ResourceMonitor resources_;
        uint64_t resources_seen_ = 0;
        // test_set_resources(): the rate and readings drawn instead.
        std::optional<kestrel_ui::Resources> test_resources_;
        std::string test_rate_;
        // Render pacing (see OSD::run). An animation asked for another frame
        // (drawn 16.7 ms after the last one started, not at once); new MSP
        // data arrived (redrawn only if what the HUD shows from it changed).
        bool     anim_pending_ = false;
        uint32_t last_msp_ver_ = 0;
        std::atomic<uint64_t> last_msp_signal_us_{0};
        uint64_t next_render_interval_us();

        void run();

    public:
        // The parts it shows and sets (hud/parts.hpp), watched from the start,
        // before the radio runs; the display, what it draws with (its canvas)
        // and the layer its frames go to on it, made by the platform.
        OSD(const hud::Parts& parts, Settings& settings, std::shared_ptr<display::Display> dev_,
            std::unique_ptr<render::Canvas> canvas, std::unique_ptr<display::HudLayer> layer,
            int refresh_frequency_ms_, std::atomic<bool>* signal_stop, bool console_stats_ = false);
        ~OSD();
        void signal_render(prof::Wake why = prof::kWakeOther) override;

        void update_stats(int current_framerate, latency_stats stats) override;
        void add_latency_frame(LatencyFrame frame) override;
        void set_video_resolution(int w, int h) override;
          void set_slices_received(bool val);
          bool get_slices_received();
        // The Back button (and Esc on a keyboard). On the live picture it opens
        // the gallery; with the menu open it closes it, as M does.
        static constexpr int kKeyBack = 0x105;
        // A key from a keyboard or the evdev keys (WASD, arrows, Enter, M, Back).
        void handle_key(int key);
        // A key as every receiver's UI takes it (the front panel's, via
        // platform::NativePanel).
        void handle_key(kestrel_ui::Key k);
        // The low-battery alarm, as every receiver sounds it
        // (ui/battery_alarm.hpp): this box's supply, calibrated and judged by
        // HUD > Battery Type and Cells, and the quad's (its FC's batt_alert).
        // The tone the front buttons' thread plays now: 0 none, 1 low, 2 critical.
        int battery_alarm(uint64_t now_us);
        // ALERTS: the box has a beeper (the front panel's thread says so,
        // app/input.cpp), and whether a sound of `kind` (ui/beeps.hpp) is on.
        void set_has_beeper(bool on) { has_beeper_.store(on, std::memory_order_relaxed); }
        // Calibrate Screen's beep to play now (platform::PanelTone's value), -1 none.
        int take_cal_tone();
        bool beep_on(int kind);
        // The pairing window is not opened now: the quad is armed
        // (ui/bind_guard.hpp). The bind button's threads ask (app/input.cpp).
        bool bind_refused();
        // Back held 8 s (display/screen_rescue.hpp): the other of 720p60 and
        // 1080p60 saved as the screen's Screen Mode, for the restart the caller
        // then asks for. Its lines, 0 where it is refused: armed, the card
        // being formatted, Calibrate Screen running.
        int screen_rescue();
        // ALERTS > Startup Tone (UiPreferences::startup_beep).
        bool startup_beep();
        // DVR > Record on Arm's ask of the recorder, taken by the front
        // panel's thread (app/input.cpp), which records and beeps as REC does:
        // 0 nothing, 1 start, 2 stop `file` (only if it is still the one open).
        int take_rec_on_arm(std::string& file);
        // SYSTEM > RC Stick control (ui/stick_keys.hpp): the key the radio's sticks
        // press now. From the front panel's thread only, which takes it as a
        // button's (app/input.cpp). False: none.
        bool take_stick_key(kestrel_ui::Key& key, bool& repeat);
        void set_ui_scale(float v);
        void set_decoder_name(std::string name) { decoder_name = name; }
        // The screen in use (display/screen_id.h, "" if none) and the settings
        // key its mode is kept under: screen_mode_<ID>, or screen_mode.
        void set_screen(const std::string& id) { screen_id_ = id; }
        // This run's mode is on trial (screen_mode_try, main.cpp): the menu
        // opens on DISPLAY > Screen Mode to ask whether to keep it. Enter keeps
        // it; otherwise, or unseen on a black screen, it is dropped and the
        // app restarts in the screen's kept mode.
        void begin_screen_mode_confirm(const std::string& mode);
        std::string get_decoder_name() const { return decoder_name; }
        // The air unit takes the Max Bandwidth cap (kestrel-air with the feature).
        std::atomic<bool> air_max_bw_{false};
        kestrel_ui::RadioCaps radio_caps() const;

        void set_video_modes(std::vector<air::VideoMode> modes) { video_modes_ = std::move(modes); }
        // A mode the air unit runs: one its info lists, or its features give.
        bool video_mode_ok(int i) const {
            if (i < 0) return true;
            const uint32_t need = i < (int)video_modes_.size() ? video_modes_[i].need : 0;
            return air::video_mode_offered(air_modes_said_.load(), air_modes_.load(), air_feat_.load(), i, need);
        }
        int get_drift_request() { int d = drift_request; drift_request = 0; return d; }
    private:
        // ---- the menu on the model every receiver shares (ui/, osd_ui.cpp) ----
        kestrel_ui::Model ui_;
        kestrel_ui::Controller ui_ctl_{ui_};
        uint64_t ui_refreshed_us_ = 0;            // ui_update's last, while the menu is drawn
        std::unique_ptr<kestrel_ui::ReceiverControls> ui_rc_;
        size_t ui_rc_modes_ = 0;                  // the video modes ui_rc_ was made with
        // The model's backend from this receiver now: the shared controls,
        // this receiver's own rows, its caps and the UI's preferences.
        void ui_update(uint64_t now);
        // A change to a row (Controller::apply_receiver), and the UI's
        // preferences taken and saved (Controller::save_preferences).
        std::string ui_apply(const std::string& id, int value);
        void ui_save(const kestrel_ui::UiPreferences& p);
        // This receiver's own rows (osd_menu_rows.cpp): each as a control, and
        // a change to one (false: not one of them). A player to start or stop
        // is left for whoever holds osd_mutex to do once it is let go.
        void ui_own_controls(kestrel_ui::BackendState& b);
        bool ui_own_apply(const std::string& id, int value);
        // The id of the row under the cursor ("" none).
        std::string ui_selected_id();
        bool ui_player_start_ = false, ui_player_stop_ = false;
        // A key into the model (and the menu: lines the bench's menu walker reads).
        void ui_key(kestrel_ui::Key k);
        // The model's menu into the fields the canopy's motion and the rest of
        // the OSD read (menu_open, ui_stage_, ui_side_, menu_tab, menu_index,
        // menu_focus), and what the OSD changed itself back into the model
        // (closed on arming, opened by --menu or a screen mode's question).
        void ui_to_osd();
        void ui_from_osd();
        // The menu woken: what it shows read in again from what is in force.
        void menu_seed_on_open();
        // ---- the parts, as the HUD reads them (watched in the constructor) ----
        // Our radio, the air unit's radio, its encoder, the unit itself and its
        // camera wake the HUD when they change; our radio's scans and video
        // rate each wake it; the air radio's resends, every one, wake no one
        // (the stats screen's history, kept here); the timing is read when drawn.
        hud::Parts parts_;
        // The FC serial bridge: the radio thread only queues it, and drain_msp()
        // parses it here on the OSD thread - OSD work on the latency-critical
        // video path was both wrong by design and correlated with a SIGSEGV in
        // the renderer's frame queue. A chunk can start the FC's screen over
        // (a new link, another aircraft), in order with the bytes. Woken when
        // it goes from empty to not; taken at most every 33 ms.
        void drain_msp();
        uint64_t radio_drops_seen_ = 0;               // what the queues dropped, as last logged
        // The versions sync_radio() last took, and the last ones drawn: the
        // link's parts (our radio, the air radio, the encoder) or the air
        // unit's (the unit, its camera) have something to show when they differ.
        uint32_t radio_synced_ = 0, air_synced_ = 0, radio_drawn_ = 0, air_drawn_ = 0;
        bool radio_changed() const { return radio_synced_ != radio_drawn_ || air_synced_ != air_drawn_; }
        // The air unit and its radio as the frame shows them (under
        // osd_mutex), and the reports the menu has followed (follow_air).
        air::UnitState air_unit_;
        air::RadioState air_radio_;
        air::CameraState camera_seen_;
        uint32_t standby_seen_n_ = 0, levels_seen_n_ = 0;
        void follow_air(const air::CameraState& c);
        std::deque<StatsResend> resend_hist_;        // the last 16384, oldest first
        // TX power as the radios last said it, dBm (0: not known): kept by
        // sync_radio(), read without a lock (the renderer's samples too).
        std::atomic<int> air_live_dbm_{0}, gnd_live_dbm_{0};
        int air_live_dbm() const { return air_live_dbm_.load(std::memory_order_relaxed); }
        int gnd_live_dbm() const { return gnd_live_dbm_.load(std::memory_order_relaxed); }
        // Under osd_mutex: what the radio published since - its link and air
        // unit figures into osd_vars and the fields the HUD draws, the air
        // unit's settings into the menu - and the renderer's latency samples,
        // before anything reads them.
        void sync_radio();
        void apply_chan_scan(const gnd::ScanSample& sc);
        void log_csv_row();                        // a link CSV row, each second (under osd_mutex)
        void* csv_fp = nullptr;                    // FILE* for /tmp/kestrel-adapt.csv (lazy-opened)
    public:
        bool video_decoding();   // decoded FPV frame within the last 1.5s
    public:
        void set_dvr(std::shared_ptr<DVR> dvr_, bool dvr_screen_);
        bool is_dvr_screen_enabled() { return dvr_screen; }

        void stop();
        // Called by renderer thread every time a FPV frame is successfully flipped.
        void notify_video_frame(bool is_keyframe = false) override;

        static void* run_thread(void* arg) {
            static_cast<OSD*>(arg)->run();
            return nullptr;
        }

        // Frames drawn off the goggle (tools/test/hud_shot), on a thread that
        // is not run()'s: the GL run() sets up, one frame as run() draws it,
        // and each frame's pixels looked at before it goes to the display (the
        // hook reads them, glReadPixels).
        // The recording's HUD overlay track filled while given one (nullptr:
        // none; returns once the HUD's thread has let go of the last).
        void set_overlay(overlay::Encoder* encoder);   // hud/osd_overlay.cpp
        // Tests: off, every frame redraws the layers (as a frame-by-frame
        // comparison with the screen needs); on, as a recording has it.
        void set_overlay_paced(bool on);
    private:
        friend class HudOverlay;
        void capture_overlay(Frame& f);
        std::unique_ptr<HudOverlay, HudOverlayFree> overlay_{hud_overlay_new()};
    public:
        // The canopy's fast readings' hold (canopy::FigureHold); 0 none: the UI
        // simulator, whose scenes set their readings at the shot.
        void set_figure_hold_us(uint64_t us) { canopy_hold_.set_hold_us(us); }
        void test_init();
        void test_frame();
        void set_frame_hook(std::function<void(int w, int h)> fn) { frame_hook_ = std::move(fn); }
        // Its preferences taken whole, as the menu takes them, with no saving
        // and nothing they set going (the card's logs).
        void test_take_prefs(const kestrel_ui::UiPreferences& p) { prefs_take(p); }
        // DVR > USB Storage in a state of the simulator's (its helper's status line).
        void test_usb_storage(const std::string& line) {
            pthread_mutex_lock(&osd_mutex); usb_storage_.test_status(line); pthread_mutex_unlock(&osd_mutex);
        }
        // The renderer's measured picture rate (update_stats), for tools with no
        // renderer.
        void test_set_framerate(int fps) { osd_vars.current_framerate = fps; }
        // SYSTEM > Debug's figures, fixed (the UI simulator's), not measured.
        void test_set_resources(const std::string& rate, const kestrel_ui::Resources& r) {
            test_rate_ = rate; test_resources_ = r;
        }
        // The latency history forgotten: the next scene's figures alone.
        void test_clear_latency() { osd_vars.latency_ring.clear(); }
        // The flight controller's figures as given (nullptr: its own again).
        void test_set_telem(const BfTelem* t) { msp_osd.test_set_telem(t); }
        // The flight controller's screen and what was read off it gone, as
        // when an aircraft goes away - nothing heard by it.
        void test_reset_fc_screen() { msp_osd.reset_screen(); }
        void test_freeze_telem() { msp_osd.test_freeze_telem(); }
        void test_silence_telem() { msp_osd.test_silence_telem(); }
        // This box's own temperature and supply, in place of its readers'.
        void test_set_local(float temp_c, float volts) {
            test_local_ = true;
            vrx_temp_md_ = (int)(temp_c * 1000.0f); vrx_temp_cached_ = temp_c; vrx_volts_cached_ = volts;
        }

    
};

#endif
