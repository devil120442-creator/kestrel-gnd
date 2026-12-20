// A played recording's HUD, from its overlay track (ui/overlay_track.hpp):
// the layers overlay::Player holds, each drawn as LVGL draws them live -
// straight-alpha ARGB at its position plus offset, its opacity, its tint as a
// recolour of its alpha as an A8 mask (the link warning's white rails, as the
// live View draws them) - in z order. Only what
// changed is repainted: a layer's changed pixels, or all of it where it
// moved, faded, was tinted, came or went.
#include "view.hpp"

namespace kestrel_ui {
namespace {
lv_area_t layer_area(const overlay::Player::Shown& s, int x0, int y0, int x1, int y1) {
    const int ox = s.x + s.dx, oy = s.y + s.dy;
    return lv_area_t{int32_t(ox + x0), int32_t(oy + y0), int32_t(ox + x1 - 1), int32_t(oy + y1 - 1)};
}
bool same_place(const overlay::Player::Shown& a, const overlay::Player::Shown& b) {
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h && a.dx == b.dx && a.dy == b.dy && a.z == b.z &&
           a.opa == b.opa && a.r == b.r && a.g == b.g && a.b == b.b && a.pixels == b.pixels;
}
}  // namespace

void View::update_replay_overlay() {
    const bool on = replay_player_ && model_.scene == SceneMode::GalleryPlayback && model_.backend.playback_overlay &&
                    model_.playback_hud_enabled;
    if (!on) {
        if (replay_on_) {
            lv_obj_invalidate(replay_obj_);
            lv_obj_add_flag(replay_obj_, LV_OBJ_FLAG_HIDDEN);
            for (auto& d : replay_images_) if (d.data) { lv_image_cache_drop(&d); d = lv_image_dsc_t{}; }
            replay_versions_ = {};
            for (auto& a : replay_alpha_) std::vector<uint8_t>().swap(a);
            replay_shown_.clear();
            replay_on_ = false;
        }
        // Nothing of it drawn: what its layers let go of is freed here (a
        // sync sample's, a stopped playback's - 13 MB of a 1080p HUD's).
        if (replay_player_) replay_player_->release();
        return;
    }
    if (!replay_on_) { lv_obj_remove_flag(replay_obj_, LV_OBJ_FLAG_HIDDEN); replay_on_ = true; }
    std::vector<overlay::Player::Shown> now;
    if (!replay_player_->snapshot(now)) return;   // the worker on a sample: last frame's layers stand
    // What to repaint: each layer as it was where it moved, faded, went; its
    // changed pixels where it stayed.
    std::array<const overlay::Player::Shown*, 256> before{};
    for (const auto& s : replay_shown_) before[s.id] = &s;
    for (const auto& s : now) {
        const auto* b = before[s.id];
        before[s.id] = nullptr;
        if (!b || !same_place(*b, s)) {
            if (b) { const lv_area_t a = layer_area(*b, 0, 0, b->w, b->h); lv_obj_invalidate_area(replay_obj_, &a); }
            const lv_area_t a = layer_area(s, 0, 0, s.w, s.h); lv_obj_invalidate_area(replay_obj_, &a);
        } else if (s.dx0 < s.dx1 && s.dy0 < s.dy1) {
            const lv_area_t a = layer_area(s, s.dx0, s.dy0, s.dx1, s.dy1); lv_obj_invalidate_area(replay_obj_, &a);
        }
        auto& d = replay_images_[s.id];
        const bool tinted = s.r != 255 || s.g != 255 || s.b != 255;
        const bool was_mask = d.header.cf == LV_COLOR_FORMAT_A8;
        if (replay_versions_[s.id] != s.version || tinted != was_mask ||
            (!tinted && d.data != reinterpret_cast<const uint8_t*>(s.pixels))) {
            if (d.data) lv_image_cache_drop(&d);
            d = lv_image_dsc_t{};
            d.header.magic = LV_IMAGE_HEADER_MAGIC;
            d.header.w = uint32_t(s.w); d.header.h = uint32_t(s.h);
            if (tinted) {
                auto& a = replay_alpha_[s.id];
                a.resize(size_t(s.w) * s.h);
                for (size_t i = 0; i < a.size(); ++i) a[i] = uint8_t(s.pixels[i] >> 24);
                d.header.cf = LV_COLOR_FORMAT_A8; d.header.stride = uint32_t(s.w);
                d.data = a.data(); d.data_size = uint32_t(a.size());
            } else {
                std::vector<uint8_t>().swap(replay_alpha_[s.id]);
                d.header.cf = LV_COLOR_FORMAT_ARGB8888; d.header.stride = uint32_t(s.w) * 4;
                d.data = reinterpret_cast<const uint8_t*>(s.pixels);
                d.data_size = uint32_t(size_t(s.w) * s.h * 4);
            }
            replay_versions_[s.id] = s.version;
        }
    }
    for (const auto* b : before) if (b) {   // gone
        const lv_area_t a = layer_area(*b, 0, 0, b->w, b->h); lv_obj_invalidate_area(replay_obj_, &a);
        auto& d = replay_images_[b->id];
        if (d.data) lv_image_cache_drop(&d);
        d = lv_image_dsc_t{}; replay_versions_[b->id] = 0;
        std::vector<uint8_t>().swap(replay_alpha_[b->id]);
    }
    replay_shown_ = std::move(now);
}

void View::draw_replay_overlay(lv_layer_t* layer) {
    for (const auto& s : replay_shown_) {
        const auto& img = replay_images_[s.id];
        if (!img.data) continue;
        lv_draw_image_dsc_t d; lv_draw_image_dsc_init(&d);
        d.src = &img; d.opa = s.opa;
        if (s.r != 255 || s.g != 255 || s.b != 255) { d.recolor = lv_color_make(s.r, s.g, s.b); d.recolor_opa = LV_OPA_COVER; }
        const lv_area_t a = layer_area(s, 0, 0, s.w, s.h);
        lv_draw_image(layer, &d, &a);
    }
}
}  // namespace kestrel_ui
