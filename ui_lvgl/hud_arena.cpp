// HUD Style ARENA on the software HUD: the VRX Pro's panels (hud/hud_arena.cpp)
// with the words every receiver gives them (ui/arena.hpp, carried in HudData),
// each side through its wing's yaw and the canopy's slant.
#include "hud_view.hpp"
#include "ui/hud_theme.hpp"

namespace kestrel_ui {
void HudView::arena_theme(int theme) {
    for (auto& a : arena_) {
        if (a.theme == theme) continue;
        lv_image_cache_drop(&a.image); lv_image_header_cache_drop(&a.image);
        a.pixels = arena_panel_pixels(a.mask, hud_theme_at(theme).ground);
        a.theme = theme;
        a.image = {};
        a.image.header.magic = LV_IMAGE_HEADER_MAGIC; a.image.header.cf = LV_COLOR_FORMAT_ARGB8888;
        a.image.header.w = a.mask.width; a.image.header.h = a.mask.height; a.image.header.stride = a.mask.width * 4;
        a.image.data_size = a.pixels.size(); a.image.data = a.pixels.data();
    }
}
// A small world rectangle (a bar's segment, the REC mark), as its wing sees
// it: the slanted quad the VRX Pro draws, one solid coverage mask (as the
// canopy's tracks: HudView::quad_mask), not LVGL's triangles, which dropped
// halves of quads this small, nor an upright box, whose sides showed against
// the VRX Pro's slant.
void HudView::arena_quad(lv_layer_t* layer, bool left, float x0, float y0, float x1, float y1, const float* rgb, float alpha) {
    const ArenaGeometry g(width_, height_, scale_, placement_);
    const QuadMask& mask = quad_mask({g.project(left, x0, y0), g.project(left, x1, y0), g.project(left, x1, y1), g.project(left, x0, y1)});
    if (mask.pixels.empty()) return;
    lv_draw_image_dsc_t image; lv_draw_image_dsc_init(&image);
    image.src = &mask.image;
    image.recolor = lv_color_make(uint8_t(rgb[0] * 255), uint8_t(rgb[1] * 255), uint8_t(rgb[2] * 255));
    image.recolor_opa = LV_OPA_COVER;
    image.opa = lv_opa_t(std::clamp(alpha * 255, 0.0f, 255.0f));
    lv_area_t area{mask.x, mask.y, mask.x + mask.width - 1, mask.y + mask.height - 1};
    lv_draw_image(layer, &image, &area);
}
void HudView::arena_panel(lv_layer_t* layer, bool left) {
    const auto& panel = data_.arena_panels[left ? 0 : 1];
    const auto& a = arena_[left ? 0 : 1];
    const ArenaGeometry g(width_, height_, scale_, placement_);
    if (!a.pixels.empty()) {
        lv_draw_image_dsc_t image; lv_draw_image_dsc_init(&image);
        image.src = &a.image;
        lv_area_t area{a.mask.x, a.mask.y, a.mask.x + a.mask.width - 1, a.mask.y + a.mask.height - 1};
        lv_draw_image(layer, &image, &area);
    }
    const float s = scale_, y0 = g.content_y();
    // The bars: segments from the edge inward on the right, as the VRX Pro's
    // stacked_bar runs them reversed there.
    using namespace arena;
    const int total = bar_segments(s);
    const float step = kSegment + kSpacing;
    for (const auto& bar : panel.bars) {
        const auto counts = segments(bar, total);
        float x = left ? g.bar_x(true) : g.bar_x(false) + kBarWidth * s - kSegment;
        const float y = y0 + bar.y * s, h = bar.height * s;
        for (size_t i = 0; i < counts.size(); ++i)
            for (int n = 0; n < counts[i]; ++n) {
                arena_quad(layer, left, x, y, x + kSegment, y + h, bar.parts[i].rgb.data(), 0.9f);
                x += left ? step : -step;
            }
    }
    const float x = g.content_x(left);
    text_.set_slant(false);   // as the panel: the wing's yaw, no canopy slant
    for (const auto& row : panel.rows) {
        const float y = y0 + row.y * s;
        const auto at = g.mockup(left, x, y);
        text_.panel(layer, row.text.text, left, at[0], at[1], row.size, !left, row.text.rgb.data(), 1);
        // The lead before the text: past its end on the left, before its
        // start on the right (both further from the edge).
        if (!row.lead.text.empty())
            text_.panel(layer, row.lead.text, left, at[0] + text_.design_advance(row.text.text, row.size), at[1],
                        row.size, !left, row.lead.rgb.data(), 1);
    }
    text_.set_slant(true);
}
} // namespace kestrel_ui
