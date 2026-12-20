#include "view.hpp"
#include "base/edge_rail.hpp"
#include "argb_blend.h"
#include "src/draw/lv_draw_private.h"
#include "ui/hud_theme.hpp"
#include "ui/channel_page.hpp"
#include "ui/clock.hpp"
#include "ui/text_wrap.hpp"
#include "system/gnd/radio.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <sstream>
#ifdef __aarch64__
#include <arm_neon.h>
#endif

namespace kestrel_ui {
namespace {
constexpr float kListText = 20;   // a menu value's size, and a wrapped list's, at scale 1
lv_color_t color(const float* rgb) { return lv_color_make(uint8_t(rgb[0] * 255), uint8_t(rgb[1] * 255), uint8_t(rgb[2] * 255)); }
lv_opa_t opacity(float v) { return lv_opa_t(std::clamp(v * 255, 0.0f, 255.0f)); }
int equal_prefix(const uint32_t* a,const uint32_t* b,int width) {
    int x=0;
#ifdef __aarch64__
    for(;x+16<=width;x+=16) {
        auto different=vorrq_u32(veorq_u32(vld1q_u32(a+x),vld1q_u32(b+x)),veorq_u32(vld1q_u32(a+x+4),vld1q_u32(b+x+4)));
        different=vorrq_u32(different,vorrq_u32(veorq_u32(vld1q_u32(a+x+8),vld1q_u32(b+x+8)),veorq_u32(vld1q_u32(a+x+12),vld1q_u32(b+x+12))));
        if(vmaxvq_u32(different))break;
    }
#endif
    while(x<width && a[x]==b[x])++x;
    return x;
}
void hidden(lv_obj_t* object, bool hide) {
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN) == hide) return;
    if (hide) lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
}
bool intersect(lv_area_t& out, const lv_area_t& a, const lv_area_t& b) {
    out = {std::max(a.x1, b.x1), std::max(a.y1, b.y1), std::min(a.x2, b.x2), std::min(a.y2, b.y2)};
    return out.x1 <= out.x2 && out.y1 <= out.y2;
}
// The parts of r outside n row bands that span the same columns, top to bottom.
int carve(const lv_area_t& r, const lv_area_t* bands, int n, lv_area_t* out) {
    int k = 0;
    auto add = [&](int x1, int y1, int x2, int y2) { if (x1 <= x2 && y1 <= y2) out[k++] = {x1, y1, x2, y2}; };
    const int bx1 = bands[0].x1, bx2 = bands[0].x2;
    add(r.x1, r.y1, std::min(r.x2, bx1 - 1), r.y2);
    add(std::max(r.x1, bx2 + 1), r.y1, r.x2, r.y2);
    const int x1 = std::max(r.x1, bx1), x2 = std::min(r.x2, bx2);
    int y = r.y1;
    for (int i = 0; i < n; ++i) { add(x1, y, x2, std::min(r.y2, bands[i].y1 - 1)); y = std::max(y, bands[i].y2 + 1); }
    add(x1, y, x2, r.y2);
    return k;
}
// Splits r into pieces that each lie wholly inside or wholly outside every one
// of n (at most 16) areas: fn(piece, mask), bit i set inside areas[i].
template <class F> void split(const lv_area_t& r, const lv_area_t* areas, int n, F&& fn) {
    int ys[34], ny = 0, xs[34];
    ys[ny++] = r.y1; ys[ny++] = r.y2 + 1;
    for (int i = 0; i < n; ++i) for (int y : {areas[i].y1, areas[i].y2 + 1}) if (y > r.y1 && y <= r.y2) ys[ny++] = y;
    std::sort(ys, ys + ny); ny = int(std::unique(ys, ys + ny) - ys);
    for (int b = 0; b + 1 < ny; ++b) {
        // Every area covers the whole band or none of it.
        const int y1 = ys[b], y2 = ys[b + 1] - 1;
        unsigned band = 0; int nx = 0;
        xs[nx++] = r.x1; xs[nx++] = r.x2 + 1;
        for (int i = 0; i < n; ++i) {
            if (areas[i].y1 > y1 || areas[i].y2 < y2 || areas[i].x1 > r.x2 || areas[i].x2 < r.x1) continue;
            band |= 1u << i;
            for (int x : {areas[i].x1, areas[i].x2 + 1}) if (x > r.x1 && x <= r.x2) xs[nx++] = x;
        }
        std::sort(xs, xs + nx); nx = int(std::unique(xs, xs + nx) - xs);
        for (int s = 0; s + 1 < nx; ++s) {
            const lv_area_t piece{xs[s], y1, xs[s + 1] - 1, y2};
            unsigned mask = 0;
            for (int i = 0; i < n; ++i) if ((band >> i & 1) && areas[i].x1 <= piece.x1 && areas[i].x2 >= piece.x2) mask |= 1u << i;
            fn(piece, mask);
        }
    }
}
// The picker's labels over the blades: the state line, then the tab names.
constexpr const char* picker_labels[2][2] = {{"<  GROUND UNIT", "HUD   DISPLAY   DVR   SYSTEM"},
                                             {"AIR UNIT  >", "VIDEO   RADIO   SERIAL   INFO"}};
void rect(lv_layer_t* layer, int x, int y, int w, int h, const float* rgb, float alpha, int border = 0) {
    if (!layer) return;   // warming the text cache (View::warm_menu_text): text only
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = color(rgb); d.bg_opa = border ? lv_opa_t(0) : opacity(alpha);
    d.border_color = color(rgb); d.border_opa = border ? opacity(alpha) : lv_opa_t(0); d.border_width = border;
    lv_area_t a{x, y, x + w - 1, y + h - 1};
    lv_draw_rect(layer, &d, &a);
}
}
View::View(const Controller& controller, int w, int h, const std::string& assets, HudSource* hud)
    : controller_(controller), model_(controller.model()), hud_(hud), width_(w), height_(h), text_(assets + "/canopy-font.kuf", w, h, 1024 * 1024, 160), idle_(assets, w, h), bf_(assets+"/betaflight.kui", w, h) {
    if (!hud_) { owned_hud_ = std::make_unique<InlineHud>(w, h, assets); hud_ = owned_hud_.get(); }
    screen_ = lv_screen_active();
    lv_obj_remove_style_all(screen_);
    lv_obj_set_style_bg_opa(screen_, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(screen_, LV_OBJ_FLAG_SCROLLABLE);
    idle_object_ = lv_obj_create(screen_);
    lv_obj_remove_style_all(idle_object_); lv_obj_set_size(idle_object_, w, h);
    lv_obj_remove_flag(idle_object_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(idle_object_, draw_event, LV_EVENT_DRAW_MAIN, this);
    // Bake native-size alpha strips once, in the rails' shape (base/edge_rail.hpp,
    // as the VRX Pro draws them). Pulsing changes only their opacity; it
    // neither regenerates glyphs nor asks the HUD worker to redraw wings.
    const int depth = int(std::lround(h * edge_rail::kDepth));
    std::vector<float> across(w);
    for (int x = 0; x < w; ++x) across[x] = edge_rail::along((x + 0.5f) / w);
    for (int side = 0; side < 2; ++side) {
        auto& pixels = edge_pixels_[side]; pixels.resize(size_t(w) * depth);
        for (int y = 0; y < depth; ++y) {
            const float down = edge_rail::down((side ? depth - 1 - y + 0.5f : y + 0.5f) / depth);
            for (int x = 0; x < w; ++x) pixels[size_t(y) * w + x] = uint8_t(std::lround(255 * down * across[x]));
        }
        auto& image = edge_images_[side]; image.header.magic = LV_IMAGE_HEADER_MAGIC;
        image.header.cf = LV_COLOR_FORMAT_A8; image.header.w = w; image.header.h = depth;
        image.header.stride = w; image.data_size = pixels.size(); image.data = pixels.data();
        auto* object = edge_objects_[side] = lv_obj_create(screen_);
        lv_obj_remove_style_all(object); lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(object, 0, side ? h-depth : 0); lv_obj_set_size(object, w, depth);
        lv_obj_add_event_cb(object, draw_event, LV_EVENT_DRAW_MAIN, this);
    }
    picker_ = lv_obj_create(screen_);
    lv_obj_remove_style_all(picker_);
    // Only the two label rows live here (picker_band). Hiding a full-height
    // picker used to invalidate/redraw both complete HUD wings at every
    // open/fold keyframe. Placed, as the others below, by apply_scale().
    lv_obj_remove_flag(picker_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(picker_, draw_event, LV_EVENT_DRAW_MAIN, this);
    lv_obj_add_flag(picker_, LV_OBJ_FLAG_HIDDEN);
    menu_ = lv_obj_create(screen_);
    lv_obj_remove_style_all(menu_);
    lv_obj_set_size(menu_, int(std::lround(w * 0.34f)), h);
    lv_obj_remove_flag(menu_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(menu_, draw_event, LV_EVENT_DRAW_MAIN, this);
    lv_obj_add_flag(menu_, LV_OBJ_FLAG_HIDDEN);
    sync_hud_objects();
    channel_=lv_obj_create(screen_);
    lv_obj_remove_style_all(channel_);
    lv_obj_remove_flag(channel_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(channel_,draw_event,LV_EVENT_DRAW_MAIN,this);
    lv_obj_add_flag(channel_,LV_OBJ_FLAG_HIDDEN);
    // The idle status word ("Ready", or the live binding state) over the idle
    // artwork, where the artwork used to bake "Ready".
    status_=lv_obj_create(screen_);
    lv_obj_remove_style_all(status_);
    lv_obj_remove_flag(status_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(status_,draw_event,LV_EVENT_DRAW_MAIN,this);
    lv_obj_add_flag(status_,LV_OBJ_FLAG_HIDDEN);
    clock_=lv_obj_create(screen_);
    lv_obj_remove_style_all(clock_);
    lv_obj_remove_flag(clock_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(clock_,draw_event,LV_EVENT_DRAW_MAIN,this);
    bf_object_=lv_obj_create(screen_);lv_obj_remove_style_all(bf_object_);
    lv_obj_set_size(bf_object_,w,h);lv_obj_remove_flag(bf_object_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(bf_object_,draw_event,LV_EVENT_DRAW_MAIN,this);
    lv_obj_move_to_index(bf_object_,1);
    // A played recording's HUD (its overlay track): where the live HUD and the
    // Betaflight OSD are, which play no recording's.
    replay_obj_=lv_obj_create(screen_);lv_obj_remove_style_all(replay_obj_);
    lv_obj_set_size(replay_obj_,w,h);lv_obj_remove_flag(replay_obj_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(replay_obj_,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(replay_obj_,draw_event,LV_EVENT_DRAW_MAIN,this);
    lv_obj_add_flag(replay_obj_,LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(replay_obj_,2);
    // The freestyle tricks: over the HUD and the menu (hidden while it is open), under the gallery.
    tricks_obj_=lv_obj_create(screen_);lv_obj_remove_style_all(tricks_obj_);
    lv_obj_set_size(tricks_obj_,w,h);lv_obj_remove_flag(tricks_obj_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(tricks_obj_,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tricks_obj_,draw_event,LV_EVENT_DRAW_MAIN,this);
    library_obj_=lv_obj_create(screen_);lv_obj_remove_style_all(library_obj_);
    lv_obj_set_size(library_obj_,w,h);lv_obj_remove_flag(library_obj_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(library_obj_,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(library_obj_,draw_event,LV_EVENT_DRAW_MAIN,this);
    lv_obj_add_flag(library_obj_,LV_OBJ_FLAG_HIDDEN);
    stats_obj_=lv_obj_create(screen_);lv_obj_remove_style_all(stats_obj_);
    lv_obj_set_size(stats_obj_,w,h);lv_obj_remove_flag(stats_obj_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(stats_obj_,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(stats_obj_,draw_event,LV_EVENT_DRAW_MAIN,this);
    lv_obj_add_flag(stats_obj_,LV_OBJ_FLAG_HIDDEN);
    gallery_=lv_obj_create(screen_);lv_obj_remove_style_all(gallery_);
    lv_obj_set_size(gallery_,w,h);lv_obj_remove_flag(gallery_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(gallery_,draw_event,LV_EVENT_DRAW_MAIN,this);
    lv_obj_add_flag(gallery_,LV_OBJ_FLAG_HIDDEN);
    // SYSTEM > Debug's figures: above everything, in the top left corner the blade never reaches.
    fps_object_=lv_obj_create(screen_);lv_obj_remove_style_all(fps_object_);
    lv_obj_remove_flag(fps_object_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(fps_object_,draw_event,LV_EVENT_DRAW_MAIN,this);
    prompt_object_=lv_obj_create(screen_);lv_obj_remove_style_all(prompt_object_);
    lv_obj_set_size(prompt_object_,w,h);lv_obj_remove_flag(prompt_object_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(prompt_object_,draw_event,LV_EVENT_DRAW_MAIN,this);
    lv_obj_add_flag(prompt_object_,LV_OBJ_FLAG_HIDDEN);
    capture_screen_=lv_obj_create(nullptr);lv_obj_remove_style_all(capture_screen_);
    menu_capture_=lv_obj_create(capture_screen_);lv_obj_remove_style_all(menu_capture_);
    lv_obj_remove_flag(menu_capture_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(menu_capture_,draw_event,LV_EVENT_DRAW_MAIN,this);
    overlay_capture_=lv_obj_create(capture_screen_);lv_obj_remove_style_all(overlay_capture_);
    lv_obj_remove_flag(overlay_capture_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(overlay_capture_,draw_event,LV_EVENT_DRAW_MAIN,this);
    apply_scale();
}
float View::fit(const std::string& text, float px, float width) const {
    const float advance = text_.canvas_advance(text, px);
    return advance > width && width > 0 ? px * width / advance : px;
}
lv_area_t View::picker_band() const {
    // The labels' extent in mockup units (draw_picker), projected at the
    // scale: from over the state word's cap height to under the tab names.
    const auto frame = canopy::screen_frame(width_, height_);
    const float top = 407 + canopy::kTextState * 0.25f / frame.U - canopy::kTextState / frame.U;
    const float bottom = 427 + canopy::kTextUnit * 0.25f / frame.U + canopy::kTextUnit * 0.35f / frame.U;
    float y1 = float(height_), y2 = 0;
    for (int side = 0; side < 2; ++side) {
        const float reach = 14 + std::max(text_.design_advance(picker_labels[side][0], canopy::kTextState),
                                          text_.design_advance(picker_labels[side][1], canopy::kTextUnit));
        for (float x : {-canopy::kBleed, 14.0f, reach}) for (float y : {top, bottom}) {
            const auto p = canopy::project(width_, height_, side == 0, x, y, ui_scale_, place_);
            y1 = std::min(y1, p.y); y2 = std::max(y2, p.y);
        }
    }
    const int margin = std::max(4, height_ / 108);
    // Room for the names to move with their blade: up when it is picked, down
    // when the other one is (canopy::kLiftPicked, kLiftOther).
    const float lift = canopy::kLiftHalfHeights * height_ * 0.5f *
                       canopy::project_gain(width_, height_, true, canopy::kWedgeX[1], canopy::kWedgeTop[3], ui_scale_);
    const int up = int(std::ceil(lift * canopy::kLiftPicked)), down = int(std::ceil(-lift * canopy::kLiftOther));
    return {0, std::clamp(int(y1) - margin - up, 0, height_ - 1), width_ - 1, std::clamp(int(y2) + margin + down, 0, height_ - 1)};
}
void View::apply_scale() {
    if (applied_scale_ == model_.ui_scale && applied_place_ == model_.hud_placement()) return;
    applied_scale_ = model_.ui_scale;
    ui_scale_ = std::clamp(model_.ui_scale, 5, 20) / 10.0f;
    applied_place_ = model_.hud_placement();
    place_ = hud_place::edges(applied_place_);
    text_.set_place(place_);
    const int w = width_, h = height_;
    const float u = unit();
    auto place = [](lv_obj_t* o, int x, int y, int ow, int oh) { lv_obj_set_pos(o, x, y); lv_obj_set_size(o, std::max(1, ow), std::max(1, oh)); };
    const auto band = picker_band();
    place(picker_, 0, band.y1, w, band.y2 - band.y1 + 1);
    // The channel band grows with its words, so its chart keeps its height
    // (the VRX Pro's draw_canopy_ui: share 0.41 x the scale there).
    const int channel_top = h - int(h * std::clamp(0.38f * ui_scale_, 0.22f, 0.9f));
    place(channel_, 0, channel_top, w, h - channel_top);
    // Over the idle status word and the cancel hint under it (draw_status).
    const float px = 45.8f * u, baseline = h * 0.867f;
    const int status_top = std::max(0, int(baseline - px * 1.3f));
    place(status_, 0, status_top, w, std::min(h, int(baseline + px * 1.1f)) - status_top);
    place(clock_, w / 3, 0, w / 3, int(96 * u));
    // Its two lines (ui/resources.hpp's layout), the second's descenders included.
    {
        using namespace resources_layout;
        place(fps_object_, 0, 0, std::min(w, int(kWidth * u)), int((kBaseline + kLineStep + kSize * 0.4f) * u));
    }
    picker_text_ = {{{1, 1, 0, 0}, {1, 1, 0, 0}}};
    // The menu's text sizes stay loaded (draw_menu: headings and the title
    // 15, help 18, values 20, tabs 21, rows 23), in menu_layout's unit.
    const float mu = height_ / 1080.0f * model_.ui_scale / 10.0f;
    text_.keep_sizes({15 * mu, 18 * mu, 20 * mu, 21 * mu, 23 * mu});
    // The picker's names are laid out at the scale: rendered again (update).
    text_.unkeep_all(); picker_warmed_ = false; warmed_for_.clear();
    gallery_signature_.clear();
    lv_obj_invalidate(screen_);
}
// SYSTEM > Debug's figures (ui/resources.hpp): its lines from the left edge, each
// piece in its colour, a line too wide for the corner made smaller.
void View::draw_resources(lv_layer_t* layer) {
    using namespace resources_layout;
    const float u=unit();
    const auto& theme=hud_theme_at(model_.theme);
    for(size_t i=0;i<resource_lines_.size();++i) {
        std::string whole;
        for(const auto& piece:resource_lines_[i]) whole+=piece.text;
        if(whole.empty()) continue;
        const float px=fit(whole,kSize*u,lv_obj_get_width(fps_object_)-2*kLeft*u);
        float x=kLeft*u;
        for(const auto& piece:resource_lines_[i]) {
            text_.canvas(layer,piece.text,x,(kBaseline+kLineStep*i)*u,px,false,canopy::alert_rgb(piece.alert,theme.text),1);
            x+=text_.canvas_advance(piece.text,px);
        }
    }
}
void View::draw_clock(lv_layer_t* layer) {
    const float u=unit(), size=24.0f*u;
    const float x=(width_-text_.canvas_advance(clock_text_,size))/2;
    text_.canvas(layer,clock_text_,x,36.0f*u,size,false,hud_theme_at(model_.theme).text,.9f);
}
View::~View() { drop_scaled(true); for(auto& [name,p]:thumbnails_) set_picture(p,nullptr); set_picture(live_picture_,nullptr); set_picture(stats_tile_live_,nullptr); lv_obj_delete(capture_screen_);lv_obj_clean(screen_); drop_menu_snapshot(); }
void View::draw_edge(lv_layer_t* layer, int side) {
    if (!edge_opacity_) return;
    lv_draw_image_dsc_t d; lv_draw_image_dsc_init(&d);
    d.src = &edge_images_[side]; d.recolor_opa = LV_OPA_COVER;
    d.recolor = edge_level_ == 2 ? lv_color_make(255,76,63) : lv_color_make(255,183,38);
    d.opa = edge_opacity_;
    const int depth = edge_images_[side].header.h, y = side ? height_-depth : 0;
    lv_area_t area{0,y,width_-1,y+depth-1}; lv_draw_image(layer,&d,&area);
}
void View::drop_menu_snapshot() {
    if (!menu_snapshot_) return;
    lv_image_cache_drop(menu_snapshot_); lv_image_header_cache_drop(menu_snapshot_);
    lv_draw_buf_destroy(menu_snapshot_); menu_snapshot_ = nullptr;
}
void View::prepare_menu_snapshot() {
    // Live serial counters can change forty times a second. Sample passive
    // content at 4 Hz; button/selection/theme changes still refresh immediately.
    if (menu_snapshot_ && menu_version_ == model_.menu_version && old_tab_ == model_.tab &&
        old_selected_ == model_.selected && old_theme_ == model_.theme && now_ >= menu_snapshot_checked_us_ &&
        now_ - menu_snapshot_checked_us_ < 250000) return;
    menu_snapshot_checked_us_ = now_;
    // Snapshot a derived preview. The View never mutates controller state.
    menu_preview_ = model_; frame_layout_.reset();
    if (model_.stage == MenuStage::Pick) {
        menu_preview_->tab = model_.remembered_section(); menu_preview_->selected = menu_preview_->first_row(now_); menu_preview_->stage = MenuStage::Browse;
    }
    const auto& menu = *menu_preview_;
    std::ostringstream signature;
    signature << menu.side << ':' << menu.tab << ':' << menu.selected << ':' << menu.theme << ':' << menu.ui_scale << ':'
              << (menu.stage == MenuStage::Edit) << ':' << menu.selected_help(now_);
    for (const auto& row : menu.rows(now_)) {
        signature << '\n' << row.id << ':' << row.name << ':' << row.value << ':' << row.disabled << row.editable << row.action << row.heading << menu.pending(row.id);
        for(const auto& option:row.options)signature<<':'<<option;
    }
    const std::string key = signature.str();
    if (menu_snapshot_ && key == menu_snapshot_signature_) {
        // Several queued keys can return to the same selection in one tick.
        // A version change alone must not repaint an unchanged cached blade.
        menu_damage_applied_=true;
        return;
    }
    const float progress = menu_progress_;
    const int active_side = active_menu_side_;
    active_menu_side_ = model_.side; menu_progress_ = 1; capturing_menu_ = true;
    lv_obj_set_pos(menu_, active_menu_side_ ? width_ - lv_obj_get_width(menu_) : 0, 0);
    // Stable browsing changes only selected/value rows and their help text.
    // Patch those bands into the cached blade. Scrolling, editing and geometry
    // changes use a fresh capture, with exact pixel damage determined below.
    if(menu_snapshot_ && menu_cached_model_ && menu_cached_layout_ && progress==1 && menu.stage==MenuStage::Browse &&
       menu_cached_model_->stage==MenuStage::Browse && menu.side==menu_cached_model_->side &&
       menu.theme==menu_cached_model_->theme &&
       menu.ui_scale==menu_cached_model_->ui_scale && menu.side_tabs()==menu_cached_model_->side_tabs()) {
        const auto reveal=menu_reveal(1);
        const int w=reveal.x2-reveal.x1+1,h=reveal.y2-reveal.y1+1;
        const auto& before=*menu_cached_layout_;
        const auto after=menu_layout(menu,w,h);
        const bool tab_change=menu.tab!=menu_cached_model_->tab;
        if(tab_change || (before.start==after.start && before.rows.size()==after.rows.size() &&
           std::min(int(before.rows.size()),before.start+before.visible)==std::min(int(after.rows.size()),after.start+after.visible))) {
            std::vector<lv_area_t> bands;
            if(tab_change) {
                // Another tab of the same blade: its title, tab strip and rows
                // from the top down, and the help at the foot. Between the
                // longer list's end and the help there is only the ground, the
                // same for every tab, so neither the whole blade is rendered
                // nor compared (on the AR9311 ~7 ms of a tab change's ~16).
                auto list_end=[](const MenuLayout& l){ return l.top(std::min(int(l.rows.size()),l.start+l.visible)); };
                const int rows_y=std::min(reveal.y2,reveal.y1+int(std::ceil(std::max(list_end(before),list_end(after))))+2);
                const int help_y=std::max(reveal.y1,reveal.y1+int(std::floor(std::min(before.help_y,after.help_y)-24*after.u))-2);
                if(help_y<=rows_y+1) bands.push_back({reveal.x1,reveal.y1,reveal.x2,reveal.y2});
                else { bands.push_back({reveal.x1,reveal.y1,reveal.x2,rows_y}); bands.push_back({reveal.x1,help_y,reveal.x2,reveal.y2}); }
            } else
            for(int i=after.start;i<std::min(int(after.rows.size()),after.start+after.visible);++i) {
                const auto& a=before.rows[i];const auto& b=after.rows[i];
                const bool changed=(i==menu.selected)!=(i==menu_cached_model_->selected) ||
                    std::tie(a.id,a.name,a.value,a.heading,a.disabled,a.editable,a.action)!=std::tie(b.id,b.name,b.value,b.heading,b.disabled,b.editable,b.action) ||
                    menu.pending(b.id)!=menu_cached_model_->pending(a.id);
                if(changed) {
                    const float top=reveal.y1+after.top(i);
                    bands.push_back({reveal.x1,std::max(0,int(std::floor(top))-2),reveal.x2,std::min(height_-1,int(std::ceil(top+after.heights[i]))+2)});
                }
            }
            if(!tab_change && (before.help_lines!=after.help_lines || before.help_kinds!=after.help_kinds)) bands.push_back({reveal.x1,
                std::max(0,reveal.y1+int(std::floor(std::min(before.help_y,after.help_y)-24*after.u))),reveal.x2,reveal.y2});
            bool ok=true;
            capture_layout_=&after;
            lv_image_cache_drop(menu_snapshot_);
            // A tab change's bands are most of the blade: repaint on screen
            // only the pixels that differ, as a full capture's damage does.
            std::vector<lv_area_t> damage;
            for(const auto& a:bands) {
                lv_obj_set_pos(menu_capture_,a.x1,a.y1);lv_obj_set_size(menu_capture_,w,a.y2-a.y1+1);
                auto* part=lv_snapshot_take(menu_capture_,LV_COLOR_FORMAT_ARGB8888);
                if(!part) {ok=false;break;}
                for(int row=0;row<int(part->header.h);++row) {
                    auto* cached=menu_snapshot_->data+(a.y1+row)*menu_snapshot_->header.stride;
                    const auto* fresh=part->data+row*part->header.stride;
                    if(tab_change) {
                        const auto* o=reinterpret_cast<const uint32_t*>(cached);const auto* n=reinterpret_cast<const uint32_t*>(fresh);
                        const int left=equal_prefix(o,n,w);
                        if(left<w) {
                            int right=w-1;
                            while(right>left && o[right]==n[right])--right;
                            lv_area_t d{a.x1+left,a.y1+row,a.x1+right,a.y1+row};
                            if(!damage.empty() && d.y1<=damage.back().y2+8) {
                                auto& last=damage.back();last.x1=std::min(last.x1,d.x1);last.x2=std::max(last.x2,d.x2);last.y2=d.y2;
                            } else damage.push_back(d);
                        }
                    }
                    std::memcpy(cached,fresh,w*4);
                }
                lv_draw_buf_destroy(part);
                if(!tab_change)lv_obj_invalidate_area(menu_,&a);
            }
            if(tab_change) {
                if(!ok || damage.size()>24)lv_obj_invalidate(menu_);
                else for(const auto& d:damage)lv_obj_invalidate_area(menu_,&d);
            }
            capture_layout_=nullptr;
            if(ok) {
                menu_cached_layout_=after;
                menu_cached_model_=menu;menu_snapshot_signature_=key;++menu_snapshot_count_;menu_damage_applied_=true;
                capturing_menu_=false;menu_progress_=progress;active_menu_side_=active_side;return;
            }
        }
    }
    auto* previous_snapshot=menu_snapshot_;
    // Preserve the original translucent panel over the video. Cache only the
    // settled layout; moving panels are laid out in their interpolated bounds.
    const auto bounds=menu_reveal(1);
    const auto layout=menu_layout(menu,bounds.x2-bounds.x1+1,bounds.y2-bounds.y1+1);
    capture_layout_=&layout;
    menu_snapshot_ = lv_snapshot_take(menu_, LV_COLOR_FORMAT_ARGB8888);
    capture_layout_=nullptr;
    capturing_menu_ = false; menu_progress_ = progress; active_menu_side_ = active_side;
    lv_obj_set_pos(menu_, active_side ? width_ - lv_obj_get_width(menu_) : 0, 0);
    if (menu_snapshot_) {
        menu_cached_model_=menu;menu_cached_layout_=layout;
        menu_snapshot_signature_ = key; ++menu_snapshot_count_;
        if(previous_snapshot && previous_snapshot->header.w==menu_snapshot_->header.w &&
           previous_snapshot->header.h==menu_snapshot_->header.h) {
            // A selection/value change usually affects two rows and the help
            // text. Retain all other pixels instead of repainting the blade.
            std::vector<lv_area_t> damage;
            const int w=menu_snapshot_->header.w,h=menu_snapshot_->header.h;
            const int ox=lv_obj_get_x(menu_),oy=lv_obj_get_y(menu_);
            for(int row=0;row<h;++row) {
                const auto* old=reinterpret_cast<const uint32_t*>(previous_snapshot->data+row*previous_snapshot->header.stride);
                const auto* fresh=reinterpret_cast<const uint32_t*>(menu_snapshot_->data+row*menu_snapshot_->header.stride);
                const int left=equal_prefix(old,fresh,w);if(left==w)continue;
                int right=w-1;
                while(right>left && old[right]==fresh[right])--right;
                lv_area_t a{ox+left,oy+row,ox+right,oy+row};
                if(!damage.empty() && a.y1<=damage.back().y2+8) {
                    auto& last=damage.back();last.x1=std::min(last.x1,a.x1);last.x2=std::max(last.x2,a.x2);last.y2=a.y2;
                } else damage.push_back(a);
            }
            if(damage.size()>24)lv_obj_invalidate(menu_);
            else for(const auto& a:damage)lv_obj_invalidate_area(menu_,&a);
            menu_damage_applied_=true;
        } else lv_obj_invalidate(menu_);
    }
    if(previous_snapshot) {
        lv_image_cache_drop(previous_snapshot);lv_image_header_cache_drop(previous_snapshot);lv_draw_buf_destroy(previous_snapshot);
    }
}
void View::draw_event(lv_event_t* e) {
    auto* self = static_cast<View*>(lv_event_get_user_data(e));
    auto* target = lv_event_get_target(e);
    auto* layer = lv_event_get_layer(e);
    const auto started = monotonic_us();
    if (target == self->idle_object_) self->draw_idle(layer);
    else if (target == self->edge_objects_[0] || target == self->edge_objects_[1])
        self->draw_edge(layer, target == self->edge_objects_[0] ? 0 : 1);
    else if (target == self->menu_ || target == self->menu_capture_) self->draw_menu(layer);
    else if (target == self->picker_) self->draw_picker(layer);
    else if (target == self->channel_) self->draw_channel(layer);
    else if (target == self->status_) self->draw_status(layer);
    else if (target == self->clock_) self->draw_clock(layer);
    else if (target == self->overlay_capture_) {
        if (self->overlay_drawing_ == 1) self->bf_.draw(layer);
        else if (self->overlay_drawing_ == 2) self->draw_clock(layer);
    }
    else if (target == self->prompt_object_) self->draw_prompt(layer);
    else if(target==self->replay_obj_) self->draw_replay_overlay(layer);
    else if(target==self->bf_object_) self->bf_.draw(layer);
    else if(target==self->gallery_) self->draw_gallery(layer);
    else if(target==self->tricks_obj_) self->draw_tricks(layer);
    else if(target==self->library_obj_) self->draw_library(layer);
    else if(target==self->stats_obj_) self->draw_stats(layer);
    else if(target==self->fps_object_) self->draw_resources(layer);
    else for (size_t i = 0; i < self->hud_objects_.size(); ++i) if (target == self->hud_objects_[i]) { self->draw_hud(layer, i); break; }
    // --profile: where a frame's drawing goes, by part.
    const auto& huds = self->hud_objects_;
    const int part = target == self->idle_object_ ? 0 : target == self->picker_ ? 2 :
                     std::find(huds.begin(), huds.end(), target) != huds.end() ? 1 : 3;
    self->draw_us_[part] += monotonic_us() - started;
}
void View::plan_solid_ground() {
    solids_ = 0;
    // Only the live, moving blade (a settled one is its snapshot image), and
    // nothing drawn below it there.
    if (menu_progress_ <= 0 || menu_progress_ >= 1 || model_.channel_open || lv_obj_has_flag(menu_, LV_OBJ_FLAG_HIDDEN) ||
        edge_opacity_ || LV_USE_OS != LV_OS_NONE || idle_.paints(model_, now_) || bf_.visible()) return;
    const lv_opa_t ground = opacity(0.94f * std::min(1.0f, menu_progress_ * 1.6f));
    if (ground <= LV_OPA_MIN || ground >= LV_OPA_MAX) return;
    const auto reveal = menu_reveal(menu_progress_);
    // The picker labels fade below the blade: their band keeps the general
    // path.
    lv_area_t band; lv_obj_get_coords(picker_, &band);
    if (!lv_obj_has_flag(picker_, LV_OBJ_FLAG_HIDDEN)) {
        if (reveal.y1 < band.y1) solid_[solids_++] = {reveal.x1, reveal.y1, reveal.x2, std::min(reveal.y2, band.y1 - 1)};
        if (reveal.y2 > band.y2) solid_[solids_++] = {reveal.x1, std::max(reveal.y1, band.y2 + 1), reveal.x2, reveal.y2};
    } else solid_[solids_++] = reveal;
    // No HUD region below either.
    for (size_t i = 0; i < hud_objects_.size(); ++i) {
        if (!hud_drawn_at(i)) continue;
        lv_area_t area, overlap; lv_obj_get_coords(hud_objects_[i], &area);
        for (int j = 0; j < solids_; ++j) if (intersect(overlap, area, solid_[j])) { solids_ = 0; return; }
    }
    const lv_color_t c = color(hud_theme_at(model_.theme).ground);
    // The ground over the cleared buffer: itself.
    solid_argb_ = kestrel_argb_mix(uint32_t(ground) << 24 | uint32_t(c.red) << 16 | uint32_t(c.green) << 8 | c.blue, 0);
}
bool View::store_solid_ground(lv_layer_t* layer) {
    auto* buf = layer->draw_buf;
    if (!solids_ || capturing_menu_ || !buf || buf->header.cf != LV_COLOR_FORMAT_ARGB8888) return false;
    // Every queued task has drawn (one synchronous software unit): the
    // buffer is final below the blade.
    for (auto* t = layer->draw_task_head; t; t = t->next) if (t->state != LV_DRAW_TASK_STATE_READY) return false;
    const int stride = int(buf->header.stride / 4);
    for (int i = 0; i < solids_; ++i) {
        lv_area_t a;
        if (!intersect(a, solid_[i], layer->_clip_area)) continue;
        auto* first = reinterpret_cast<uint32_t*>(buf->data + size_t(a.y1 - layer->buf_area.y1) * buf->header.stride) + (a.x1 - layer->buf_area.x1);
        for (int y = 0; y <= a.y2 - a.y1; ++y) std::fill_n(first + size_t(y) * stride, a.x2 - a.x1 + 1, solid_argb_);
    }
    return true;
}
bool View::hud_drawn_at(size_t i) const {
    // As draw_hud() decides; hidden objects are not drawn at all.
    const auto role = hud_layout_.regions[i].role;
    return !lv_obj_has_flag(hud_objects_[i], LV_OBJ_FLAG_HIDDEN) && hud_->image(i) && model_.hud_visible() &&
           !(menu_progress_ > 0 && ((role == hud_ipc::Role::LeftWing && active_menu_side_ == 0) ||
                                    (role == hud_ipc::Role::RightWing && active_menu_side_ == 1)));
}
bool View::hud_recorded_at(size_t i) const {
    return !lv_obj_has_flag(hud_objects_[i], LV_OBJ_FLAG_HIDDEN) && hud_->image(i) && model_.hud_visible();
}
void View::draw_idle(lv_layer_t* layer) {
    idle_.draw(layer, model_, now_);
}
void View::sync_hud_objects() {
    if (hud_layout_ == hud_->layout()) return;
    for (auto* object : hud_objects_) lv_obj_delete(object);
    hud_objects_.clear(); hud_layout_ = hud_->layout(); motion_offset_={};
    for (size_t i = 0; i < hud_layout_.regions.size(); ++i) {
        const auto& r = hud_layout_.regions[i]; auto* object = lv_obj_create(screen_);
        lv_obj_remove_style_all(object); lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(object, r.x, r.y); lv_obj_set_size(object, r.width, r.height);
        lv_obj_add_event_cb(object, draw_event, LV_EVENT_DRAW_MAIN, this);
        // HUD is below picker/menu, including when a worker reconnects.
        lv_obj_move_to_index(object, int(i + 1)); hud_objects_.push_back(object);
    }
    // The flight controller's text over the HUD, as the VRX Pro draws it
    // after the canopy (hud/osd_frame.cpp): under the blade's shading it
    // read a third dimmer.
    if (bf_object_) lv_obj_move_to_index(bf_object_, int(hud_layout_.regions.size() + 1));
}
void View::draw_hud(lv_layer_t* layer, size_t index) {
    const auto* image = hud_->image(index); if (!image || !model_.hud_visible()) return;
    const auto& r = hud_layout_.regions.at(index);
    if (menu_progress_ > 0 && ((r.role == hud_ipc::Role::LeftWing && active_menu_side_ == 0) ||
                             (r.role == hud_ipc::Role::RightWing && active_menu_side_ == 1))) return;
    lv_draw_image_dsc_t d; lv_draw_image_dsc_init(&d); d.src = image; d.opa = LV_OPA_COVER;
    lv_area_t area; lv_obj_get_coords(hud_objects_[index],&area);
    lv_draw_image(layer, &d, &area);
}
void View::draw_picker(lv_layer_t* layer) {
    const auto& th = hud_theme_at(model_.theme);
    // In with the canopy's wake, out as a blade unfolds (and back as it folds):
    // faded, seen through, as the VRX Pro's set_fade - not darkened, which
    // flashed the names black as they went.
    const float alpha = (1 - menu_progress_) * wake_;
    // Mockup rows: the same at any scale (sizes and rows both grow with it).
    const auto frame = canopy::screen_frame(width_, height_);
    text_.set_scale(ui_scale_);
    for (int side = 0; side < 2; ++side) {
        const bool selected = side == model_.side;
        text_.collect_bounds(&picker_text_[side]);
        // Lifted or lowered with their blade, as on the VRX Pro, where they
        // are set in the blade's own space.
        text_.panel(layer, picker_labels[side][0], side == 0, 14,
                    407 + canopy::kTextState * 0.25f / frame.U,
                    canopy::kTextState, side != 0, selected ? th.accent : th.quiet, 1.0f, lift_px_[side], alpha);
        text_.panel(layer, picker_labels[side][1], side == 0, 14,
                    427 + canopy::kTextUnit * 0.25f / frame.U,
                    canopy::kTextUnit, side != 0, selected ? th.text : th.quiet, 1.0f, lift_px_[side], alpha * (selected ? 0.85f : 0.6f));
    }
    text_.collect_bounds(nullptr);
    text_.set_scale(1);
}
// Text rendered ahead into the cache, where a stall moves nothing. On the
// AR9311's A53 each string is about a millisecond (a picker name, warped,
// over ten), and the menu drew them in the frame they were needed: the
// picker's four names at its opening, a tab's dozen or so at a tab change.
// - The picker's names: once (and at a scale change), kept cached.
// - With a blade open and still: the tabs either side of the open one, as
//   draw_menu draws them on arriving (first row selected), three strings a
//   frame, so a tab change finds its text ready and draws only the blade.
void View::warm_menu_text(bool open_and_still) {
    if (!picker_warmed_) {
        text_.begin_warm(4, true); draw_picker(nullptr); picker_warmed_ = text_.end_warm();
        return;
    }
    if (!open_and_still || !menu_snapshot_ || menu_progress_ != 1) return;
    const auto tabs = model_.side_tabs();
    const auto at = std::find(tabs.begin(), tabs.end(), model_.tab);
    if (at == tabs.end()) return;
    std::ostringstream key;
    key << model_.side << ':' << model_.tab << ':' << model_.theme << ':' << model_.ui_scale;
    if (key.str() != warmed_for_) {
        warmed_for_ = key.str(); warm_tabs_.clear();
        if (at != tabs.begin()) warm_tabs_.push_back(*(at - 1));
        if (at + 1 != tabs.end()) warm_tabs_.push_back(*(at + 1));
    }
    if (warm_tabs_.empty()) return;
    Model next = model_;
    next.tab = warm_tabs_.front(); next.selected = next.first_row(now_); next.stage = MenuStage::Browse;
    const auto bounds = menu_reveal(1);
    const auto layout = menu_layout(next, bounds.x2 - bounds.x1 + 1, bounds.y2 - bounds.y1 + 1);
    auto preview = std::move(menu_preview_);
    menu_preview_ = std::move(next); capture_layout_ = &layout; capturing_menu_ = true;
    text_.begin_warm(3, false); draw_menu(nullptr);
    if (text_.end_warm()) warm_tabs_.erase(warm_tabs_.begin());
    capturing_menu_ = false; capture_layout_ = nullptr; menu_preview_ = std::move(preview);
}
void View::draw_channel(lv_layer_t* layer) {
    // RADIO > Channel's page, as the VRX Pro's shows it (hud/osd_channel.cpp):
    // what the cursor is on and the link's channel and mode across the top,
    // then AUTO and each channel's level and 30 s peak.
    const auto& scan=model_.backend.channels;
    const auto& theme=hud_theme_at(model_.theme);
    const float u=unit();
    const int top=lv_obj_get_y(channel_), pad=int(28*u), bottom=height_-int(108*u);
    const float amber[]={.95f,.79f,.30f}, danger[]={.93f,.33f,.28f};
    rect(layer,0,top,width_,height_-top,theme.ground,.94f);
    // Words never run off the band's right edge: a long one is set smaller.
    auto label=[&](const std::string& s,float x,float y,float size,const float* rgb,float alpha=1) {
        text_.canvas(layer,s,x,y,fit(s,size*u,width_-pad-x),false,rgb,alpha);
    };
    const int cursor=model_.channel_mhz;
    const bool on_auto=cursor<=0;
    // The top line: the cursor's, and on the right where the link is.
    const std::string link=channel_link_text(scan);
    label(link,width_-pad-text_.canvas_advance(link,18*u),top+40*u,18,theme.quiet);
    if(on_auto) {
        const auto now=monotonic_us();
        const bool refused=model_.channel_refused_us && now>=model_.channel_refused_us && now-model_.channel_refused_us<3000000;
        label(channel_auto_text(scan),pad,top+40*u,22,
              !scan.auto_channels?(refused?danger:theme.quiet):theme.text);
    } else {
        const ChannelReading* selected=nullptr;
        for(const auto& c:scan.readings) if(c.mhz==cursor) selected=&c;
        std::string line=std::to_string(cursor)+" MHz";
        if(selected) line+=selected->dbm?"   "+std::to_string(selected->dbm)+" dBm, 30 s peak "+std::to_string(selected->peak_dbm):
                                         std::string("   NOT MEASURED");
        if(selected) line+="   "+selected->rule;
        label(line,pad,top+40*u,23,theme.text);
    }
    // AUTO, a slot of its own: lit while AUTO or AUTO HOP (RADIO > Channel
    // Hop) is in force, greyed where not offered.
    const int chart_top=top+int(78*u), chart_height=bottom-chart_top;
    const float slot_w=56*u;
    {
        const int x=pad, w=int(slot_w-10*u);
        const bool on=scan.mode>=0, chosen=cursor==Model::kChannelAuto;
        rect(layer,x,chart_top,w,chart_height,on?theme.text:theme.quiet,on?.30f:scan.auto_channels?.14f:.05f);
        if(chosen) rect(layer,x-int(2*u),chart_top-int(4*u),w+int(4*u),chart_height+int(8*u),theme.accent,1,std::max(1,int(2*u)));
        label("AUTO",x,bottom+26*u,14,on?theme.text:theme.quiet,scan.auto_channels?1:.5f);
    }
    const float left=pad+slot_w+20*u, right=width_-pad, pitch=(right-left)/std::max<size_t>(1,scan.readings.size());
    auto bar_y=[&](int dbm) {return bottom-int(std::clamp((dbm+110)/60.0f,0.0f,1.0f)*chart_height);};
    if(scan.readings.empty()) label("SCANNING",left+(right-left)/2-60*u,chart_top+chart_height/2,22,theme.quiet);
    for(size_t i=0;i<scan.readings.size();++i) {
        const auto& c=scan.readings[i]; const int x=int(left+i*pitch), w=std::max(2,int(pitch)-4);
        const bool chosen=c.mhz==cursor;
        if(c.dbm) {
            const float* hue=c.dbm<=-88?theme.data:c.dbm<=-80?amber:danger;
            rect(layer,x,bar_y(c.dbm),w,bottom-bar_y(c.dbm),hue,scan.fresh?.8f:.25f);
        } else rect(layer,x,bottom-int(8*u),w,int(8*u),theme.quiet,.5f,std::max(1,int(u)));   // not measured: an outline
        if(c.peak_dbm) rect(layer,x,bar_y(c.peak_dbm),w,std::max(1,int(2*u)),theme.text,.65f);
        if(chosen) rect(layer,x-int(2*u),chart_top-int(4*u),w+int(4*u),chart_height+int(8*u),theme.accent,1,std::max(1,int(2*u)));
        if(c.mhz==scan.current_mhz) label("LINK",x,chart_top-12*u,14,theme.accent);
        if(chosen || i%std::max<size_t>(1,scan.readings.size()/12)==0)
            label(std::to_string(c.mhz),x,bottom+26*u,14,theme.quiet);
    }
    label("LEFT / RIGHT  Select     UP  Quietest     DOWN  Current     OK  Apply     BACK  Close",pad,height_-46*u,20,theme.text);
    label(!scan.fresh?"Scan stale; waiting for radio":model_.feedback,pad,height_-17*u,18,theme.quiet);
}
void View::draw_prompt(lv_layer_t* layer) {
    const float u = unit();
    auto measure = [&](const std::string& s, float size) { return text_.canvas_advance(s, size); };
    for (const PromptOp& o : prompt_layout(prompt_shown_, width_ / 2.0f, height_ / 2.0f, u, width_ * 0.92f, height_ * 0.94f,
                                           hud_theme_at(model_.theme), measure)) {
        if (!o.text) { rect(layer, int(o.x), int(o.y), std::max(1, int(o.w)), std::max(1, int(o.h)), o.rgb, o.alpha); continue; }
        if (o.align == 1) text_.canvas(layer, o.s, o.x - text_.canvas_advance(o.s, o.size) / 2, o.y, o.size, false, o.rgb, o.alpha);
        else text_.canvas(layer, o.s, o.x, o.y, o.size, o.align == 2, o.rgb, o.alpha);
    }
}

void View::draw_status(lv_layer_t* layer) {
    // Where the artwork used to bake "Ready": the idle word ("HD Ready"), same
    // font, size and place, or the pairing window's headline and the line
    // under it, in every receiver's words (ui/idle_screen.hpp).
    const auto& theme = hud_theme_at(model_.theme);
    const float px = 45.8f * unit(), baseline = height_ * 0.867f;
    const int ts = std::max(1, int(2.57f * unit() + 0.5f));
    static const float shadow[] = {0, 0, 0.05f};
    auto shadowed = [&](const std::string& s, float x, float y, float size, const float* rgb, float soft) {
        text_.canvas(layer, s, x, y, size, false, shadow, 0.35f * soft, 2 * ts, 2 * ts);
        text_.canvas(layer, s, x, y, size, false, shadow, 0.60f * soft, ts, ts);
        text_.canvas(layer, s, x, y, size, false, rgb, 1.0f);
    };
    const BindText bind = bind_text(model_.bind_state, model_.bind_secs_left, model_.bind_peer);
    if (bind.head.empty()) {
        const IdleReady r = idle_ready();
        const std::string lead = std::string(r.lead) + " ";
        const float lw = text_.canvas_advance(lead, px), x = (width_ - lw - text_.canvas_advance(r.word, px)) / 2 + title_dx_;
        shadowed(lead, x, baseline, px, theme.text, 1);
        shadowed(r.word, x + lw, baseline, px, theme.accent, 1);
        return;
    }
    shadowed(bind.head, (width_ - text_.canvas_advance(bind.head, px)) / 2 + title_dx_, baseline, px, theme.accent, 1);
    const float cpx = px * 0.52f, cby = baseline + px * 0.62f;
    shadowed(bind.sub, (width_ - text_.canvas_advance(bind.sub, cpx)) / 2 + title_dx_, cby, cpx, theme.quiet, 0.9f);
}
void View::set_picture(Picture& p,std::shared_ptr<const media::Thumbnail> image,bool opaque) {
    if(p.image){lv_image_cache_drop(&p.dsc);lv_image_header_cache_drop(&p.dsc);}
    p.image=std::move(image);p.dsc={};
    if(!p.image)return;
    auto& d=p.dsc;
    d.header.magic=LV_IMAGE_HEADER_MAGIC;d.header.cf=opaque?LV_COLOR_FORMAT_XRGB8888:LV_COLOR_FORMAT_ARGB8888;
    d.header.w=p.image->width;d.header.h=p.image->height;d.header.stride=p.image->width*4;
    d.data_size=p.image->argb.size()*4;d.data=reinterpret_cast<const uint8_t*>(p.image->argb.data());
}
// Bilinear, from the picture's pixel centres, once per picture and size: two
// channels a multiply (0x00ff00ff lanes), each source row's horizontal pass
// done once and kept while the rows below still blend from it.
static std::shared_ptr<const media::Thumbnail> scale_picture(const media::Thumbnail& in,int w,int h) {
    auto out=std::make_shared<media::Thumbnail>();out->width=w;out->height=h;out->argb.resize(size_t(w)*h);
    const int iw=in.width,ih=in.height;
    std::vector<int> x0(w);std::vector<uint32_t> fx(w);
    for(int x=0;x<w;++x) {
        const float sx=std::clamp((x+0.5f)*iw/w-0.5f,0.0f,float(iw-1));
        x0[x]=std::min(int(sx),iw-2<0?0:iw-2);fx[x]=uint32_t(std::lround((sx-x0[x])*256));
        if(iw==1)fx[x]=0;
    }
    auto lerp=[](uint32_t a,uint32_t b,uint32_t f) {   // f of 256 towards b, per byte
        const uint32_t rb=(((a&0x00ff00ffu)*(256-f)+(b&0x00ff00ffu)*f)>>8)&0x00ff00ffu;
        const uint32_t ag=((((a>>8)&0x00ff00ffu)*(256-f)+((b>>8)&0x00ff00ffu)*f))&0xff00ff00u;
        return rb|ag;
    };
    std::vector<uint32_t> rows[2]={std::vector<uint32_t>(w),std::vector<uint32_t>(w)};
    int held[2]={-1,-1};
    auto row=[&](int sy)->const uint32_t* {   // the source row's horizontal pass
        for(int k=0;k<2;++k) if(held[k]==sy) return rows[k].data();
        const int k=held[0]<held[1]?0:1;held[k]=sy;
        const uint32_t* r=&in.argb[size_t(sy)*iw];uint32_t* o=rows[k].data();
        const int step=iw>1?1:0;
        for(int x=0;x<w;++x)o[x]=lerp(r[x0[x]],r[x0[x]+step],fx[x]);
        return o;
    };
    for(int y=0;y<h;++y) {
        const float sy=std::clamp((y+0.5f)*ih/h-0.5f,0.0f,float(ih-1));
        const int y0=std::min(int(sy),ih>1?ih-2:0);const uint32_t fy=ih>1?uint32_t(std::lround((sy-y0)*256)):0;
        const uint32_t* a=row(y0);const uint32_t* b=row(ih>1?y0+1:y0);
        uint32_t* o=&out->argb[size_t(y)*w];
        if(fy==0) for(int x=0;x<w;++x)o[x]=a[x]|0xff000000u;
        else for(int x=0;x<w;++x)o[x]=lerp(a[x],b[x],fy)|0xff000000u;
    }
    return out;
}
// The size a w x h picture is drawn at in r: as large as fits.
static void fit_in(float iw,float ih,const gallery::Rect& r,int& w,int& h) {
    const float s=std::min(r.w/iw,r.h/ih);
    w=std::max(1,int(std::lround(iw*s)));h=std::max(1,int(std::lround(ih*s)));
}
const View::Picture& View::scaled_picture(const Picture& p,int w,int h,bool drawing) {
    if(drawing)scaled_drawn_=true;
    for(auto& s:scaled_) if(s.from==p.image && s.w==w && s.h==h) {s.used=true;return s.pic;}
    Scaled s;s.from=p.image;s.w=w;s.h=h;s.used=true;
    set_picture(s.pic,scale_picture(*p.image,w,h),true);
    scaled_.push_back(std::move(s));
    return scaled_.back().pic;
}
// Between refreshes only: a draw task may still read a picture until its refresh ends.
void View::drop_scaled(bool all) {
    if(!all && !scaled_drawn_)return;   // no redraw since: every one still wanted
    for(auto it=scaled_.begin();it!=scaled_.end();) {
        if(all || !it->used) {set_picture(it->pic,nullptr);it=scaled_.erase(it);}
        else {it->used=false;++it;}
    }
    scaled_drawn_=false;
}
void View::prescale_neighbours() {
    const auto base=model_.gallery_place();
    const int live_i=model_.gallery_live(),sel=model_.gallery_selected;
    const gallery::Rect full{width_*0.5f,height_*0.5f,float(width_),float(height_)};
    for(int i:{sel-1,sel+1}) {
        const Picture* p=nullptr;
        if(i==live_i)p=&live_picture_;
        else if(const auto* clip=model_.gallery_clip(i)) {
            const auto it=thumbnails_.find(clip->name);
            if(it!=thumbnails_.end())p=&it->second;
        }
        if(!p || !p->image || p->image->width<1 || p->image->height<1)continue;
        auto place=base;place.scroll=float(i);place.sel=i;
        int w,h;fit_in(float(p->image->width),float(p->image->height),gallery::tile_rect(place,i,i==live_i,width_,height_,full),w,h);
        scaled_picture(*p,w,h,false);
    }
}
void View::draw_strip(lv_layer_t* layer) {
    // The VRX Pro's strip (hud/osd_gallery.cpp), from the same geometry
    // (ui/gallery_strip), at rest - no motion between views: the recordings
    // oldest to newest, the live tile, then STATS. Its words follow UI Scaling (uw), its tiles keep their
    // size (u). The live tile is not the video itself, which these receivers'
    // display only shows full screen: it is a picture sampled from it a few
    // times a second.
    const auto& theme=hud_theme_at(model_.theme);
    const float u=height_/1080.0f,uw=unit();
    const float W=float(width_),H=float(height_);
    const auto place=model_.gallery_place();
    const float k=place.k;
    const int live_i=model_.gallery_live(),stats_i=live_i+1,sel=model_.gallery_selected;
    const gallery::Rect full{W*0.5f,H*0.5f,W,H};
    const float tile_bg[3]={theme.ground[0]*0.55f,theme.ground[1]*0.55f,theme.ground[2]*0.55f};
    // align: 0 left, 1 centre, 2 right of x; y is where the letters sit.
    auto text=[&](const std::string& str,float x,float baseline,float px,int align,const float* rgb,float a) {
        if(str.empty() || a<=0.003f)return;
        const float w=text_.canvas_advance(str,px);
        text_.canvas(layer,str,align==1?x-w*0.5f:align==2?x-w:x,baseline,px,false,rgb,std::min(1.0f,a));
    };
    auto fill=[&](float x,float y,float w,float h,const float* rgb,float a) {
        const int x0=int(std::lround(x)),y0=int(std::lround(y)),x1=int(std::lround(x+w)),y1=int(std::lround(y+h));
        if(a>0.003f && x1>x0 && y1>y0)rect(layer,x0,y0,x1-x0,y1-y0,rgb,std::min(1.0f,a));
    };
    auto ring=[&](const gallery::Rect& r,float t,const float* rgb,float a) {
        const float x=r.x-r.w*0.5f,y=r.y-r.h*0.5f;
        fill(x-t,y-t,r.w+2*t,t,rgb,a);fill(x-t,y+r.h,r.w+2*t,t,rgb,a);
        fill(x-t,y,t,r.h,rgb,a);fill(x+r.w,y,t,r.h,rgb,a);
    };
    auto pill=[&](const std::string& str,float x,float y,float px,const float* bg,float bg_a,const float* fg,float a) {
        const float pad=0.5f*px,w=text_.canvas_advance(str,px)+2*pad,h=px*1.7f;
        fill(x,y,w,h,bg,bg_a*a);
        text(str,x+pad,y+h*0.5f+px*0.36f,px,0,fg,a);
        return w;
    };
    // A picture as large as fits in r, centred: a copy scaled once to that
    // size (scaled_picture), drawn as it is.
    auto picture=[&](const Picture& p,const gallery::Rect& r,float a) {
        if(!p.image || p.image->width<1 || p.image->height<1 || a<=0.003f)return;
        int w,h;fit_in(float(p.image->width),float(p.image->height),r,w,h);
        const Picture& q=scaled_picture(p,w,h);
        lv_draw_image_dsc_t d;lv_draw_image_dsc_init(&d);d.src=&q.dsc;d.opa=opacity(a);
        const int x=int(std::lround(r.x-w*0.5f)),y=int(std::lround(r.y-h*0.5f));
        const lv_area_t area{x,y,x+w-1,y+h-1};
        lv_draw_image(layer,&d,&area);
    };
    auto on_screen=[&](const gallery::Rect& r){return r.x+r.w*0.5f>=0 && r.x-r.w*0.5f<=W;};

    // ---- backdrop: fades in as the picture shrinks ----
    fill(0,0,W,H,theme.ground,std::min(1.0f,k*1.4f));

    // ---- the recordings ----
    auto draw_clip=[&](int i) {
        const auto* clip=model_.gallery_clip(i);
        const auto r=gallery::tile_rect(place,i,false,width_,height_,full);
        const float a=k*gallery::tile_alpha(place.scroll,i);
        if(!clip || !on_screen(r) || a<=0.003f)return;
        const float x=r.x-r.w*0.5f,y=r.y-r.h*0.5f;
        fill(x,y,r.w,r.h,tile_bg,a);
        const auto thumb=thumbnails_.find(clip->name);
        if(thumb!=thumbnails_.end() && thumb->second.image) picture(thumb->second,r,a);
        else text("NO PREVIEW YET",r.x,r.y+5*u,22*u*(r.w/(0.6f*W))*1.4f,1,theme.quiet,a);
        // its length (its size if that is not known), bottom right
        const std::string d=clip->duration_s>0?gallery::duration_label(clip->duration_s):gallery::size_label(clip->bytes);
        const float fs=22*uw,pw=text_.canvas_advance(d,fs)+fs;
        fill(x+r.w-pw-8*uw,y+r.h-fs*1.7f-8*uw,pw,fs*1.7f,theme.ground,0.8f*a);
        text(d,x+r.w-pw*0.5f-8*uw,y+r.h-8*uw-fs*0.55f,fs,1,theme.text,a);
        if(i==sel)ring(r,4*uw,theme.accent,a);
    };
    for(int i=0;i<live_i;++i) if(i!=sel)draw_clip(i);
    if(sel<live_i)draw_clip(sel);

    // ---- STATS ----
    {
        const auto r=gallery::tile_rect(place,stats_i,false,width_,height_,full);
        const float a=k*gallery::tile_alpha(place.scroll,stats_i);
        if(on_screen(r) && a>0.003f) {
            const float x=r.x-r.w*0.5f,y=r.y-r.h*0.5f;
            fill(x,y,r.w,r.h,tile_bg,a);
            if(stats_tile_view_) {
                // The stats page as the strip opened, still (OK opens it, moving);
                // dimmed as a neighbour by the ground over it.
                draw_stats_page(layer,stats_tile_view_.get(),stats_tile_view_.get(),x,y,r.w,r.h,&stats_tile_live_);
                if(a<0.997f)fill(x,y,r.w,r.h,theme.ground,1-a);
            } else text("STATS",r.x,r.y+16*u,48*u,1,theme.quiet,a);
            if(sel==stats_i)ring(r,4*uw,theme.accent,a);
        }
    }

    // ---- the live tile ----
    {
        const auto r=gallery::tile_rect(place,live_i,true,width_,height_,full);
        const float a=std::min(1.0f,k*1.4f);
        const bool fresh=model_.backend.media.video_fresh(now_);
        if(on_screen(r)) {
            fill(r.x-r.w*0.5f,r.y-r.h*0.5f,r.w,r.h,tile_bg,a);
            if(live_picture_.image) picture(live_picture_,r,a);
            else text(fresh?"":"NO VIDEO",r.x,r.y+8*u,30*u*(r.w/(0.6f*W))*1.4f,1,theme.quiet,k);
            if(sel==live_i)ring(r,4*u,theme.accent,k);
            if(live_picture_.image)
                pill(fresh?"LIVE":"LAST FRAME",r.x-r.w*0.5f+8*u,r.y-r.h*0.5f+8*u,22*u,fresh?theme.accent:theme.quiet,0.95f,theme.ground,k);
        }
    }

    // ---- words around the strip ----
    // In once the picture has mostly shrunk away from where they go.
    const float words_a=std::clamp((k-0.5f)*2.0f,0.0f,1.0f);
    if(words_a>0.003f) {
        const float m=48*uw;
        text("GALLERY",m,70*uw,34*uw,0,theme.text,words_a);
        std::string l1,l2;
        if(sel==live_i) {
            const bool fresh=model_.backend.media.video_fresh(now_);
            l1="LIVE";l2=fresh?"Receiving video":model_.backend.live_picture?"Video stopped":"No video yet";
        } else if(sel==stats_i) {
            l1="STATS";l2="Latency, frame pacing and link, live";
        } else if(const auto* clip=model_.gallery_clip(sel)) {
            l1=gallery::stamp_label(clip->name);if(l1.empty())l1=clip->name;
            l2=(clip->duration_s>0?gallery::duration_label(clip->duration_s)+"  -  ":std::string())+gallery::size_label(clip->bytes);
        }
        text(l1,W*0.5f,0.82f*H,fit(l1,40*uw,W-2*m),1,theme.text,words_a);
        text(l2,W*0.5f,0.82f*H+40*uw,fit(l2,28*uw,W-2*m),1,theme.quiet,words_a);
        if(model_.backend.recordings.empty())
            text("NO RECORDINGS YET",W*0.5f,0.82f*H+76*uw,24*uw,1,theme.quiet,words_a);
        const float cy=0.42f*H;
        if(sel>0)text("<",0.025f*W,cy+14*uw,52*uw,0,theme.text,words_a);
        if(sel<model_.gallery_tiles()-1)text(">",0.975f*W,cy+14*uw,52*uw,2,theme.text,words_a);
    }
}
void View::draw_gallery(lv_layer_t* layer) {
    // As the VRX Pro's gallery: its words and controls follow UI Scaling (uw),
    // its pictures - the strip's tiles (draw_strip) - keep their size (u). Words are
    // set smaller where they would run out of their tile or the screen, and
    // a dialog grows with its words only as far as the screen has room.
    const auto& theme=hud_theme_at(model_.theme);const float u=height_/1080.0f,uw=unit();
    const bool playing=model_.scene==SceneMode::GalleryPlayback;
    auto label=[&](const std::string& s,float x,float y,float size,const float* rgb,float right=0) {
        // x, y: pixels; size: 1080p pixels at 1.0x; right: where it must end.
        text_.canvas(layer,s,x,y,fit(s,size*uw,(right>0?right:width_-24*u)-x),false,rgb,1);
    };
    if(playing) {
        const float bar=140*uw;
        rect(layer,0,0,width_,int(bar),theme.ground,.88f);
        const std::string state=model_.backend.playback_seeking?"SEEKING":model_.backend.playback_paused?"PAUSED":"PLAYBACK";
        label(state,32*u,42*uw,26,theme.accent);
        label(model_.backend.media.playback_id,32*u+text_.canvas_advance(state,26*uw)+40*uw,42*uw,22,theme.text);
        const auto elapsed=model_.backend.playback_position_us/1000000,total=model_.backend.playback_duration_us/1000000;
        label(std::to_string(elapsed)+" / "+std::to_string(total)+" s   LEFT/RIGHT: keyframe   OK: pause/resume   BACK: gallery   DOWN: bar   UP: HUD " + std::string(!model_.backend.playback_hud && !model_.backend.playback_overlay?"UNAVAILABLE":model_.playback_hud_enabled?"ON":"OFF"),32*u,82*uw,20,theme.text);
        const int left=int(32*u),right=width_-left;
        const auto duration=model_.backend.playback_duration_us;
        const double progress=duration?double(std::min(model_.backend.playback_position_us,duration))/duration:0;
        const int head=left+int((right-left)*progress);
        const int track=std::max(2,int(6*uw));
        rect(layer,left,int(108*uw),right-left,track,theme.quiet,.65f);
        if(head>left)rect(layer,left,int(108*uw),head-left,track,theme.accent,1);
        rect(layer,std::clamp(head-track/2,left,right-track),int(101*uw),track,int(20*uw),theme.text,1);
        if(!model_.backend.playback_error.empty())label(model_.backend.playback_error,32*u,bar+35*uw,24,theme.accent);
        else if(!model_.backend.playback_telemetry_error.empty())label("Recorded HUD unavailable",32*u,bar+35*uw,24,theme.accent);
        return;
    }
    draw_strip(layer);
    label(model_.feedback,48*u,height_-35*uw,20,theme.quiet);
    // A recording's delete question, as the VRX Pro's (hud/osd_gallery.cpp):
    // the strip steps back under black, a small dark panel ringed in the
    // quiet colour, two buttons and nothing else, CANCEL lit first. The lit
    // one is filled, the accent's colour or red for DELETE, its word in the
    // ground colour. Their words follow UI Scaling (uw), and each button is
    // as wide as its word.
    auto question=[&](const std::string& left_word,const std::string& right_word,bool right_lit) {
        static const float black[3]={0,0,0},danger[3]={0.93f,0.33f,0.28f};
        const float panel[3]={theme.ground[0]*0.45f,theme.ground[1]*0.45f,theme.ground[2]*0.45f};
        auto fill=[&](float x,float y,float w,float h,const float* c,float a) {
            const int x0=int(std::lround(x)),y0=int(std::lround(y));
            rect(layer,x0,y0,std::max(1,int(std::lround(x+w))-x0),std::max(1,int(std::lround(y+h))-y0),c,a);
        };
        auto ring=[&](float x,float y,float w,float h,const float* c) {   // outside the box, as the VRX Pro's
            const float t=2*uw;
            fill(x-t,y-t,w+2*t,t,c,1); fill(x-t,y+h,w+2*t,t,c,1); fill(x-t,y,t,h,c,1); fill(x+w,y,t,h,c,1);
        };
        const float W=float(width_),H=float(height_);
        fill(0,0,W,H,black,0.6f);
        // Each button as wide as its word and a margin, at least 9% of the
        // screen; the panel just around them (hud/osd_gallery.cpp, the same).
        const float bh=66*uw,gx=0.012f*W,pad=0.02f*W;
        auto width_of=[&](const std::string& word){ return std::min(0.3f*W,std::max(0.09f*W,text_.canvas_advance(word,30*uw)+48*uw)); };
        const float lw=width_of(left_word),rw=width_of(right_word);
        const float pw=lw+rw+gx+2*pad,ph=bh+2*pad*0.8f;
        const float px=(W-pw)*0.5f,py=(H-ph)*0.5f,by=py+(ph-bh)*0.5f;
        fill(px,py,pw,ph,panel,0.98f); ring(px,py,pw,ph,theme.quiet);
        auto button=[&](float x,float bw,const std::string& word,bool lit,const float* lit_fill) {
            fill(x,by,bw,bh,lit?lit_fill:panel,1); ring(x,by,bw,bh,lit?lit_fill:theme.quiet);
            const float size=fit(word,30*uw,bw-16*uw);
            text_.canvas(layer,word,x+(bw-text_.canvas_advance(word,size))*0.5f,by+bh*0.5f+11*uw,size,false,
                         lit?theme.ground:theme.text,1);
        };
        button(px+pad,lw,left_word,!right_lit,theme.accent);
        button(px+pad+lw+gx,rw,right_word,right_lit,danger);
    };
    if(!model_.gallery_delete_name.empty())
        question("CANCEL","DELETE",model_.gallery_delete_chosen);
}
lv_area_t View::menu_reveal(float progress) const {
    const float p = std::clamp(progress, 0.0f, 1.0f), e = p * p * (3 - 2 * p);
    const float fh = std::tan(0.785f / 2) * 3.2f;
    const float top = (fh - canopy::screen_frame(width_, height_).MY(456)) / (2 * fh) * height_;
    const int y = int(std::lround(top + (height_ * 0.06f - top) * e));
    const int h = int(std::lround(height_ - top + (height_ * 0.92f - (height_ - top)) * e));
    const int w = int(std::lround(width_ * (0.31f + 0.03f * e)));
    const int x = active_menu_side_ ? width_ - w : 0;
    return {x, y, x + w - 1, y + h - 1};
}
View::MenuLayout View::menu_layout(const Model& menu_model,int w,int h) const {
    const float u=height_/1080.0f*menu_model.ui_scale/10.0f;
    const float pad=22*u,row_h=50*u,list_top=pad+78*u;
    const auto rows=menu_model.rows(now_);
    const float extra=menu_model.stage==MenuStage::Edit?80*u:0;
    std::vector<std::string> help_lines;
    // Wrapped to the open panel's width before it was rounded to pixels
    // (0.34 of the screen, menu_reveal), as the VRX Pro wraps its float
    // width: at 1080p 652.8 px, not 653, so the same word breaks a line.
    const float open_w = width_ * 0.34f;
    const float wrap_w = (std::fabs(open_w - float(w)) < 1.0f ? open_w : float(w)) - 2 * pad;
    // As the VRX Pro's (hud/hud_menu.cpp): what the arrows changed and OK
    // has not sent ("Pending: from -> to") in the accent, the row's own words,
    // then its warning in amber under them.
    std::vector<int> help_kinds;
    auto wrap = [&](const std::string& text, int kind) {
        std::istringstream paragraphs(text);
        std::string paragraph;
        while (std::getline(paragraphs, paragraph) && help_lines.size() < 10) {
            std::istringstream words(paragraph); std::string word, line;
            while (words >> word) {
                const auto candidate = line.empty() ? word : line + " " + word;
                if (!line.empty() && text_.canvas_advance(candidate,18*u) > wrap_w) {
                    help_lines.push_back(line); help_kinds.push_back(kind); line.clear();
                    if (help_lines.size() >= 10) break;
                }
                line = line.empty() ? word : line + " " + word;
            }
            if (!line.empty() && help_lines.size() < 10) { help_lines.push_back(line); help_kinds.push_back(kind); }
        }
    };
    const std::string help = menu_model.selected_help(now_);
    const size_t cut = help.rfind(". OK applies it.\n");
    if (cut != std::string::npos) { wrap(help.substr(0, cut + 16), 1); wrap(help.substr(cut + 17), 0); }
    else wrap(help, 0);
    if (menu_model.selected >= 0 && menu_model.selected < int(rows.size()) && !rows[menu_model.selected].warning.empty())
        wrap(rows[menu_model.selected].warning, 2);
    const float help_y = h - pad - 18 * 1.4f * u * help_lines.size();
    const float list_bottom = help_y - 20 * u;
    const int n = int(rows.size()), selected = menu_model.selected;
    std::vector<float> heights(rows.size(), row_h);
    std::vector<std::vector<std::string>> wrapped(rows.size());
    const float list_size = kListText * u, line_h = list_size * 1.4f;
    bool taller = false;
    for (int i = 0; i < n; ++i) {
        if (rows[i].heading || rows[i].id != "caps") continue;
        wrapped[i] = wrap_list(rows[i].value, w - 2 * pad, [&](const std::string& t) { return text_.canvas_advance(t, list_size); });
        heights[i] = std::max(row_h, line_h * wrapped[i].size() + row_h - line_h);
        taller = taller || heights[i] > row_h;
    }
    const float room = list_bottom - list_top - extra;
    int visible = std::clamp(int(room / row_h), 3, 16);
    int start = std::clamp(selected - (visible - 1) / 2, 0, std::max(0, n - visible));
    if (taller) {
        // Rows of their own heights: the selected one in, then as many as fit
        // after it, then before it.
        auto span = [&](int a, int b) { float t = 0; for (int r = a; r < b; ++r) t += heights[r]; return t; };
        while (start < selected && span(start, selected + 1) > room) ++start;
        float used = 0; visible = 0;
        while (start + visible < n && visible < 16 && (used + heights[start + visible] <= room || start + visible <= selected))
            used += heights[start + visible++];
        while (start > 0 && start + visible >= n && visible < 16 && used + heights[start - 1] <= room) { --start; ++visible; used += heights[start]; }
    }
    return {u,help_y,pad,row_h,list_top,extra,start,visible,rows,help_lines,heights,wrapped,help_kinds};
}
void View::draw_menu(lv_layer_t* layer) {
    const auto& menu_model = menu_preview_ ? *menu_preview_ : model_;
    const auto& th = hud_theme_at(model_.theme);
    const auto reveal = menu_reveal(menu_progress_);
    const int x = reveal.x1, y = reveal.y1, w = reveal.x2 - x + 1, h = reveal.y2 - y + 1;
    if (!capturing_menu_ && menu_snapshot_ && menu_progress_ == 1) {
        lv_draw_image_dsc_t d; lv_draw_image_dsc_init(&d); d.src = menu_snapshot_;
        lv_area_t image_area{active_menu_side_ ? width_ - lv_obj_get_width(menu_) : 0, 0, 0, height_ - 1};
        image_area.x2 = image_area.x1 + int(menu_snapshot_->header.w) - 1;
        lv_draw_image(layer, &d, &image_area);
        return;
    }
    if(!capture_layout_ && (!frame_layout_ || frame_layout_->model!=&menu_model ||
                            frame_layout_->width!=w || frame_layout_->height!=h))
        frame_layout_=FrameLayout{&menu_model,w,h,menu_layout(menu_model,w,h)};
    const auto& layout=capture_layout_?*capture_layout_:frame_layout_->layout;
    const float u=layout.u;
    const float pad=layout.pad,row_h=layout.row_h;
    // A rectangle's edges at the nearest pixel to where the VRX Pro puts them.
    auto box = [&](float bx, float by, float bw, float bh, const float* c, float a, int border = 0) {
        const int x0 = int(std::lround(bx)), y0 = int(std::lround(by));
        rect(layer, x0, y0, std::max(1, int(std::lround(bx + bw)) - x0), std::max(1, int(std::lround(by + bh)) - y0), c, a, border);
    };
    const float ground_alpha = 0.94f * std::min(1.0f, menu_progress_ * 1.6f);
    if (layer && store_solid_ground(layer)) {
        lv_area_t pieces[5];
        for (int i = 0, n = carve(reveal, solid_.data(), solids_, pieces); i < n; ++i)
            rect(layer, pieces[i].x1, pieces[i].y1, pieces[i].x2 - pieces[i].x1 + 1, pieces[i].y2 - pieces[i].y1 + 1, th.ground, ground_alpha);
    } else rect(layer, x, y, w, h, th.ground, ground_alpha);
    rect(layer, x, y, w, std::max(1, int(3 * u)), th.accent, menu_progress_);
    if (menu_progress_ <= 0.5f) return;
    const float content_alpha = (menu_progress_ - 0.5f) * 2;
    text_.canvas(layer, active_menu_side_ ? "AIR UNIT" : "GROUND UNIT", pad, pad + 14 * u, 15 * u, false, th.accent, content_alpha, x, y);
    float tab_x = pad;
    const auto tabs = menu_model.side_tabs();
    // The section names share the blade's width: at the larger scales they
    // are set smaller (with their gaps) rather than run off its edge.
    float tab_size = 21 * u, tab_gap = 26 * u, tabs_width = tab_gap * (int(tabs.size()) - 1);
    for (int tab : tabs) tabs_width += text_.canvas_advance(Model::tab_name(tab), tab_size);
    if (tabs_width > w - 2 * pad && tabs_width > 0) { const float k = 0.97f * (w - 2 * pad) / tabs_width; tab_size *= k; tab_gap *= k; }
    for (int tab : tabs) {
        const std::string title = Model::tab_name(tab);
        const float tw = text_.canvas_advance(title,tab_size);
        // The others at 0.8, as the VRX Pro's (hud/hud_menu.cpp).
        text_.canvas(layer, title, tab_x, pad + 52 * u, tab_size, false,
                      tab == menu_model.tab ? th.text : th.quiet, content_alpha * (tab == menu_model.tab ? 1.0f : 0.8f), x, y);
        if (tab == menu_model.tab) box(x + tab_x, y + pad + 61 * u, tw, std::max(1.0f, 3 * u), th.accent, content_alpha);
        tab_x += tw + tab_gap;
    }
    const float list_top=layout.list_top;
    box(x + pad, y + list_top - 6 * u, w - 2 * pad, 1, th.quiet, 0.3f);
    const auto& rows=layout.rows;
    const bool editing = menu_model.stage == MenuStage::Edit;
    const float extra=layout.extra;
    const auto& help_lines=layout.help_lines;
    const float help_y=layout.help_y,list_bottom=help_y-20*u;
    const int start=layout.start,visible=layout.visible;
    const float lit[] = {std::min(1.0f, th.ground[0] * 1.6f), std::min(1.0f, th.ground[1] * 1.6f), std::min(1.0f, th.ground[2] * 1.6f)};
    // LVGL draws the blade once per damaged area: leave out rows whose band
    // (with a row of margin for glyphs) lies outside the area drawn now.
    // With no layer (warming the text cache), every row.
    const lv_area_t all{0, 0, width_ - 1, height_ - 1};
    const auto& clip = layer ? layer->_clip_area : all;
    auto outside = [&](float top, float bottom) { return y + bottom + row_h < clip.y1 || y + top - row_h > clip.y2; };
    float ry = list_top;
    for (int i = start; i < std::min(int(rows.size()), start + visible); ++i) {
        const float band = layout.heights[i] + (i == menu_model.selected && editing ? extra : 0);
        if (outside(ry, ry + band)) { ry += rows[i].heading ? row_h : band; continue; }
        if (rows[i].heading) {
            text_.canvas(layer, rows[i].name, pad, ry + row_h * 0.72f, 15 * u, false, th.quiet, 0.9f * content_alpha, x, y);
            box(x + pad, y + ry + row_h * 0.86f, w - 2 * pad, 1, th.quiet, 0.3f * content_alpha);
            ry += row_h; continue;
        }
        const bool selected = i == menu_model.selected;
        const bool expanded = selected && editing;
        const float rh = layout.heights[i] + (expanded ? extra : 0);
        if (selected) {
            box(x + pad / 2, y + ry + 2, w - pad, rh - 4, lit, 0.95f * content_alpha);
            box(x + pad / 2, y + ry + 2, w - pad, rh - 4, th.accent, content_alpha, std::max(1, int(std::lround(3 * u))));
        }
        if (!layout.wrapped[i].empty()) {
            // A list (AIR UNIT > CAPABILITIES): its lines under its heading,
            // at the values' size, as the VRX Pro draws it.
            const float list_size = kListText * u, line_h = list_size * 1.4f;
            for (size_t l = 0; l < layout.wrapped[i].size(); ++l)
                text_.canvas(layer, layout.wrapped[i][l], pad, ry + (row_h - line_h) * 0.5f + line_h * l + line_h * 0.5f + list_size * 0.36f,
                             list_size, false, th.text, content_alpha * (selected ? 1 : 0.82f), x, y);
            ry += rh; continue;
        }
        const float baseline = ry + row_h * 0.5f + 23 * u * 0.36f;
        text_.canvas(layer, rows[i].name, pad, baseline, 23 * u, false, rows[i].disabled ? th.quiet : th.text, content_alpha * (selected || rows[i].disabled ? 1 : 0.82f), x, y);
        if (expanded) {
            const int current = menu_model.option_index(), n = int(rows[i].options.size());
            for (int delta = -1; delta <= 1; ++delta) {
                const int choice = current + delta;
                if (choice < 0 || choice >= n) continue;
                const float size = (delta == 0 ? 30 : 18) * u;
                text_.canvas(layer, rows[i].options[choice], w - pad, ry + rh * 0.5f + delta * 34 * u + size * 0.36f,
                             size, true, delta == 0 ? th.accent : th.quiet, content_alpha * (delta == 0 ? 1 : 0.7f), x, y);
            }
            ry += rh; continue;
        }
        const float available = w - 2 * pad - text_.canvas_advance(rows[i].name,23*u) - 16 * u;
        const float value_width = text_.canvas_advance(rows[i].value,20*u);
        const float size = value_width > available && available > 0 ? std::max(12 * u, 20 * u * available / value_width) : 20 * u;
        text_.canvas(layer, rows[i].value + (menu_model.pending(rows[i].id) ? " *" : ""), w - pad, baseline, size, true,
                     // Quiet only for a reading: an action's value is live text, as on the VRX Pro (hud/hud_menu.cpp).
                     rows[i].disabled ? th.quiet : selected ? th.accent : (rows[i].editable || rows[i].action) ? th.text : th.quiet, content_alpha * (selected ? 1 : 0.85f), x, y);
        ry += rh;
    }
    if (!help_lines.empty()) box(x + pad, y + help_y - 10 * u, w - 2 * pad, 1, th.quiet, 0.35f * content_alpha);
    const float help_color[] = {th.text[0] * 0.7f, th.text[1] * 0.7f, th.text[2] * 0.7f};
    const float help_amber[] = {0.95f, 0.79f, 0.30f};
    for (size_t i = 0; i < help_lines.size(); ++i) {
        const float line = help_y + 18 * 1.4f * u * i + 18 * 0.9f * u;
        const int kind = i < layout.help_kinds.size() ? layout.help_kinds[i] : 0;
        const float* hue = kind == 1 ? th.accent : kind == 2 ? help_amber : help_color;
        if (!outside(line, line)) text_.canvas(layer, help_lines[i], pad, line, 18 * u, false, hue, content_alpha, x, y);
    }
    auto arrow = [&](float cy, bool up) {
        if (!layer) return;
        lv_draw_triangle_dsc_t tri; lv_draw_triangle_dsc_init(&tri);
        const int cx = x + w / 2, sy = y + int(cy), size = std::max(1, int(6 * u));
        tri.p[0] = {cx - size, sy + (up ? size / 2 : -size / 2)};
        tri.p[1] = {cx + size, tri.p[0].y}; tri.p[2] = {cx, sy + (up ? -size / 2 : size / 2)};
        tri.bg_color = color(th.quiet); tri.bg_opa = opacity(0.8f * content_alpha); lv_draw_triangle(layer, &tri);
    };
    if (start > 0) arrow(list_top + 2 * u, true);
    if (start + visible < int(rows.size())) arrow(list_bottom + 6 * u, false);

}
void View::update(uint64_t now) {
    menu_damage_applied_=false; frame_layout_.reset();
    apply_scale();
    text_.begin_frame(); const bool idle_reloaded = idle_.prepare(model_, now);
    // A reloaded artwork has the wordmark centred: put it back where it was.
    if (idle_reloaded && title_dx_) { lv_area_t dirty; idle_.set_title_dx(title_dx_, &dirty); }
    now_ = now;
    // The stats page opened from the STATS tile is drawn under the gallery:
    // the strip goes while it is up.
    const bool gallery=!model_.stats_open && (model_.scene==SceneMode::GalleryBrowse ||
        (model_.scene==SceneMode::GalleryPlayback && model_.playback_controls_visible));
    hidden(gallery_,!gallery);
    if(!gallery) drop_scaled(true);
    // Out of the gallery, its previews go too (the main loop empties the
    // thumbnail cache then): kept, they held over a megabyte for nothing.
    // Hidden objects draw nothing, and update() runs between refreshes.
    if(model_.scene!=SceneMode::GalleryBrowse && model_.scene!=SceneMode::GalleryPlayback) {
        if(!thumbnails_.empty() || live_picture_.image) lv_obj_invalidate(gallery_);
        for(auto& [name,p]:thumbnails_) set_picture(p,nullptr);
        thumbnails_.clear(); set_picture(live_picture_,nullptr);
    }
    if(model_.scene!=SceneMode::GalleryBrowse || model_.stats_open) {
        stats_tile_view_.reset(); set_picture(stats_tile_live_,nullptr);
    }
    if(gallery) {
        const bool strip=model_.scene==SceneMode::GalleryBrowse;
        // The previews the main loop holds (the tiles near the screen): the
        // others go.
        bool changed=false;
        // A preview come or gone redraws its own tile only (none off the screen).
        const gallery::Rect full{width_*0.5f,height_*0.5f,float(width_),float(height_)};
        auto redraw_tile=[&](const std::string& name) {
            const auto& recs=model_.backend.recordings;
            const auto at=std::find_if(recs.begin(),recs.end(),[&](const auto& c){return c.name==name;});
            if(at==recs.end()){changed=true;return;}
            const int i=model_.gallery_live()-1-int(at-recs.begin());
            const auto r=gallery::tile_rect(model_.gallery_place(),i,false,width_,height_,full);
            const lv_area_t area{std::max(0,int(r.x-r.w*0.5f)-8),std::max(0,int(r.y-r.h*0.5f)-8),
                                 std::min(width_-1,int(r.x+r.w*0.5f)+8),std::min(height_-1,int(r.y+r.h*0.5f)+8)};
            if(area.x1<=area.x2 && area.y1<=area.y2) lv_obj_invalidate_area(gallery_,&area);
        };
        for(auto it=thumbnails_.begin();it!=thumbnails_.end();) {
            const auto clip=std::find_if(model_.backend.recordings.begin(),model_.backend.recordings.end(),
                                         [&](const auto& c){return c.name==it->first;});
            if(strip && clip!=model_.backend.recordings.end() && clip->thumbnail) {++it;continue;}
            if(strip)redraw_tile(it->first);else changed=true;
            set_picture(it->second,nullptr);it=thumbnails_.erase(it);
        }
        if(strip) for(const auto& clip:model_.backend.recordings) if(clip.thumbnail) {
            auto& p=thumbnails_[clip.name];
            if(p.image!=clip.thumbnail) {set_picture(p,clip.thumbnail);redraw_tile(clip.name);}
        }
        const auto live=strip?model_.backend.live_picture:nullptr;
        // The STATS tile's still: a new view takes the live picture as it is
        // then, and an empty slot the first one to come.
        if(strip && model_.backend.stats_still!=stats_tile_view_) {
            stats_tile_view_=model_.backend.stats_still;
            set_picture(stats_tile_live_,live);changed=true;
        } else if(strip && stats_tile_view_ && !stats_tile_live_.image && live) {
            set_picture(stats_tile_live_,live);changed=true;
        }
        if(live!=live_picture_.image) {
            set_picture(live_picture_,live);
            // Only the live tile, unless the whole strip is drawn anyway.
            if(!changed) {
                const auto r=gallery::tile_rect(model_.gallery_place(),model_.gallery_live(),true,width_,height_,
                                                {width_*0.5f,height_*0.5f,float(width_),float(height_)});
                const lv_area_t area{std::max(0,int(r.x-r.w*0.5f)-8),std::max(0,int(r.y-r.h*0.5f)-8),
                                     std::min(width_-1,int(r.x+r.w*0.5f)+8),std::min(height_-1,int(r.y+r.h*0.5f)+8)};
                if(area.x1<=area.x2 && area.y1<=area.y2) lv_obj_invalidate_area(gallery_,&area);
            }
        }
        if(changed) lv_obj_invalidate(gallery_);
        // Ahead of the next key, then the copies no redraw or neighbour wants
        // go. Not in the frame a key moved the selection: that one draws the
        // move first, the next scales.
        if(strip) {
            if(prescaled_for_==model_.gallery_selected)prescale_neighbours();
            else prescaled_for_=model_.gallery_selected;
        }
        drop_scaled(false);
        std::ostringstream signature;
        signature<<int(model_.scene)<<':'<<model_.gallery_selected<<':'<<model_.theme<<':'<<model_.feedback<<':'
            <<model_.gallery_delete_name<<':'<<model_.gallery_delete_chosen<<':'
            <<model_.backend.playback_position_us/100000<<':'<<model_.backend.playback_duration_us/1000000<<':'<<model_.backend.playback_seeking<<':'
            <<model_.playback_hud_enabled<<bool(model_.backend.playback_hud)<<model_.backend.playback_overlay<<model_.backend.playback_telemetry_error<<model_.backend.playback_paused<<':'<<model_.backend.media.playback_id<<':'<<model_.backend.playback_error;
        if(model_.scene==SceneMode::GalleryBrowse) {
            for(const auto& clip:model_.backend.recordings)signature<<clip.name<<':'<<clip.bytes<<':'<<int(clip.duration_s)<<';';
            // The live tile's badge: LIVE or LAST FRAME.
            signature<<"live:"<<model_.backend.media.video_fresh(now)<<bool(model_.backend.live_picture);
            signature<<"stats:"<<stats_tile_view_.get()<<':'<<stats_tile_live_.image.get();
        }
        if(signature.str()!=gallery_signature_) {
            const auto next=signature.str();
            if(model_.scene==SceneMode::GalleryPlayback && gallery_signature_.rfind(std::to_string(int(SceneMode::GalleryPlayback))+":",0)==0) {
                const lv_area_t header{0,0,width_-1,std::min(height_-1,int(200.0f*unit()))};
                lv_obj_invalidate_area(gallery_,&header);
            } else lv_obj_invalidate(gallery_);
            gallery_signature_=next;
        }
    }
    const bool replay=model_.scene==SceneMode::GalleryPlayback;
    const auto& grid=replay?model_.backend.playback_grid:model_.backend.bf_grid;
    const bool bf=model_.bf_osd && model_.hud_visible() && (replay?model_.backend.playback_osd_fresh:model_.backend.serial.fresh(now));
    bf_.update(bf_object_,grid,bf,color(hud_theme_at(model_.theme).text));
    // SYSTEM > Debug's figures: its words made again only when what they say changes (once a second).
    const bool res_on=model_.fps_counter, res_rec=model_.backend.media.recording;
    if(res_on!=res_on_ || res_rec!=res_rec_ || model_.backend.frame_rate!=res_rate_ || model_.backend.resources!=res_figures_ ||
       old_theme_!=model_.theme) {
        res_on_=res_on; res_rec_=res_rec; res_rate_=model_.backend.frame_rate; res_figures_=model_.backend.resources;
        resource_lines_=res_on?resource_lines(res_rate_,res_figures_,res_rec):std::vector<ResourceLine>();
        lv_obj_invalidate(fps_object_);
    }
    auto clock=replay?(model_.hud_visible() && model_.clock?model_.backend.playback_clock:std::string()):model_.clock_text(std::time(nullptr),now);
    auto hud_data = controller_.hud_data(now);
    if (model_.prompt != prompt_shown_ || (!prompt_shown_.empty() && prompt_theme_ != model_.theme)) {
        prompt_shown_ = model_.prompt; prompt_theme_ = model_.theme;
        hidden(prompt_object_, prompt_shown_.empty());
        // Over everything, the HUD's objects included (made again as its layout changes).
        if (!prompt_shown_.empty()) lv_obj_move_foreground(prompt_object_);
        lv_obj_invalidate(prompt_object_);
    }
    if(clock!=clock_text_ || old_theme_!=model_.theme) {
        clock_text_=clock; lv_obj_invalidate(clock_);
    }
    hud_->update(hud_data, now);
    sync_hud_objects();
    const bool hud_changed = hud_revision_ != hud_->revision();
    const float dt = last_tick_ ? std::min(0.1f, float(now - last_tick_) / 1000000) : 0;
    last_tick_ = now;
    // The canopy awake and a side being picked, as on the VRX Pro: the picked
    // blade lifts a little and the other sinks. A stall is not a leap.
    const float step = std::min(dt, 1.0f / 30.0f);
    const bool picking = model_.menu_open && model_.stage == MenuStage::Pick && !model_.channel_open && !model_.library_open;
    const float old_wake = wake_;
    const auto old_lift_px = lift_px_;
    wake_ = canopy::ease_to(wake_, model_.menu_open ? 1.0f : 0.0f, canopy::kWakeTau, step);
    for (int side = 0; side < 2; ++side) {
        lift_[side] = canopy::ease_to(lift_[side], canopy::pick_lift_target(picking, model_.side == side), canopy::kLiftTau, step);
        // A lift of 1 is kLiftHalfHeights of the half height, up the screen,
        // at the screen plane. The VRX Pro lifts the wing in the world, so
        // its panel, nearer than that plane, moves more: the wing here moves
        // as one layer, by what the VRX Pro's moves at the middle of the
        // blade's text (the wedge's middle stop, on its mid-line).
        const float gain = canopy::project_gain(width_, height_, side == 0, canopy::kWedgeX[1], canopy::kWedgeTop[3], ui_scale_);
        lift_px_[side] = -int(std::lround(lift_[side] * gain * canopy::kLiftHalfHeights * height_ * 0.5f));
    }
    const bool pick_moving = wake_ != old_wake || lift_px_ != old_lift_px ||
                             wake_ != (model_.menu_open ? 1.0f : 0.0f) ||
                             lift_[0] != canopy::pick_lift_target(picking, model_.side == 0) ||
                             lift_[1] != canopy::pick_lift_target(picking, model_.side == 1);
    const float pixels_per_world=height_/(2*std::tan(.785f/2)*3.2f);
    const bool motion=model_.hud_visible() && model_.dynamic && !model_.menu_open;
    const float dx=replay?model_.backend.playback_dx:model_.backend.hud_dx;
    const float dy=replay?model_.backend.playback_dy:model_.backend.hud_dy;
    // The native software HUD moves without resampling its cached images.
    // Preserve bank telemetry for recording, but keep live and replay panels level.
    const std::array<int,2> offset{motion?int(std::lround(dx*pixels_per_world)):0,
        motion?-int(std::lround(dy*pixels_per_world)):0};
    if(offset!=motion_offset_ || lift_px_!=old_lift_px) {
        for(size_t i=0;i<hud_objects_.size();++i) {
            auto* object=hud_objects_[i];
            const auto role=hud_layout_.regions[i].role;
            const int lift=role==hud_ipc::Role::LeftWing?lift_px_[0]:role==hud_ipc::Role::RightWing?lift_px_[1]:0;
            const int old_lift=role==hud_ipc::Role::LeftWing?old_lift_px[0]:role==hud_ipc::Role::RightWing?old_lift_px[1]:0;
            if(offset[0]!=motion_offset_[0]) lv_obj_set_style_translate_x(object,offset[0],0);
            if(offset[1]+lift!=motion_offset_[1]+old_lift) lv_obj_set_style_translate_y(object,offset[1]+lift,0);
        }
        // LVGL invalidates both the old and new bounds; no full-screen damage.
        motion_offset_=offset;
    }
    const int warning = model_.link_edge_warning ? (replay?model_.backend.playback_warning:controller_.link_warning()) : 0;
    const float edge_target = warning && model_.hud_visible() ? 1 : 0;
    edge_fade_ = canopy::edge_fade(edge_fade_, edge_target, dt);
    const int prior_level = edge_level_;
    if (warning) edge_level_ = warning;
    const uint64_t breath_us = replay?model_.backend.playback_position_us:now;
    const float breath = edge_breath_.at(warning, breath_us);
    // The breath is re-read at 30 Hz at most (replay may seek back); a new
    // warning or level takes it at once, and the fade below is every frame.
    if (warning != edge_warning_ || prior_level != edge_level_ || !edge_pulse_valid_ ||
        breath_us < edge_pulse_us_ || breath_us - edge_pulse_us_ >= canopy::kEdgePulseEveryUs) {
        edge_pulse_ = breath; edge_pulse_us_ = breath_us; edge_pulse_valid_ = true;
    }
    edge_warning_ = warning;
    const float pulse = edge_level_ ? edge_pulse_ : 1;   // amber and red both breathe
    const int edge_opacity = int(255 * edge_rail::kStrength * edge_fade_ * pulse);
    if (edge_opacity != edge_opacity_ || prior_level != edge_level_) {
        edge_opacity_ = edge_opacity;
        for (auto* object : edge_objects_) lv_obj_invalidate(object);
    }
    const bool unfolded = model_.menu_open && model_.stage != MenuStage::Pick;
    // Do not rebuild on telemetry changes during motion. A bounded snapshot
    // is refreshed in the picker or when the fully opened content changes.
    // Keep the outgoing blade intact during closure, even though the model has
    // already returned to Pick (or the user changes the next side quickly).
    // In the picker, not while it moves: the blade's snapshot is tens of
    // milliseconds of text on the AR9311, and in the frame the picker opened
    // (or a side was picked) it stalled the lift. Once the picker is still it
    // costs a frame nobody sees move. An Enter before that unfolds the blade
    // drawn live, and the snapshot comes once it is open; the last menu's
    // preview goes as the menu opens, so the unfold never shows it.
    if (model_.menu_open && !old_menu_) menu_preview_.reset();
    if (!model_.channel_open && model_.menu_open &&
        ((menu_progress_ == 0 && !pick_moving) || (unfolded && menu_progress_ == 1))) prepare_menu_snapshot();
    const float target = unfolded ? 1 : 0;
    const auto old_reveal = menu_reveal(menu_progress_);
    const float next = model_.hud_visible() ? menu_progress_ + std::clamp(target - menu_progress_, -dt / 0.24f, dt / 0.24f) : 0;
    const bool moving = next != menu_progress_;
    const bool wing_visibility_changed = (menu_progress_ == 0) != (next == 0);
    // The wordmark and "Ready" move into the part of the picture an unfolded
    // blade leaves free, as on the VRX Pro (draw_idle_title: 0.34 of the
    // half-width, eased), and back as it folds. Not for the channel page or
    // the trick library, which are not a blade up one side.
    const bool title_aside = unfolded && !model_.channel_open && !model_.library_open;
    if (title_aside) title_side_ = model_.side;
    title_open_ = std::clamp(title_open_ + std::clamp((title_aside ? 1.0f : 0.0f) - title_open_, -dt / 0.24f, dt / 0.24f), 0.0f, 1.0f);
    const float title_ease = title_open_ * title_open_ * (3 - 2 * title_open_);
    const int title_dx = int(std::lround((title_side_ == 0 ? 1 : -1) * title_ease * 0.17f * width_));
    const bool title_moving = title_dx != title_dx_;
    if (title_moving) {
        lv_area_t dirty;
        if (idle_.set_title_dx(title_dx, &dirty)) lv_obj_invalidate_area(idle_object_, &dirty);
        title_dx_ = title_dx;
        lv_obj_invalidate(status_);
    }
    animating_ = moving || pick_moving || title_moving || model_.visual.animating || edge_fade_ != edge_target || (edge_fade_ > 0 && edge_level_ > 0);
    menu_progress_ = next;
    if (unfolded) active_menu_side_ = model_.side;
    const bool right_side = active_menu_side_ != 0;
    const int menu_w = lv_obj_get_width(menu_);
    const int mx = right_side ? width_ - menu_w : 0;
    if (moving || old_tab_ != model_.tab || model_.menu_version != menu_version_) lv_obj_set_pos(menu_, mx, 0);
    hidden(menu_, next <= 0 || model_.channel_open || model_.library_open || model_.stats_open);
    // The picker fades back in as the blade folds into the canopy.
    hidden(picker_, model_.channel_open || model_.library_open || model_.stats_open || menu_progress_ == 1 ||
                    (!model_.menu_open && menu_progress_ == 0 && wake_ == 0));
    hidden(channel_,!model_.channel_open);
    if(model_.channel_open && (old_channel_!=model_.channel_open || channel_revision_!=model_.backend.channels.revision ||
                              menu_version_!=model_.menu_version || old_theme_!=model_.theme)) lv_obj_invalidate(channel_);
    old_channel_=model_.channel_open; channel_revision_=model_.backend.channels.revision;
    // The idle status word: "HD Ready" shows wherever the idle artwork does;
    // the pairing window's words whatever is up (its results come with a
    // link). Repaint it when it appears, the bind state or its countdown
    // changes, or the theme changes.
    const bool show_status = (idle_.paints(model_, now_) && !model_.backend.vrx.link_valid(now_)) ||
                             model_.bind_state != gnd::BIND_IDLE;
    hidden(status_, !show_status);
    if (show_status && (!old_status_ready_ || model_.bind_state != old_bind_state_ ||
                        model_.bind_secs_left != old_bind_secs_ || old_theme_ != model_.theme))
        lv_obj_invalidate(status_);
    old_status_ready_ = show_status; old_bind_state_ = model_.bind_state; old_bind_secs_ = model_.bind_secs_left;
    const auto& t = model_.backend.vrx;
    const auto& flight = model_.backend.flight;
    const bool flight_fresh = flight.stamp_us && now >= flight.stamp_us && now - flight.stamp_us < 2000000;
    const bool fresh = t.fresh(now), valid = t.link_valid(now);
    const bool hud_visible = model_.hud_visible();
    for (size_t i = 0; i < hud_objects_.size(); ++i)
        hidden(hud_objects_[i], !hud_visible || hud_layout_.regions[i].role == hud_ipc::Role::Status);
    const bool appearance = !initialized_ || old_theme_ != model_.theme || old_fresh_ != fresh || old_valid_ != valid || old_hud_visible_ != hud_visible;
    const bool data = !initialized_ || model_.backend.flight_version != flight_version_ || flight_fresh != old_flight_fresh_ ||
        t.connected != presented_.connected || t.mcs != presented_.mcs ||
        t.frequency_mhz != presented_.frequency_mhz || t.frequency_raw != presented_.frequency_raw || t.distance_raw != presented_.distance_raw ||
        t.quality_raw != presented_.quality_raw || t.voltage_mv != presented_.voltage_mv ||
        t.cpu_temperature_x100 != presented_.cpu_temperature_x100 || t.rf_temperature_raw != presented_.rf_temperature_raw;
    const bool menu = old_menu_ != model_.menu_open || old_tab_ != model_.tab || old_selected_ != model_.selected || model_.menu_version != menu_version_;
    const bool counters = t.status_frames != presented_.status_frames || t.unknown_frames != presented_.unknown_frames ||
                          t.bad_frames != presented_.bad_frames || model_.rejected_inputs != rejected_inputs_;
    if (appearance || (!moving && menu && !menu_damage_applied_) || (moving && next == 0) ||
        (!moving && !menu_snapshot_ && (data || (model_.menu_open && (model_.tab == 2 || model_.tab == 4 || model_.tab == 6) && counters))))
        lv_obj_invalidate(menu_);
    else if (moving) {
        // The content translates and fades with the blade, so the whole union
        // changes (not just its edges). Repaint its old and new bounds.
        lv_obj_invalidate_area(menu_, &old_reveal);
        const auto reveal = menu_reveal(next); lv_obj_invalidate_area(menu_, &reveal);
    }
    if (appearance || menu) lv_obj_invalidate(picker_);
    else if (wake_ != old_wake || lift_px_ != old_lift_px) {
        // The names fading in with the wake, or moving with their blade: where
        // each side's were painted, and the same moved by its blade's step. Not
        // the whole band: across the screen it is half a million pixels.
        if (picker_text_[0].x1 > picker_text_[0].x2 || picker_text_[1].x1 > picker_text_[1].x2) lv_obj_invalidate(picker_);
        else for (int side = 0; side < 2; ++side) {
            lv_area_t moved = picker_text_[side];
            const int dy = lift_px_[side] - old_lift_px[side];
            moved.y1 += dy; moved.y2 += dy;
            lv_obj_invalidate_area(picker_, &picker_text_[side]);
            if (dy) lv_obj_invalidate_area(picker_, &moved);
        }
    }
    else if (moving) {
        // The labels fade with the blade; the rest of the picker band is empty.
        if (picker_text_[0].x1 > picker_text_[0].x2 || picker_text_[1].x1 > picker_text_[1].x2) lv_obj_invalidate(picker_);
        else for (const auto& area : picker_text_) lv_obj_invalidate_area(picker_, &area);
    }
    if (appearance || (menu && next == 0)) {
        for (auto* object : hud_objects_) lv_obj_invalidate(object);
    } else {
        // Only the pixels the renderer changed, within each region it changed.
        if (hud_changed) for (size_t i = 0; i < hud_objects_.size(); ++i)
            if (hud_->changed_regions() & (1u << i)) {
                const auto d = hud_->damage(i);
                lv_area_t area; lv_obj_get_coords(hud_objects_[i], &area);
                const int64_t x1 = area.x1 + int64_t(d.x), y1 = area.y1 + int64_t(d.y);
                lv_area_t part{int32_t(std::min<int64_t>(x1, area.x2)), int32_t(std::min<int64_t>(y1, area.y2)),
                               int32_t(std::min<int64_t>(x1 + int64_t(d.width) - 1, area.x2)),
                               int32_t(std::min<int64_t>(y1 + int64_t(d.height) - 1, area.y2))};
                lv_obj_invalidate_area(hud_objects_[i], &part);
            }
        if (wing_visibility_changed) {
            for (size_t i = 0; i < hud_objects_.size(); ++i)
                if ((hud_layout_.regions[i].role == hud_ipc::Role::LeftWing && active_menu_side_ == 0) ||
                    (hud_layout_.regions[i].role == hud_ipc::Role::RightWing && active_menu_side_ == 1)) lv_obj_invalidate(hud_objects_[i]);
        }
    }
    const bool status_visible = model_.show_status(now);
    // Static artwork stays centered behind either menu; only visibility/theme or
    // acquisition text changes invalidate it.
    const bool idle_appearance = !initialized_ || old_fresh_ != fresh || old_valid_ != valid || old_hud_visible_ != hud_visible;
    // The idle screen's own changes: the zoom into the picture repaints it
    // every frame; the reveal's state changes it.
    const auto reveal = model_.reveal.state();
    const bool zooming = idle_.zooming(model_, now);
    if (zooming) animating_ = true;
    if (idle_reloaded || idle_appearance || status_visible != old_status_ || (valid && old_menu_ != model_.menu_open) ||
        zooming || reveal != old_reveal_) lv_obj_invalidate(idle_object_);
    old_status_ = status_visible; old_reveal_ = reveal;
    warm_menu_text(unfolded && !moving && !menu && !model_.channel_open && !model_.library_open && !model_.stats_open);
    presented_ = t; initialized_ = true;
    old_fresh_ = fresh; old_valid_ = valid; old_theme_ = model_.theme;
    old_menu_ = model_.menu_open; old_tab_ = model_.tab; old_selected_ = model_.selected;
    menu_version_ = model_.menu_version;
    old_hud_visible_ = hud_visible;
    rejected_inputs_ = model_.rejected_inputs;
    flight_version_ = model_.backend.flight_version; old_flight_fresh_ = flight_fresh;
    hud_revision_ = hud_->revision();
    update_replay_overlay();
    update_tricks(now);
    update_library(now);
    update_stats(now);
    plan_solid_ground();
    capture_overlay();
}
} // namespace kestrel_ui
