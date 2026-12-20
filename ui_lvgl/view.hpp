#pragma once
#include "ui/model.hpp"
#include "ui/controller.hpp"
#include "hud_source.hpp"
#include "perspective_text.hpp"
#include "idle_scene.hpp"
#include "betaflight.hpp"
#include "lvgl.h"
#include <string>
#include <vector>
#include <optional>
#include <map>
#include <list>
#include <utility>

#include "ui/overlay_player.hpp"
#include <array>

namespace overlay { class Encoder; }
namespace kestrel_ui {
// HUD > Trick Score's layout pass (view_tricks.cpp): where a thing would be drawn, and a hash of
// what it is - the same in two frames, it need not be painted again.
struct TrickMark { lv_area_t area; uint64_t what; };
class View {
public:
    View(const Controller& controller, int width, int height, const std::string& assets, HudSource* hud = nullptr);
    ~View();
    void update(uint64_t now);
    size_t text_cache_bytes() const { return text_.cached_bytes() + hud_->cache_bytes(); }
    uint64_t text_rasterizations() const { return text_.rasterizations() + hud_->rasters(); }
    bool animating() const { return animating_; }
    uint64_t menu_snapshots() const { return menu_snapshot_count_; }
    bool betaflight_available() const { return bf_.available(); }
    // DISPLAY > UI Scaling, as the VRX Pro's draw_canopy_ui takes it: one
    // unit, a 1080p pixel times the scale, that every flat size is drawn in.
    float unit() const { return height_ / 1080.0f * ui_scale_; }
    float ui_scale() const { return ui_scale_; }
    // The picker labels' band, at the scale: they sit over the blades.
    lv_area_t picker_band() const;
    // How far the idle wordmark and "Ready" are moved across, in pixels.
    int title_dx() const { return title_dx_; }
    // The recording's HUD overlay track (ui/overlay_track.hpp): while one is
    // set - the recorder recording - each update() gives it what the recorded
    // layers changed (view_overlay.cpp). nullptr: not recording.
    void set_overlay(overlay::Encoder* encoder);
    // Microseconds update() spent capturing for it, since the last take.
    uint64_t take_overlay_us() { return std::exchange(overlay_us_, 0); }
    int edge_opacity() const { return edge_opacity_; }   // the link glow's applied opacity, of 255
    // The playing recording's HUD from its overlay track (view_replay_overlay.cpp):
    // drawn in GalleryPlayback while the backend says the clip has one
    // (playback_overlay) and the HUD is on. nullptr: none.
    void set_replay_overlay(overlay::Player* player) { replay_player_ = player; }
private:
    overlay::Player* replay_player_ = nullptr;
    lv_obj_t* replay_obj_ = nullptr;
    std::vector<overlay::Player::Shown> replay_shown_;
    std::array<lv_image_dsc_t, 256> replay_images_{};
    std::array<uint32_t, 256> replay_versions_{};
    // A tinted layer (the link warning's white mask) drawn as the live View
    // draws its rails: an A8 mask recoloured - an ARGB image recoloured comes
    // out a unit off.
    std::array<std::vector<uint8_t>, 256> replay_alpha_{};
    bool replay_on_ = false;
    void update_replay_overlay();
    void draw_replay_overlay(lv_layer_t* layer);
    const Controller& controller_;
    const Model& model_;
    std::unique_ptr<HudSource> owned_hud_;
    HudSource* hud_ = nullptr;
    hud_ipc::Layout hud_layout_;
    uint64_t hud_revision_ = 0;
    std::vector<lv_obj_t*> hud_objects_;
    std::optional<Model> menu_preview_;
    std::optional<Model> menu_cached_model_;
    int width_, height_;
    PerspectiveText text_;
    IdleScene idle_;
    BetaflightOsd bf_;
    lv_obj_t* bf_object_=nullptr;
    lv_obj_t* fps_object_=nullptr;
    // A question in the middle of the screen (ui/prompt.hpp), over everything.
    lv_obj_t* prompt_object_=nullptr;
    Prompt prompt_shown_;
    int prompt_theme_=-1;
    // SYSTEM > Debug's figures, as drawn, and what it was made from.
    std::vector<ResourceLine> resource_lines_;
    bool res_on_=false, res_rec_=false;
    std::string res_rate_;
    Resources res_figures_;
    std::array<int,2> motion_offset_{};
    // The canopy awake and a side being picked (canopy::ease_to): the picker's
    // names fade in with wake_, and each blade lifts or sinks by lift_ (its
    // HUD wing and its names together, lift_px_ pixels up).
    float wake_ = 0;
    std::array<float,2> lift_{};
    std::array<int,2> lift_px_{};
    // HUD > Trick Score (view_tricks.cpp): one object over the picture, three areas of it - the
    // score band, the popup band, the card - drawn while they show something, and in them what
    // changed from one frame to the next repainted (trick_marks_: the last frame's layout).
    lv_obj_t* tricks_obj_=nullptr;
    std::array<std::string,3> trick_keys_;
    std::array<lv_area_t,3> trick_areas_{};
    std::vector<TrickMark> trick_marks_;
    TrickState trick_shown_;   // the tricks as last repainted: what draw_tricks draws
    bool hidden_tricks_=true;
    void update_tricks(uint64_t now);
    void draw_tricks(lv_layer_t* layer);
    void trick_text(lv_layer_t* layer, const std::string& s, float x, float baseline, float px, int align,
                    const float* c, float a, const float* glow = nullptr, float glow_a = 0.0f);
    void trick_number(lv_layer_t* layer, const std::string& s, float x, float baseline, float px, int align,
                      const float* c, float a, const float* glow = nullptr, float glow_a = 0.0f);
    // HUD > Trick Library (view_tricks.cpp): a page over everything but the gallery.
    lv_obj_t* library_obj_=nullptr;
    bool library_shown_=false;
    std::string library_sig_;
    uint64_t library_now_=0;
    lv_area_t library_stage_{}, library_sticks_{};
    void update_library(uint64_t now);
    void draw_library(lv_layer_t* layer);
    // HUD > Stats (view_stats.cpp): a page over everything but the gallery; its
    // figures repainted twice a second, its charts at each new view.
    lv_obj_t* stats_obj_=nullptr;
    bool stats_shown_=false;
    uint64_t stats_revision_=0, stats_full_us_=0;
    int stats_theme_=-1;
    std::shared_ptr<const StatsView> stats_view_, stats_figures_;
    void update_stats(uint64_t now);
    void draw_stats(lv_layer_t* layer);
    struct Picture;
    void draw_stats_page(lv_layer_t* layer, const StatsView* view, const StatsView* figures, float bx, float by, float bw,
                         float bh, const Picture* live);
    lv_obj_t* gallery_=nullptr;
    std::string gallery_signature_;
    // The strip's pictures as LVGL images: the recordings' previews by name
    // (the tiles near the screen, at most five) and the live tile's.
    struct Picture { std::shared_ptr<const media::Thumbnail> image; lv_image_dsc_t dsc{}; };
    std::map<std::string, Picture> thumbnails_;
    Picture live_picture_;
    // The STATS tile's still: the view the strip opened with, and the live
    // picture as it was then (the first one, if none had come yet).
    std::shared_ptr<const StatsView> stats_tile_view_;
    Picture stats_tile_live_;
    static void set_picture(Picture& p, std::shared_ptr<const media::Thumbnail> image, bool opaque = false);
    // The strip's pictures scaled once to the size they are drawn at, opaque:
    // a scaled draw is a transform per pixel (the live tile cost the
    // SteadyDigital ~230 ms of a 340 ms redraw), a copy a fraction of that.
    // Those no redraw used since the last update() go then. A list: one is
    // added from inside a draw callback, while LVGL may still hold earlier
    // ones' pictures, which a growing vector would move.
    struct Scaled { std::shared_ptr<const media::Thumbnail> from; int w = 0, h = 0; Picture pic; bool used = false; };
    std::list<Scaled> scaled_;
    bool scaled_drawn_ = false;
    const Picture& scaled_picture(const Picture& p, int w, int h, bool drawing = true);
    // The selected tile's neighbours, scaled ahead to the size they take
    // when selected, so that a key draws them as they are.
    void prescale_neighbours();
    int prescaled_for_ = -1;   // the selection the neighbours were scaled for
    void drop_scaled(bool all);
    void draw_strip(lv_layer_t* layer);
    bool old_status_ = false;
    VideoReveal::State old_reveal_ = VideoReveal::State::Background;
    uint64_t now_ = 0;
    Telemetry presented_;
    bool initialized_ = false, old_fresh_ = false, old_valid_ = false;
    bool old_flight_fresh_ = false;
    uint64_t flight_version_ = 0;
    int old_theme_ = -1, old_selected_ = -1, old_tab_ = -1;
    uint64_t menu_version_ = 0;
    uint64_t rejected_inputs_ = 0;
    bool old_hud_visible_ = true;
    int active_menu_side_ = 0;
    bool old_menu_ = false;
    float menu_progress_ = 0;
    // The wordmark and "Ready" aside while a blade is unfolded (0..1, linear),
    // toward the side away from it; title_dx_ is the move in pixels.
    float title_open_ = 0;
    int title_side_ = 0, title_dx_ = 0;
    // Where the picker labels were painted, per side (x1 > x2: not yet known).
    std::array<lv_area_t,2> picker_text_{{{1,1,0,0},{1,1,0,0}}};
    // While the blade moves, nothing is drawn
    // below its ground in most of it (no artwork, OSD or HUD region): there
    // the ground is stored, without reading the screen.
    std::array<lv_area_t,2> solid_{};
    int solids_ = 0;
    uint32_t solid_argb_ = 0;
    void plan_solid_ground();
    bool store_solid_ground(lv_layer_t* layer);
    bool hud_drawn_at(size_t region) const;
    // As hud_drawn_at, without the menu: the recording keeps a wing an
    // unfolded blade covers (the menu is not recorded).
    bool hud_recorded_at(size_t region) const;
    void draw_idle(lv_layer_t* layer);
    bool animating_ = false;
    bool capturing_menu_ = false;
    bool menu_damage_applied_ = false;
    lv_draw_buf_t* menu_snapshot_ = nullptr;
    std::string menu_snapshot_signature_;
    uint64_t menu_snapshot_count_ = 0;
    uint64_t menu_snapshot_checked_us_ = 0;
    uint64_t last_tick_ = 0;
    lv_obj_t* channel_ = nullptr;
    lv_obj_t* clock_ = nullptr;
    // The idle status word ("Ready" / live binding state) over the idle artwork.
    lv_obj_t* status_ = nullptr;
    bool old_status_ready_ = false;
    int old_bind_state_ = 0, old_bind_secs_ = 0;
    std::string clock_text_;
    std::array<lv_obj_t*,2> edge_objects_{};
    std::array<std::vector<uint8_t>,2> edge_pixels_;
    std::array<lv_image_dsc_t,2> edge_images_{};
    float edge_fade_ = 0;
    int edge_level_ = 0, edge_opacity_ = 0;
    int edge_warning_ = 0; bool edge_pulse_valid_ = false;
    float edge_pulse_ = 1; uint64_t edge_pulse_us_ = 0;   // the breath as last read (30 Hz)
    canopy::EdgeBreath edge_breath_;   // the glow's breath, from the warning's start
    void draw_edge(lv_layer_t*, int side);
    uint64_t channel_revision_ = 0;
    bool old_channel_ = false;
    lv_obj_t *screen_ = nullptr, *menu_ = nullptr, *picker_ = nullptr, *idle_object_ = nullptr;
    lv_obj_t *capture_screen_=nullptr,*menu_capture_=nullptr;
    struct MenuLayout {
        float u,help_y;
        // In pixels unrounded, as the VRX Pro lays out its menu (hud/hud_menu.cpp):
        // whole pixels made each row a fraction short, and the rows ran up.
        float pad,row_h,list_top,extra;
        int start,visible;
        std::vector<MenuRow> rows;
        std::vector<std::string> help_lines;
        // Each row's height, and a list row's lines (AIR UNIT > CAPABILITIES,
        // wrapped as on the VRX Pro): a row of them is as tall as they need.
        std::vector<float> heights;
        std::vector<std::vector<std::string>> wrapped;
        // Each help line's colour: 0 the help, 1 a pending change (accent),
        // 2 the row's warning (amber), as the VRX Pro colours them.
        std::vector<int> help_kinds;
        float top(int i) const { float y = list_top; for (int r = start; r < i; ++r) y += heights[r]; return y; }
    };
    std::optional<MenuLayout> menu_cached_layout_;
    const MenuLayout* capture_layout_=nullptr;
    // The layout of the frame being drawn. LVGL draws the blade once per
    // damaged area between two updates; lay it out once.
    struct FrameLayout { const Model* model; int width, height; MenuLayout layout; };
    std::optional<FrameLayout> frame_layout_;
    MenuLayout menu_layout(const Model&,int width,int height) const;
    void sync_hud_objects();
    void draw_hud(lv_layer_t* layer, size_t region);
    void draw_menu(lv_layer_t* layer);
    lv_area_t menu_reveal(float progress) const;
    void draw_picker(lv_layer_t* layer);
    void warm_menu_text(bool open_and_still);
    bool picker_warmed_ = false;
    std::string warmed_for_;     // side:tab:theme:scale whose neighbours warm_tabs_ holds
    std::vector<int> warm_tabs_; // tabs still to render ahead
    void draw_channel(lv_layer_t* layer);
    void draw_status(lv_layer_t* layer);
    void draw_prompt(lv_layer_t* layer);
    float ui_scale_ = 1;
    int applied_scale_ = 0;
    // Where the canopy sits (DISPLAY > HUD Height, HUD Inset; ui/hud_place.hpp),
    // as applied: the picker's names over its blades follow it. Nothing else
    // here moves with it (the clock, the resources, the edge rails, the trick
    // score, the Betaflight OSD stay where they are).
    hud_place::Placement applied_place_;
    hud_place::Edges place_;
    // Moves and sizes the objects whose extent follows the scale, and
    // repaints the screen once, when it or the canopy's place changes.
    void apply_scale();
    // px, or smaller where text would be wider than width.
    float fit(const std::string& text, float px, float width) const;
    void draw_gallery(lv_layer_t* layer);
    void prepare_menu_snapshot();
    void drop_menu_snapshot();
    static void draw_event(lv_event_t* event);
    void draw_clock(lv_layer_t* layer);
    void draw_resources(lv_layer_t* layer);
    // The overlay track's capture (view_overlay.cpp). Layers: the HUD
    // regions by index (0-7), the warning strips (8, 9), Betaflight's OSD (10),
    // the clock (11). What the track holds of each, to send only changes.
    struct OverlayLayer {
        bool known = false, had_image = false;
        bool pending = false;   // defined while not shown: its image goes with the sample that shows it
        lv_obj_t* object = nullptr;
        uint8_t z = 0;
        int x = 0, y = 0, w = 0, h = 0, dx = 0, dy = 0, opa = 255, visible = 1;
        uint32_t tint = 0xffffff;
    };
    overlay::Encoder* overlay_ = nullptr;
    std::array<OverlayLayer, 12> overlay_layers_{};
    std::array<uint16_t,1060> overlay_bf_grid_{};
    std::array<std::array<int,2>,20> overlay_bf_span_{};   // each OSD row's drawn columns in the track [x1, x2)
    std::string overlay_clock_;
    int overlay_theme_ = -1;
    uint64_t overlay_hud_revision_ = 0, overlay_us_ = 0;
    lv_obj_t* overlay_capture_ = nullptr;
    std::vector<uint32_t> overlay_pixels_;   // the band capture_overlay draws into (view_overlay.cpp)
    int overlay_drawing_ = 0;   // what overlay_capture_ draws: 1 the OSD, 2 the clock
    void capture_overlay();
    bool overlay_snapshot(int what, int x, int y, int w, int h, std::vector<uint32_t>& out);
public:
    // --profile: microseconds spent drawing idle art, HUD, picker and the
    // rest, since the last take.
    std::array<uint64_t, 4> take_draw_us() { auto t = draw_us_; draw_us_ = {}; return t; }
private:
    std::array<uint64_t, 4> draw_us_{};
};
} // namespace kestrel_ui
