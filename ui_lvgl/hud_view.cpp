#include "hud_view.hpp"
#include "canopy_wedge.hpp"
#include "ui/hud_theme.hpp"
#include "ui/status_icons.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace kestrel_ui {
namespace {
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
lv_color_t color(const float* rgb) { return lv_color_make(uint8_t(rgb[0] * 255), uint8_t(rgb[1] * 255), uint8_t(rgb[2] * 255)); }
lv_opa_t opacity(float v) { return lv_opa_t(std::clamp(v * 255, 0.0f, 255.0f)); }
}
void HudView::Asset::load(const std::string& path, int width, int height) {
    std::ifstream in(path, std::ios::binary); uint8_t header[28]{};
    if (!in.read(reinterpret_cast<char*>(header), sizeof(header)) || std::memcmp(header, "KUIA", 4) ||
        le32(header + 4) != uint32_t(width) || le32(header + 8) != uint32_t(height))
        throw std::runtime_error("Missing/mismatched HUD asset: " + path);
    const auto ox = le32(header + 12), oy = le32(header + 16), w = le32(header + 20), h = le32(header + 24);
    if (!w || !h || uint64_t(ox) + w > uint32_t(width) || uint64_t(oy) + h > uint32_t(height))
        throw std::runtime_error("Invalid HUD asset bounds");
    x = int(ox); y = int(oy); pixels.resize(size_t(w) * h);
    if (!in.read(reinterpret_cast<char*>(pixels.data()), pixels.size()) || in.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("Invalid HUD asset length");
    describe(int(w), int(h));
}
bool HudView::Asset::fits(const std::string& path, int width, int height) {
    std::ifstream in(path, std::ios::binary); uint8_t header[12]{};
    if (!in.read(reinterpret_cast<char*>(header), sizeof(header)) || std::memcmp(header, "KUIA", 4)) return true;   // load() says why
    return le32(header + 4) == uint32_t(width) && le32(header + 8) == uint32_t(height);
}
void HudView::Asset::bake(int width, int height, bool left, float s) {
    auto m = bake_wedge(width, height, left, s);
    if (m.alpha.empty()) throw std::runtime_error("HUD ground off screen");
    x = m.x; y = m.y; pixels = std::move(m.alpha);
    describe(m.width, m.height);
}
void HudView::Asset::describe(int w, int h) {
    image = {};
    image.header.magic = LV_IMAGE_HEADER_MAGIC; image.header.cf = LV_COLOR_FORMAT_A8;
    image.header.w = w; image.header.h = h; image.header.stride = w;
    image.data_size = pixels.size(); image.data = pixels.data();
}
HudView::HudView(int w, int h, const std::string& assets, int scale, bool arena)
    : width_(w), height_(h), scale_(std::clamp(scale, 5, 20) / 10.0f), arena_layout_(arena),
      text_(assets + "/canopy-font.kuf", w, h, 512 * 1024) {
    text_.set_scale(scale_);
    const hud_ipc::Region status{uint32_t(w / 4), uint32_t(h / 3), uint32_t(w / 2), uint32_t(h / 5), hud_ipc::Role::Status};
    if (arena) {
        // ARENA: its panels baked once, as the canopy's ground is.
        const ArenaGeometry g(w, h, scale_);
        for (int side = 0; side < 2; ++side) {
            arena_[side].mask = bake_arena_panel(g, side == 0);
            if (arena_[side].mask.ground.empty()) throw std::runtime_error("HUD arena panel off screen");
        }
        layout_ = {uint32_t(w), uint32_t(h), {g.region(true), g.region(false), status}};
    } else {
        // The build bakes the 1.0x ground; any other scale bakes its own, once.
        // So does a view smaller than the screen the build baked for (Picture Size).
        if (scale_ == 1 && Asset::fits(assets + "/canopy-left.kui", w, h)) {
            assets_[0].load(assets + "/canopy-left.kui", w, h); assets_[1].load(assets + "/canopy-right.kui", w, h);
        } else { assets_[0].bake(w, h, true, scale_); assets_[1].bake(w, h, false, scale_); }
        layout_ = {uint32_t(w), uint32_t(h), {
            canopy_wing_region(w, h, true, scale_), canopy_wing_region(w, h, false, scale_), status}};
    }
    layout_.validate();
    // An inactive LVGL screen keeps inline test rendering isolated from the
    // UI's active screen. The worker uses the same View with its own display.
    screen_ = lv_obj_create(nullptr);
    lv_obj_remove_style_all(screen_); lv_obj_remove_flag(screen_, LV_OBJ_FLAG_SCROLLABLE);
    for (size_t i = 0; i < objects_.size(); ++i) {
        const auto& r = layout_.regions[i]; objects_[i] = lv_obj_create(screen_);
        lv_obj_remove_style_all(objects_[i]); lv_obj_remove_flag(objects_[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(objects_[i], r.x, r.y); lv_obj_set_size(objects_[i], r.width, r.height);
        lv_obj_add_event_cb(objects_[i], draw_event, LV_EVENT_DRAW_MAIN, this);
    }
}
HudView::~HudView() {
    if (screen_) lv_obj_delete(screen_);
    for (auto& a : arena_) { lv_image_cache_drop(&a.image); lv_image_header_cache_drop(&a.image); }
}
void HudView::render(const HudData& data, HudBuffer& buffer, uint32_t slot) {
    if (data.theme < 0 || data.theme >= hud_theme_count() || !(buffer.layout() == layout_))
        throw std::runtime_error("Invalid HUD theme or renderer buffer layout");
    // The text keeps the renderer's scale, as its layout does: a frame of
    // another scale is drawn at this one until the new renderer takes over.
    data_ = data; text_.begin_frame();
    // Between frames, never in a draw callback: no draw task holds the image.
    if (arena_layout_ && data_.arena_style) arena_theme(data_.theme);
    for (size_t i = 0; i < objects_.size(); ++i) {
        const auto& r = layout_.regions[i]; lv_draw_buf_t draw{};
        if (lv_draw_buf_init(&draw, r.width, r.height, LV_COLOR_FORMAT_ARGB8888, r.width * 4,
                             buffer.region(slot, i), r.bytes()) != LV_RESULT_OK ||
            lv_snapshot_take_to_draw_buf(objects_[i], LV_COLOR_FORMAT_ARGB8888, &draw) != LV_RESULT_OK)
            throw std::runtime_error("HUD region rendering failed");
    }
}
void HudView::draw_event(lv_event_t* event) {
    auto* self = static_cast<HudView*>(lv_event_get_user_data(event));
    if (!self->data_.enabled) return;
    auto* target = lv_event_get_target(event); auto* layer = lv_event_get_layer(event);
    if (target == self->objects_[2]) self->status(layer);
    // The style this renderer was laid out for, only: the other one waits
    // for its own renderer (HudClient starts it).
    else if (self->data_.arena_style) { if (self->arena_layout_) self->arena_panel(layer, target == self->objects_[0]); }
    else if (!self->arena_layout_) self->panel(layer, target == self->objects_[0]);
}
void HudView::track(lv_layer_t* layer, bool left, float start, float end, float y, float height,
                    int segments, float level, const float* rgb, float alpha, float block) {
    const float pitch = (end - start) / (segments * (1 - 0.32f / 2));
    float cursor = start;
    const int shown = std::clamp(int(level * segments + 0.5f), 0, segments);
    const int revealed = std::clamp(int(block * segments + 0.5f), 0, segments);
    for (int i = 0; i < std::min(segments, revealed); ++i) {
        const float factor = 1 - 0.32f * i / std::max(1, segments - 1), step = pitch * factor, width = step * 10 / 13;
        const auto p0 = canopy::project(width_, height_, left, cursor, y - height * factor, scale_);
        const auto p1 = canopy::project(width_, height_, left, cursor + width, y - height * factor, scale_);
        const auto p2 = canopy::project(width_, height_, left, cursor + width, y, scale_);
        const auto p3 = canopy::project(width_, height_, left, cursor, y, scale_);
        for (auto points : {std::array<canopy::Point, 3>{p0, p1, p2}, std::array<canopy::Point, 3>{p0, p2, p3}}) {
            lv_draw_triangle_dsc_t tri; lv_draw_triangle_dsc_init(&tri);
            for (int j = 0; j < 3; ++j) tri.p[j] = {int32_t(std::lround(points[j].x)), int32_t(std::lround(points[j].y))};
            tri.bg_color = color(rgb);
            tri.bg_opa = opacity((i < shown ? 0.7f + 0.3f * (1 - float(i) / segments) : 0.12f) * alpha);
            lv_draw_triangle(layer, &tri);
        }
        cursor += step;
    }
}
void HudView::panel(lv_layer_t* layer, bool left) {
    const auto& p = data_.panels[left ? 0 : 1];
    if (!p.visible) return;
    const auto& th = hud_theme_at(data_.theme); const auto& a = assets_[left ? 0 : 1];
    lv_draw_image_dsc_t image; lv_draw_image_dsc_init(&image);
    image.src = &a.image; image.recolor = color(th.ground); image.recolor_opa = LV_OPA_COVER;
    image.opa = opacity(p.dim * p.shade);
    lv_area_t area{a.x, a.y, a.x + int(a.image.header.w) - 1, a.y + int(a.image.header.h) - 1};
    lv_draw_image(layer, &image, &area);
    const auto frame = canopy::screen_frame(width_, height_, scale_);
    const float content = p.dim * p.block * (left && !p.fresh ? 0.75f : 1.0f);
    auto digits_width = [&](std::string value, float size) {
        for (char& c : value) if (c >= '0' && c <= '9') c = '0';
        return text_.design_advance(value, size);
    };
    // Sizes are in world units at 1.0x; the frame's rows are at scale_.
    auto baseline = [&](float size) { return 512 - (canopy::kTextBig - size) * scale_ * 0.25f / frame.U; };
    float state_x = left ? 60 : 150;
    auto theme_alert_color = [&](int alert, const float* normal) {
        return alert == 2 ? th.crit : alert == 1 ? th.warn : normal;
    };
    const float batt_alpha = content * (p.primary_blink_dim ? 0.22f : 1.0f);
    if (left) {
        const float* primary_rgb = p.primary_unit.empty() ? th.quiet : theme_alert_color(p.primary_alert, th.text);
        const float primary_alpha = p.primary_alert ? batt_alpha : content;
        text_.panel(layer, p.primary, true, 14, 512, canopy::kTextBig, false, primary_rgb, primary_alpha);
        float x = 14 + digits_width(p.primary, canopy::kTextBig);
        if (!p.primary_unit.empty()) {
            text_.panel(layer, p.primary_unit, true, x, baseline(canopy::kTextUnit), canopy::kTextUnit, false,
                        p.primary_alert ? theme_alert_color(p.primary_alert, th.text) : th.text,
                        p.primary_alert ? batt_alpha : content * 0.72f);
            x += text_.design_advance(p.primary_unit, canopy::kTextUnit);
        }
        if (!p.secondary.empty()) {
            x += 10 * frame.U / frame.UX;
            text_.panel(layer, "\xe2\x80\xa2", true, x, baseline(canopy::kTextUnit), canopy::kTextUnit, false, th.quiet, content);
            x += text_.design_advance("\xe2\x80\xa2", canopy::kTextUnit) + 10 * frame.U / frame.UX;
            state_x = x;
            text_.panel(layer, p.secondary, true, x, baseline(canopy::kTextUnit), canopy::kTextUnit, false, th.text, content * 0.82f);
            x += digits_width(p.secondary, canopy::kTextUnit);
            text_.panel(layer, p.secondary_unit, true, x, baseline(canopy::kTextSmall), canopy::kTextSmall, false, th.text, content * 0.72f);
        }
    }
    constexpr float amber[] = {1, .72f, .15f}, red[] = {1, .30f, .25f};
    auto alert_color = [&](int alert, const float* normal) { return alert == 2 ? red : alert == 1 ? amber : normal; };
    // The right panel, from the edge in: the GPS's satellites, the speed, the distance.
    float right_x = 14;
    if (!left && !p.gps.empty()) {
        float x = right_x;
        const float* c = alert_color(p.gps_alert, th.text);
        if (!p.gps_unit.empty()) {
            text_.panel(layer, p.gps_unit, false, x, baseline(canopy::kTextSmall), canopy::kTextSmall, true, c, content * (p.gps_alert ? 1 : .72f));
            x += text_.design_advance(p.gps_unit, canopy::kTextSmall);
            text_.panel(layer, p.gps, false, x, baseline(canopy::kTextUnit), canopy::kTextUnit, true, c, content * (p.gps_alert ? 1 : .82f));
            x += digits_width(p.gps, canopy::kTextUnit);
        } else {
            text_.panel(layer, p.gps, false, x, baseline(canopy::kTextSmall), canopy::kTextSmall, true, c, content);
            x += text_.design_advance(p.gps, canopy::kTextSmall);
        }
        x += 10 * frame.U / frame.UX;
        text_.panel(layer, "•", false, x, baseline(canopy::kTextUnit), canopy::kTextUnit, true, th.quiet, content);
        right_x = x + text_.design_advance("•", canopy::kTextUnit) + 10 * frame.U / frame.UX;
    }
    if (!left && !p.primary_unit.empty()) {
        text_.panel(layer, p.primary_unit, false, right_x, baseline(canopy::kTextSmall), canopy::kTextSmall, true, th.text, content * 0.72f);
        text_.panel(layer, p.primary, false, right_x + text_.design_advance(p.primary_unit, canopy::kTextSmall), 512, canopy::kTextBig, true, th.text, content);
    } else if (!left) text_.panel(layer, p.primary, false, right_x, 512, canopy::kTextBig, true, th.quiet, content);
    right_x += digits_width(p.primary, canopy::kTextBig) + text_.design_advance(p.primary_unit, canopy::kTextSmall) + 10 * frame.U / frame.UX;
    if (!left && !p.secondary.empty()) {
        float x = right_x;
        text_.panel(layer, "•", false, x, baseline(canopy::kTextUnit), canopy::kTextUnit, true, th.quiet, content);
        x += text_.design_advance("•", canopy::kTextUnit) + 10 * frame.U / frame.UX;
        text_.panel(layer, p.secondary_unit, false, x, baseline(canopy::kTextSmall), canopy::kTextSmall, true, th.text, content * .72f);
        x += text_.design_advance(p.secondary_unit, canopy::kTextSmall);
        text_.panel(layer, p.secondary, false, x, baseline(canopy::kTextUnit), canopy::kTextUnit, true, th.text, content * .82f);
    }
    const float* red = canopy::kAlertRed;
    auto alert_color = [&](int alert, const float* normal) { return canopy::alert_rgb(alert, normal); };
    const float state_width = text_.design_advance(p.state, canopy::kTextState);
    // REC, on the same line as the state (the flight timer, once armed), in a
    // gap of its own before it, towards the screen edge - as the VRX Pro draws it (hud/hud_canopy.cpp).
    // A round red dot that flashes while recording, then REC; or, steady, why
    // a recording went off, in amber.
    const bool rec_on = left && (p.recording || !p.rec_failed.empty());
    const std::string rec_word = p.recording ? std::string("REC") : p.rec_failed;
    constexpr float rec_dot = 8.4f, rec_sp = 6;
    const float rec_word_w = rec_on ? text_.design_advance(rec_word, canopy::kTextRow) : 0.0f;
    const float rec_w = rec_dot + rec_sp + rec_word_w;
    // Outboard of REC, what else is on: the WiFi AP (accent) and Debug
    // (amber), as icons - the VRX Pro's shapes (ui/status_icons.hpp).
    struct StatusMark { bool on; canopy::StatusIcon shape; const float* rgb; };
    const StatusMark marks[2] = {{left && p.wifi, canopy::StatusIcon::Wifi, th.accent},
                                 {left && p.debug, canopy::StatusIcon::Debug, canopy::kAlertAmber}};
    float icons_w = 0;
    for (const auto& m : marks)
        if (m.on) { const auto s = canopy::status_icon(m.shape); icons_w += canopy::kStatusIconH * s.ink_w / s.ink_h + canopy::kStatusSp; }
    const bool bar_on = rec_on || icons_w > 0;
    const float bar_w = rec_on ? icons_w + rec_w : std::max(0.0f, icons_w - canopy::kStatusSp);
    // The group keeps its place without a state and the state moves out past
    // it (as hud/hud_canopy.cpp): REC and the icons stay put, armed or not.
    if (!p.state.empty() && bar_on) state_x += bar_w + 24;
    const float rec_b = p.state.empty() ? state_x - 8 + bar_w + 18 : state_x - 8 - 6;
    const float rec_a = std::max(0.0f, rec_b - bar_w - 18), bar_x = rec_a + 8, rec_x = bar_x + icons_w;
    // The arm wipe on the left word (ui/canopy.hpp, as hud/hud_canopy.cpp): the
    // new word where the front has passed, the old one ahead of it, each in a
    // gap of its own. Not under a battery warning, which holds the slot.
    const bool word_wipe = left && !p.state.empty() && !p.state_old.empty() && !p.state_alert;
    const float old_width = word_wipe ? text_.design_advance(p.state_old, canopy::kTextState) : 0.0f;
    const canopy::StateWipe sw = word_wipe ? canopy::state_wipe(p.armed, p.arm_front, state_x, state_width, old_width)
                                           : canopy::StateWipe{0.0f, 1.0f, 1.0f, 1.0f};
    std::vector<std::array<float, 2>> word_gaps;
    if (!p.state.empty()) {
        auto add = [&](float w, float a, float b) { if (b > a) word_gaps.push_back({state_x + w * a - 8, state_x + w * b + 10}); };
        add(state_width, sw.new_from, sw.new_to);
        if (word_wipe) add(old_width, sw.old_from, sw.old_to);
        std::sort(word_gaps.begin(), word_gaps.end());
        if (word_gaps.size() == 2 && word_gaps[1][0] <= word_gaps[0][1]) {
            word_gaps[0][1] = std::max(word_gaps[0][1], word_gaps[1][1]); word_gaps.pop_back();
        }
    }
    constexpr float rest[] = {0.663f, 0.706f, 0.741f};
    for (float y : {456.0f, 596.0f}) {
        const float reach = p.picked ? 252 : 252 * p.rule;
        for (int i = 0; i < 32; ++i) {
            const float x0 = -canopy::kBleed + (252 + canopy::kBleed) * i / 32;
            const float x1 = std::min(reach, -canopy::kBleed + (252 + canopy::kBleed) * (i + 1) / 32);
            if (x1 <= x0) continue;
            // Broken around the state label and REC's gap, on the ARM line,
            // and split where the arm wipe's front is: the accent before it.
            std::vector<std::array<float, 2>> spans{{x0, x1}};
            if (y == 456 && (!p.state.empty() || bar_on)) {
                std::vector<std::array<float, 2>> gaps;
                if (bar_on) gaps.push_back({rec_a, rec_b});
                gaps.insert(gaps.end(), word_gaps.begin(), word_gaps.end());
                spans.clear();
                float from = x0;
                for (const auto& g : gaps) { spans.push_back({from, std::min(x1, g[0])}); from = std::max(from, g[1]); }
                spans.push_back({std::max(x0, from), x1});
            }
            std::vector<std::pair<std::array<float, 2>, bool>> pieces;   // and whether it is the accent
            for (auto span : spans) {
                if (span[1] <= span[0]) continue;
                const float cut = std::clamp(p.arm_front, span[0], span[1]);
                if (cut > span[0]) pieces.push_back({{span[0], cut}, true});
                if (span[1] > cut) pieces.push_back({{cut, span[1]}, false});
            }
            for (const auto& [span, accent] : pieces) {
                const auto a = canopy::project(width_, height_, left, span[0], y, scale_), b = canopy::project(width_, height_, left, span[1], y, scale_);
                lv_draw_line_dsc_t line; lv_draw_line_dsc_init(&line);
                line.p1 = {int32_t(std::lround(a.x)), int32_t(std::lround(a.y))}; line.p2 = {int32_t(std::lround(b.x)), int32_t(std::lround(b.y))};
                line.width = p.picked ? std::max(2, int(std::lround(height_ / 270.0f * scale_))) : std::max(1, int(std::lround(height_ / 360.0f * scale_)));
                line.color = color(p.picked || accent ? th.accent : rest);
                const float taper = std::clamp((span[0] - 126) / 126, 0.0f, 1.0f);
                line.opa = opacity((1 - taper * taper) * (p.picked ? 1.0f : 0.8f * p.rail_dim)); lv_draw_line(layer, &line);
            }
        }
    }
    const float label_width = left ? text_.design_advance(p.upper_label, canopy::kTextLabel) :
        std::max(text_.design_advance(p.upper_label, canopy::kTextLabel), text_.design_advance(p.lower_label, canopy::kTextLabel));
    const float start = 14 + label_width + 12;
    const float* upper_label_rgb = left ? theme_alert_color(p.upper_alert, th.text) : th.text;
    const float* upper_track_rgb = left ? theme_alert_color(p.upper_alert, th.data) : th.data;
    const float upper_alpha = left && p.upper_alert ? batt_alpha : content;
    text_.panel(layer, p.upper_label, left, 14, 527, canopy::kTextLabel, !left, upper_label_rgb, upper_alpha);
    text_.panel(layer, p.lower_label, left, 14, 537, canopy::kTextLabel, !left, th.accent, content);
    track(layer, left, start, 271, 525, 9, 20, p.upper_level, upper_track_rgb, upper_alpha, p.block);
    track(layer, left, start, 271, 534, 4, left ? 20 : 7, p.lower_level, alert_color(p.lower_alert, th.accent), content, p.block);
    if (!p.state.empty()) {
        const float state_y = 456 + canopy::kTextState * scale_ / frame.U / 2;
        const float state_alpha = p.state_alert && p.primary_blink_dim ? content * 0.30f : (left ? content * p.state_opacity : p.state_opacity);
        // The glyphs of a word from..to (fractions of its advance), cropped on
        // screen where the front cuts it.
        auto word = [&](const std::string& text, float w, float from, float to, const float* rgb) {
            if (to <= from) return;
            if (from <= 0 && to >= 1) {
                text_.panel(layer, text, left, state_x, state_y, canopy::kTextState, !left, rgb, state_alpha);
                return;
            }
            const lv_area_t saved = layer->_clip_area;
            lv_area_t clip = saved;
            const float xa = canopy::project(width_, height_, left, state_x + w * from, 456, scale_).x;
            const float xb = canopy::project(width_, height_, left, state_x + w * to, 456, scale_).x;
            if (from > 0) clip.x1 = std::max(clip.x1, int32_t(std::lround(std::min(xa, xb))));
            if (to < 1) clip.x2 = std::min(clip.x2, int32_t(std::lround(std::max(xa, xb))) - 1);
            if (clip.x1 <= clip.x2) {
                layer->_clip_area = clip;
                text_.panel(layer, text, left, state_x, state_y, canopy::kTextState, !left, rgb, state_alpha);
                layer->_clip_area = saved;
            }
        };
        const float* new_rgb = p.state_alert ? theme_alert_color(p.state_alert, th.accent) : (left && p.armed ? th.accent : th.quiet);
        word(p.state, state_width, sw.new_from, sw.new_to, new_rgb);
        if (word_wipe) word(p.state_old, old_width, sw.old_from, sw.old_to, p.armed ? th.quiet : th.accent);
    }
    {
        // The icons' strokes, projected point by point onto the blade, each
        // icon centred on the rail.
        float x = bar_x;
        for (const auto& m : marks) {
            if (!m.on) continue;
            const auto s = canopy::status_icon(m.shape);
            const float k = canopy::kStatusIconH / s.ink_h;   // design units per icon unit
            auto at = [&](canopy::IconPoint q) {
                return canopy::project(width_, height_, true, x + (q.x - s.ink_x) * k, 456 - canopy::kStatusIconH / 2 + (q.y - s.ink_y) * k, scale_);
            };
            // Pixels per design unit here, down the blade.
            const auto t0 = at({s.ink_x, s.ink_y}), t1 = at({s.ink_x, s.ink_y + s.ink_h});
            const float px = std::fabs(t1.y - t0.y) / canopy::kStatusIconH;
            for (const auto& st : s.strokes) {
                const float w = std::max(1.0f, st.width * k * px);
                if (st.points.size() == 1) {
                    const auto c = at(st.points[0]);
                    lv_draw_rect_dsc_t dot; lv_draw_rect_dsc_init(&dot); dot.bg_color = color(m.rgb); dot.bg_opa = opacity(p.dim * p.block);
                    dot.radius = LV_RADIUS_CIRCLE;
                    lv_area_t box{int32_t(std::lround(c.x - w / 2)), int32_t(std::lround(c.y - w / 2)),
                                  int32_t(std::lround(c.x + w / 2)) - 1, int32_t(std::lround(c.y + w / 2)) - 1};
                    lv_draw_rect(layer, &dot, &box);
                    continue;
                }
                const size_t n = st.points.size(), segments = st.closed ? n : n - 1;
                for (size_t i = 0; i < segments; ++i) {
                    const auto a = at(st.points[i]), b = at(st.points[(i + 1) % n]);
                    lv_draw_line_dsc_t line; lv_draw_line_dsc_init(&line);
                    line.p1 = {int32_t(std::lround(a.x)), int32_t(std::lround(a.y))}; line.p2 = {int32_t(std::lround(b.x)), int32_t(std::lround(b.y))};
                    line.width = int32_t(std::lround(w)); line.round_start = line.round_end = 1;
                    line.color = color(m.rgb); line.opa = opacity(p.dim * p.block);
                    lv_draw_line(layer, &line);
                }
            }
            x += canopy::kStatusIconH * s.ink_w / s.ink_h + canopy::kStatusSp;
        }
    }
    if (rec_on) {
        const auto a = canopy::project(width_, height_, true, rec_x, 456 - rec_dot / 2, scale_);
        const auto b = canopy::project(width_, height_, true, rec_x + rec_dot, 456 + rec_dot / 2, scale_);
        if (!p.recording || p.rec_dot) {
            lv_draw_rect_dsc_t dot; lv_draw_rect_dsc_init(&dot); dot.bg_color = color(red); dot.bg_opa = opacity(p.dim * p.block);
            dot.radius = LV_RADIUS_CIRCLE;
            lv_area_t box{int32_t(std::lround(a.x)), int32_t(std::lround(a.y)), int32_t(std::lround(b.x)) - 1, int32_t(std::lround(b.y)) - 1};
            lv_draw_rect(layer, &dot, &box);
        }
        const float wx = rec_x + rec_dot + rec_sp, ty = 456 + canopy::kTextRow * scale_ / frame.U / 2;
        if (!p.recording) {
            text_.panel(layer, rec_word, true, wx, ty, canopy::kTextRow, false, canopy::kAlertAmber, p.dim * p.block);
        } else {
            // The accent up to the arm wipe's front, as the rule beside it
            // (ui/canopy.hpp, rec_accent): green while armed, white not.
            const float ww = text_.design_advance(rec_word, canopy::kTextRow);
            const float f = canopy::rec_accent(p.arm_front, wx, ww);
            const lv_area_t saved = layer->_clip_area;
            const int32_t cut = int32_t(std::lround(canopy::project(width_, height_, true, wx + ww * f, 456, scale_).x));
            auto part = [&](const float* rgb, bool before) {
                lv_area_t clip = saved;
                if (before) clip.x2 = std::min(clip.x2, cut - 1); else clip.x1 = std::max(clip.x1, cut);
                if (clip.x1 > clip.x2) return;
                layer->_clip_area = clip;
                text_.panel(layer, rec_word, true, wx, ty, canopy::kTextRow, false, rgb, p.dim * p.block);
                layer->_clip_area = saved;
            };
            if (f >= 1) text_.panel(layer, rec_word, true, wx, ty, canopy::kTextRow, false, th.accent, p.dim * p.block);
            else if (f <= 0) text_.panel(layer, rec_word, true, wx, ty, canopy::kTextRow, false, th.text, p.dim * p.block);
            else { part(th.accent, true); part(th.text, false); }
        }
    }
    if (!data_.details) return;
    // The two rows are the link's distance and this unit's own readings: the
    // right panel's brightness, not a stale flight controller's 0.75
    // (hud_canopy.cpp likewise).
    const float row_content = p.dim * p.block;
    auto row = [&](const std::string& body, const std::string& tail, float y, const float* body_color, const float* tail_color) {
        if (left) {
            text_.panel(layer, body, true, 14, y, canopy::kTextRow, false, body_color, row_content);
            text_.panel(layer, tail, true, 14 + text_.design_advance(body, canopy::kTextRow), y, canopy::kTextRow, false, tail_color, row_content);
        } else {
            text_.panel(layer, tail, false, 14, y, canopy::kTextRow, true, tail_color, row_content);
            text_.panel(layer, body, false, 14 + text_.design_advance(tail, canopy::kTextRow), y, canopy::kTextRow, true, body_color, row_content);
        }
    };
    row(p.detail1, p.detail1_tail, 560, th.text, alert_color(p.detail1_alert, th.text));
    row(p.detail2, p.detail2_tail, 584, alert_color(p.detail2_alert, th.text), alert_color(p.supply_alert, th.text));
}
void HudView::status(lv_layer_t* layer) {
    if (!data_.show_status) return;
    const auto& th = hud_theme_at(data_.theme); const std::string title = "KESTREL";
    text_.canvas(layer, title, (width_ - text_.advance(title) * 48 / canopy::kFontPixels) / 2, height_ * 0.39f, 48, false, th.text, 0.9f);
    text_.canvas(layer, data_.status, (width_ - text_.advance(data_.status) * 20 / canopy::kFontPixels) / 2, height_ * 0.44f, 20, false, th.quiet, 1);
}
} // namespace kestrel_ui
