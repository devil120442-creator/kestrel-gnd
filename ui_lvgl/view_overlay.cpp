// The recording's HUD overlay track (ui/overlay_track.hpp), taken from the
// View's own layers rather than from the composed screen: a diff of the screen
// costs ~58 MB/s of pixels during a link warning on the AR9311 (its glow is a
// fixed gradient at a pulsing opacity), the layers a few kilobytes.
//
// What is recorded, and how:
//   the HUD worker's regions (0-7, by index; not Status, which the View never
//     draws): their images where the worker says it changed them (its damage),
//     the Dynamic HUD's translate and the pick lift as offsets, shown where
//     draw_hud() draws them
//   the link-warning strips (8 top, 9 bottom): their baked alpha once, then
//     only an opacity and a tint (amber or red), as draw_edge() draws them
//   Betaflight's OSD (10): the screen rows whose cells changed, as the View
//     invalidates them, drawn again into a band
//   the clock (11): its area whenever its text or the theme changes
// Not recorded: the idle screen, the picker and blade, the channel page, the
// gallery, the trick score and pages, the prompt, the frame rate.
#include "view.hpp"
#include "ui/overlay_track.hpp"
#include "ui/clock.hpp"
#include "ui/hud_theme.hpp"
#include <algorithm>
#include <cstring>

namespace kestrel_ui {
void View::set_overlay(overlay::Encoder* encoder) {
    overlay_ = encoder;
    // A new recording: the track holds nothing yet (its first sample is a
    // sync sample anyway).
    overlay_layers_ = {};
    if (!overlay_) overlay_pixels_ = {};   // the band's buffer goes with the recording
    overlay_bf_grid_ = {};
    overlay_bf_span_ = {};
    overlay_clock_.clear();
    overlay_theme_ = -1;
}
bool View::overlay_snapshot(int what, int x, int y, int w, int h, std::vector<uint32_t>& out) {
    if (w <= 0 || h <= 0) return false;
    overlay_drawing_ = what;
    lv_obj_set_pos(overlay_capture_, x, y);
    lv_obj_set_size(overlay_capture_, w, h);
    // Drawn straight into out, as the HUD renderer draws into its regions:
    // no snapshot buffer of LVGL's and no copy of it (at 1080p a full-height
    // band was 8.3 MB of each, and the C library kept what it had grown).
    out.resize(size_t(w) * h);
    lv_draw_buf_t draw{};
    bool ok = lv_draw_buf_init(&draw, uint32_t(w), uint32_t(h), LV_COLOR_FORMAT_ARGB8888, uint32_t(w) * 4,
                               out.data(), uint32_t(out.size() * 4)) == LV_RESULT_OK &&
              lv_snapshot_take_to_draw_buf(overlay_capture_, LV_COLOR_FORMAT_ARGB8888, &draw) == LV_RESULT_OK;
    if (!ok) {   // a buffer LVGL wants larger (an object drawing past its box): its own, copied
        auto* buf = lv_snapshot_take(overlay_capture_, LV_COLOR_FORMAT_ARGB8888);
        if (buf) {
            for (int row = 0; row < h; ++row)
                std::memcpy(out.data() + size_t(row) * w, buf->data + size_t(row) * buf->header.stride, size_t(w) * 4);
            lv_draw_buf_destroy(buf);
            ok = true;
        }
    }
    overlay_drawing_ = 0;
    return ok;
}
void View::capture_overlay() {
    if (!overlay_ || !overlay_->started()) return;
    const uint64_t started = monotonic_us();
    const bool sync = overlay_->begin(now_);
    // Sizes are known once LVGL has laid the objects out (it does so lazily,
    // at the next refresh): now, as the refresh would.
    lv_obj_update_layout(screen_);
    struct Item { uint8_t id; lv_obj_t* object; };
    std::vector<Item> items;
    for (size_t i = 0; i < hud_objects_.size() && i < 8; ++i)
        if (hud_layout_.regions[i].role != hud_ipc::Role::Status) items.push_back({uint8_t(i), hud_objects_[i]});
    items.push_back({8, edge_objects_[0]});
    items.push_back({9, edge_objects_[1]});
    items.push_back({10, bf_object_});
    items.push_back({11, clock_});
    // z: the order LVGL draws them in.
    std::stable_sort(items.begin(), items.end(),
                     [](const Item& a, const Item& b) { return lv_obj_get_index(a.object) < lv_obj_get_index(b.object); });
    std::array<bool, 12> present{};
    // Kept between frames: a 1080p band is ~0.4 MB, over the mmap threshold,
    // so a fresh one was mapped, zeroed and unmapped (~100 page faults) for
    // every band of every OSD change. LVGL clears what it draws into anyway.
    auto& pixels = overlay_pixels_;
    const bool theme_changed = overlay_theme_ != model_.theme;
    for (size_t rank = 0; rank < items.size(); ++rank) {
        const uint8_t id = items[rank].id;
        auto* object = items[rank].object;
        present[id] = true;
        auto& s = overlay_layers_[id];
        // Where it is without the translate (a style, as lv_obj_set_pos sets it).
        const int x = lv_obj_get_style_x(object, LV_PART_MAIN), y = lv_obj_get_style_y(object, LV_PART_MAIN);
        const int w = lv_obj_get_width(object), h = lv_obj_get_height(object);
        const bool fresh = sync || !s.known || s.object != object || s.z != rank || s.x != x || s.y != y || s.w != w || s.h != h;
        if (fresh) {
            overlay_->define(id, uint8_t(rank), x, y, w, h);
            s = OverlayLayer{};
            s.known = true; s.object = object; s.z = uint8_t(rank); s.x = x; s.y = y; s.w = w; s.h = h;
        }
        int dx = 0, dy = 0, opa = 255, visible = 1;
        uint32_t tint = 0xffffff;
        // A layer not shown gets its image when it is (a sync sample need
        // not carry an image nobody sees: the warning strips, most of the time).
        auto whole = [&](bool shown) {
            const bool need = fresh || s.pending;
            s.pending = need && !shown;
            return need && shown;
        };
        if (id < 8) {
            dx = lv_obj_get_style_translate_x(object, LV_PART_MAIN);
            dy = lv_obj_get_style_translate_y(object, LV_PART_MAIN);
            visible = hud_recorded_at(id);
            if (const auto* image = hud_->image(id)) {
                const auto* data = reinterpret_cast<const uint32_t*>(image->data);
                const size_t stride = image->header.stride / 4;
                const int iw = std::min<int>(w, image->header.w), ih = std::min<int>(h, image->header.h);
                if (!s.had_image) s.pending = true;
                s.had_image = true;
                if (whole(visible)) overlay_->image(id, 0, 0, iw, ih, data, stride);
                else if (!s.pending && overlay_hud_revision_ != hud_->revision() && (hud_->changed_regions() >> id & 1)) {
                    const auto d = hud_->damage(id);
                    const int x1 = int(std::min<uint32_t>(d.x, uint32_t(iw))), y1 = int(std::min<uint32_t>(d.y, uint32_t(ih)));
                    const int x2 = int(std::min<uint64_t>(uint64_t(d.x) + d.width, uint64_t(iw)));
                    const int y2 = int(std::min<uint64_t>(uint64_t(d.y) + d.height, uint64_t(ih)));
                    if (x2 > x1 && y2 > y1)
                        overlay_->image(id, x1, y1, x2 - x1, y2 - y1, data + size_t(y1) * stride + x1, stride);
                }
            }
        } else if (id < 10) {
            const int side = id - 8;
            // draw_edge(): the A8 strip recoloured at edge_opacity_.
            opa = edge_opacity_;
            tint = edge_level_ == 2 ? 0xff4c3f : 0xffb726;
            if (whole(opa > 2)) overlay_->image_alpha(id, 0, 0, w, h, edge_pixels_[side].data(), size_t(edge_images_[side].header.stride));
        } else if (id == 10) {
            // The canvas rows whose cells changed (the View invalidated each
            // one's span), or all those with cells after a theme change;
            // every row with cells for a whole image.
            std::array<bool, 20> rows{};
            for (int row = 0; row < 20; ++row)
                for (int col = 0; col < 53 && !rows[row]; ++col) {
                    const auto now_cell = bf_.grid()[size_t(row) * 53 + col], was = overlay_bf_grid_[size_t(row) * 53 + col];
                    rows[row] = fresh ? now_cell != 0 : (now_cell != was || (theme_changed && (now_cell || was)));
                }
            for (int row = 0; row < 20;) {
                if (!rows[row]) { ++row; continue; }
                int y1, y2, last = row;
                bf_.row_span(row, y1, y2);
                while (last + 1 < 20 && rows[last + 1]) ++last;
                int unused, end;
                bf_.row_span(last, unused, end);
                y2 = std::min(end, std::min(h, height_) - 1);
                // The columns drawn before on these rows (cleared where nothing
                // is now), and those drawn now, found band by band.
                int x1 = w, x2 = 0;
                for (int r = row; r <= last && !fresh; ++r)
                    if (overlay_bf_span_[r][1] > overlay_bf_span_[r][0]) {
                        x1 = std::min(x1, overlay_bf_span_[r][0]); x2 = std::max(x2, overlay_bf_span_[r][1]);
                    }
                // At most kBand pixel rows at a time: a sync sample's OSD
                // can cover the whole screen, and one snapshot of it held
                // a full-screen image twice (16.5 MB at 1080p, which the
                // SteadyDigital did not have while recording).
                constexpr int kBand = 64;
                int n1 = w, n2 = 0;
                for (int b1 = y1; b1 <= y2; b1 += kBand) {
                    const int bh = std::min(kBand, y2 - b1 + 1);
                    if (!overlay_snapshot(1, 0, b1, w, bh, pixels)) continue;
                    int c1 = w, c2 = 0;
                    for (int yy = 0; yy < bh; ++yy) {
                        const uint32_t* p = pixels.data() + size_t(yy) * w;
                        int a = 0, b = w;
                        while (a < std::min(c1, b) && !(p[a] >> 24)) ++a;
                        while (b > std::max(c2, a) && !(p[b - 1] >> 24)) --b;
                        if (a < b) { c1 = std::min(c1, a); c2 = std::max(c2, b); }
                    }
                    n1 = std::min(n1, c1); n2 = std::max(n2, c2);
                    const int e1 = std::min(x1, c1), e2 = std::max(x2, c2);
                    if (e2 > e1) overlay_->image(id, e1, b1, e2 - e1, bh, pixels.data() + e1, size_t(w));
                }
                for (int r = row; r <= last; ++r) overlay_bf_span_[r] = {n1, n2};
                row = last + 1;
            }
            overlay_bf_grid_ = bf_.grid();
            visible = bf_.visible();
        } else {
            if (fresh || overlay_clock_ != clock_text_ || theme_changed) {
                if (clock_text_.empty() && !fresh) {
                    std::vector<uint32_t> clear(size_t(w) * h, 0);
                    overlay_->image(id, 0, 0, w, h, std::move(clear));
                } else if (!clock_text_.empty() && overlay_snapshot(2, x, y, w, h, pixels))
                    overlay_->image(id, 0, 0, w, h, std::move(pixels));
                overlay_clock_ = clock_text_;
            }
        }
        if (fresh || dx != s.dx || dy != s.dy) { if (fresh ? (dx || dy) : true) overlay_->offset(id, dx, dy); s.dx = dx; s.dy = dy; }
        if (fresh || opa != s.opa || tint != s.tint) {
            if (!fresh || opa != 255 || tint != 0xffffff) overlay_->opacity(id, uint8_t(opa), uint8_t(tint >> 16), uint8_t(tint >> 8), uint8_t(tint));
            s.opa = opa; s.tint = tint;
        }
        if (fresh || visible != s.visible) { if (!fresh || !visible) overlay_->show(id, visible); s.visible = visible; }
    }
    // A HUD region gone (a new worker layout): hidden until the next sync
    // sample, which no longer defines it.
    for (uint8_t id = 0; id < 8; ++id)
        if (overlay_layers_[id].known && !present[id]) {
            if (overlay_layers_[id].visible) overlay_->show(id, false);
            overlay_layers_[id] = OverlayLayer{};
        }
    overlay_theme_ = model_.theme;
    overlay_hud_revision_ = hud_->revision();
    overlay_->end();
    overlay_us_ += monotonic_us() - started;
}
} // namespace kestrel_ui
