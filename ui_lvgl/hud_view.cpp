#include "hud_view.hpp"
#include "canopy_wedge.hpp"
#include "ui/hud_theme.hpp"
#include "ui/status_icons.hpp"
#include <algorithm>
#include <array>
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
void HudView::Asset::bake(int width, int height, bool left, float s, const hud_place::Edges& place) {
    auto m = bake_wedge(width, height, left, s, place);
    if (m.alpha.empty()) throw std::runtime_error("HUD ground off screen");
    x = m.x; y = m.y; pixels = std::move(m.alpha);
    describe(m.width, m.height);
}
// Where the left wing's ARM line can end, in mockup columns, as panel()
// lays it out: the state word after the widest reading (a pack's 00.00V and
// its amps), moved out past REC's group with WiFi, Debug and REC on. Not a
// recording failure's word in REC's place (CARD ERROR): the whole region is
// drawn every frame, and fitting that rare line too costs a third more
// pixels against a fifth.
float HudView::arm_line_reach() const {
    const auto frame = canopy::screen_frame(width_, height_, scale_);
    const float col = frame.U / frame.UX, space = 10 * col;
    auto widest = [&](std::initializer_list<const char*> words, float size) {
        float most = 0;
        for (const char* word : words) most = std::max(most, text_.design_advance(word, size));
        return most;
    };
    const float state_x = 14 + text_.design_advance("00.00", canopy::kTextBig) + text_.design_advance("V", canopy::kTextUnit)
                        + space + text_.design_advance("\xe2\x80\xa2", canopy::kTextUnit) + space;
    float icons = 0;
    for (auto shape : {canopy::StatusIcon::Wifi, canopy::StatusIcon::Debug}) {
        const auto s = canopy::status_icon(shape);
        icons += canopy::kStatusIconH * s.ink_w / s.ink_h * col + canopy::kStatusSp;
    }
    const float bar = icons + 8.4f + 6 + text_.design_advance("REC", canopy::kTextRow);
    return state_x + bar + 24 + widest({"DISARMED", "ARMED", "LAND NOW", "LOW BATT", "88'88\""}, canopy::kTextState) + 10;
}
void HudView::Asset::describe(int w, int h) {
    image = {};
    image.header.magic = LV_IMAGE_HEADER_MAGIC; image.header.cf = LV_COLOR_FORMAT_A8;
    image.header.w = w; image.header.h = h; image.header.stride = w;
    image.data_size = pixels.size(); image.data = pixels.data();
}
HudView::HudView(int w, int h, const std::string& assets, int scale, bool arena, hud_place::Placement place)
    : width_(w), height_(h), scale_(std::clamp(scale, 5, 20) / 10.0f), placement_(place), place_(hud_place::edges(place)), arena_layout_(arena),
      text_(assets + "/canopy-font.kuf", w, h, 512 * 1024) {
    text_.set_place(place_);
    text_.set_scale(scale_);
    const hud_ipc::Region status{uint32_t(w / 4), uint32_t(h / 3), uint32_t(w / 2), uint32_t(h / 5), hud_ipc::Role::Status};
    if (arena) {
        // ARENA: its panels baked once, as the canopy's ground is.
        const ArenaGeometry g(w, h, scale_, place);
        for (int side = 0; side < 2; ++side) {
            arena_[side].mask = bake_arena_panel(g, side == 0);
            if (arena_[side].mask.ground.empty()) throw std::runtime_error("HUD arena panel off screen");
        }
        layout_ = {uint32_t(w), uint32_t(h), {g.region(true), g.region(false), status}};
    } else {
        // The build bakes the 1.0x ground; any other scale bakes its own, once.
        // So does a view smaller than the screen the build baked for (Picture
        // Size), and a HUD moved (HUD Height, HUD Inset).
        if (scale_ == 1 && place.none() && Asset::fits(assets + "/canopy-left.kui", w, h)) {
            assets_[0].load(assets + "/canopy-left.kui", w, h); assets_[1].load(assets + "/canopy-right.kui", w, h);
        } else { assets_[0].bake(w, h, true, scale_, place_); assets_[1].bake(w, h, false, scale_, place_); }
        for (int side = 0; side < 2; ++side) for (int row = 0; row < 2; ++row) {
            Rule& rule = rules_[side][row];
            rule.tiles = bake_rule(w, h, side == 0, row == 0 ? 456.0f : 596.0f, scale_, place_);
            for (const auto& t : rule.tiles) {
                lv_image_dsc_t image{};
                image.header.magic = LV_IMAGE_HEADER_MAGIC; image.header.cf = LV_COLOR_FORMAT_A8;
                image.header.w = t.width; image.header.h = t.height; image.header.stride = t.width;
                image.data_size = t.alpha.size(); image.data = t.alpha.data();
                rule.images.push_back(image);
            }
        }
        layout_ = {uint32_t(w), uint32_t(h), {
            canopy_wing_region(w, h, true, scale_, arm_line_reach(), place_),
            canopy_wing_region(w, h, false, scale_, 320.0f, place_), status}};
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
    // (LVGL knows them by address: the next view's may land on the same.)
    for (auto& side : rules_) for (auto& rule : side) for (auto& image : rule.images) { lv_image_cache_drop(&image); lv_image_header_cache_drop(&image); }
}
void HudView::render(const HudData& data, HudBuffer& buffer, uint32_t slot) {
    if (data.theme < 0 || data.theme >= hud_theme_count() || !(buffer.layout() == layout_))
        throw std::runtime_error("Invalid HUD theme or renderer buffer layout");
    // The text keeps the renderer's scale, as its layout does: a frame of
    // another scale is drawn at this one until the new renderer takes over.
    data_ = data; text_.begin_frame();
    // Between frames, never in a draw callback: no draw task holds the image.
    // So is the quads' limit, as a draw task may read a mask (std::map keeps
    // the others where they are as one is added).
    if (quad_masks_.size() > 1024) quad_masks_.clear();
    if (arena_layout_ && data_.arena_style) arena_theme(data_.theme);
    if (last_buffer_ != &buffer || slots_.regions() != objects_.size()) {
        previous_slot_ = -1; last_buffer_ = &buffer;
        slots_.reset(objects_.size());
    }
    reused_ = 0;
    for (size_t i = 0; i < objects_.size(); ++i) {
        auto key = signature(i);
        const auto plan = slots_.plan(slot, previous_slot_, i, key);
        if (plan != SlotRegions::Plan::Draw) {
            if (plan == SlotRegions::Plan::Copy)
                std::memcpy(buffer.region(slot, i), buffer.region(uint32_t(previous_slot_), i), layout_.regions[i].bytes());
            // The same pixels as the frame before: no damage to look for.
            if (slots_.unchanged(previous_slot_, i, key)) reused_ |= 1u << i;
            slots_.hold(slot, i, std::move(key));
            continue;
        }
        slots_.forget(slot, i);
        const auto& r = layout_.regions[i]; lv_draw_buf_t draw{};
        if (lv_draw_buf_init(&draw, r.width, r.height, LV_COLOR_FORMAT_ARGB8888, r.width * 4,
                             buffer.region(slot, i), r.bytes()) != LV_RESULT_OK ||
            lv_snapshot_take_to_draw_buf(objects_[i], LV_COLOR_FORMAT_ARGB8888, &draw) != LV_RESULT_OK)
            throw std::runtime_error("HUD region rendering failed");
        slots_.hold(slot, i, std::move(key));
    }
    previous_slot_ = int(slot);
}
// What region draws from (draw_event): the blades their panel (the canopy's
// or ARENA's), the status line its words; all of them the theme and switch.
std::vector<uint8_t> HudView::signature(size_t region) const {
    HudData relevant;
    relevant.enabled = data_.enabled; relevant.theme = data_.theme; relevant.text_scale = data_.text_scale;
    relevant.arena_style = data_.arena_style;
    if (region == 2) { relevant.show_status = data_.show_status; relevant.status = data_.status; }
    else if (region < 2) {
        relevant.show_status = false;
        relevant.panels[region] = data_.panels[region];
        relevant.arena_panels[region] = data_.arena_panels[region];
    }
    return hud_ipc::encode(relevant);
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
// A convex quad's coverage, 4x4 samples a pixel, kept: a track's segments
// stand where the layout puts them, so each is rasterized once.
const HudView::QuadMask& HudView::quad_mask(const std::array<canopy::Point, 4>& q) {
    std::array<int, 8> key;
    for (int i = 0; i < 4; ++i) { key[i * 2] = int(std::lround(q[i].x * 8)); key[i * 2 + 1] = int(std::lround(q[i].y * 8)); }
    auto found = quad_masks_.find(key);
    if (found != quad_masks_.end()) return found->second;
    QuadMask& m = quad_masks_[key];
    float minx = q[0].x, maxx = minx, miny = q[0].y, maxy = miny;
    for (auto p : q) { minx = std::min(minx, p.x); maxx = std::max(maxx, p.x); miny = std::min(miny, p.y); maxy = std::max(maxy, p.y); }
    m.x = std::max(0, int(std::floor(minx))); m.y = std::max(0, int(std::floor(miny)));
    m.width = std::min(width_, int(std::ceil(maxx))) - m.x; m.height = std::min(height_, int(std::ceil(maxy))) - m.y;
    if (m.width <= 0 || m.height <= 0) { m.width = m.height = 0; return m; }
    float orient = 0;
    for (int i = 0; i < 4; ++i) {
        const auto a = q[i], b = q[(i + 1) % 4];
        orient += (b.x - a.x) * (b.y + a.y);
    }
    const float sign = orient < 0 ? 1.0f : -1.0f;
    m.pixels.assign(size_t(m.width) * m.height, 0);
    for (int y = 0; y < m.height; ++y)
        for (int x = 0; x < m.width; ++x) {
            int hits = 0;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx) {
                    const float px = m.x + x + (sx + 0.5f) / 4, py = m.y + y + (sy + 0.5f) / 4;
                    bool inside = true;
                    for (int i = 0; i < 4 && inside; ++i) {
                        const auto a = q[i], b = q[(i + 1) % 4];
                        inside = sign * ((b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x)) >= 0;
                    }
                    hits += inside;
                }
            m.pixels[size_t(y) * m.width + x] = uint8_t(hits * 255 / 16);
        }
    m.image.header.magic = LV_IMAGE_HEADER_MAGIC;
    m.image.header.cf = LV_COLOR_FORMAT_A8;
    m.image.header.w = m.width; m.image.header.h = m.height; m.image.header.stride = m.width;
    m.image.data_size = m.pixels.size(); m.image.data = m.pixels.data();
    return m;
}
void HudView::track(lv_layer_t* layer, bool left, float start, float end, float y, float height,
                    int segments, float level, const float* rgb, float alpha, float block, float lit_k) {
    const float pitch = (end - start) / (segments * (1 - 0.32f / 2));
    float cursor = start;
    const int shown = std::clamp(int(level * segments + 0.5f), 0, segments);
    const int revealed = std::clamp(int(block * segments + 0.5f), 0, segments);
    for (int i = 0; i < std::min(segments, revealed); ++i) {
        const float factor = 1 - 0.32f * i / std::max(1, segments - 1), step = pitch * factor, width = step * 10 / 13;
        const auto p0 = canopy::project(width_, height_, left, cursor, y - height * factor, scale_, place_);
        const auto p1 = canopy::project(width_, height_, left, cursor + width, y - height * factor, scale_, place_);
        const auto p2 = canopy::project(width_, height_, left, cursor + width, y, scale_, place_);
        const auto p3 = canopy::project(width_, height_, left, cursor, y, scale_, place_);
        // One solid quad, not two triangles: their smoothed shared edge left a
        // dark seam through every segment.
        const QuadMask& mask = quad_mask({p0, p1, p2, p3});
        if (mask.pixels.empty()) { cursor += step; continue; }
        lv_draw_image_dsc_t image; lv_draw_image_dsc_init(&image);
        image.src = &mask.image; image.recolor = color(rgb); image.recolor_opa = LV_OPA_COVER;
        image.opa = opacity((i < shown ? (0.7f + 0.3f * (1 - float(i) / segments)) * lit_k : 0.12f) * alpha);
        lv_area_t area{mask.x, mask.y, mask.x + mask.width - 1, mask.y + mask.height - 1};
        lv_draw_image(layer, &image, &area);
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
    auto digits_width = [&](std::string value, float size) {
        for (char& c : value) if (c >= '0' && c <= '9') c = '0';
        return text_.design_advance(value, size);
    };
    // Sizes are in world units at 1.0x; the frame's rows are at scale_.
    auto baseline = [&](float size) { return 512 - (canopy::kTextBig - size) * scale_ * 0.25f / frame.U; };
    float state_x = left ? 60 : 150;
    // As the VRX Pro (hud/hud_canopy.cpp): the bullets between the readings a
    // neutral grey, whatever the theme, and "--" (no reading) a flat grey that
    // neither follows the theme nor fades with the panel.
    static constexpr float kBulletGrey[3] = {0.42f, 0.42f, 0.42f}, kNoValue[3] = {0.45f, 0.45f, 0.45f};
    auto theme_alert_color = [&](int alert, const float* normal) {
        return alert == 2 ? th.crit : alert == 1 ? th.warn : normal;
    };
    // The critical blink's dim half, as on the VRX Pro (hud/hud_canopy.cpp):
    // the alert colour itself darkened, drawn solid - not made see-through.
    auto darkened = [](const float* rgb, float k) { return std::array<float, 3>{rgb[0] * k, rgb[1] * k, rgb[2] * k}; };
    // What each spot shows (ui/canopy_slots.hpp); a reading from a flight
    // controller gone quiet at 0.75 (stale).
    const auto& c = p.content;
    auto alpha_of = [&](bool stale) { return p.dim * p.block * (stale ? 0.75f : 1.0f); };
    // Headline: the big figure at the screen edge, then the smaller ones
    // inboard, a bullet before each; on the left the state word lines up on
    // the first smaller one. Right blade mirrored: units outboard of values.
    {
        const float gap = 10 * frame.U / frame.UX;
        float x = 14;
        bool any = false, first_small = true;
        for (int i = 0; i < canopy::kFigures; ++i) {
            const auto& fig = c.figures[i];
            const bool big = i == 0;
            if (!fig.shown || (!big && !fig.known)) continue;
            const float a = alpha_of(fig.stale);
            if (any) {
                text_.panel(layer, "\xe2\x80\xa2", left, x, baseline(canopy::kTextUnit), canopy::kTextUnit, !left, kBulletGrey, a);
                x += text_.design_advance("\xe2\x80\xa2", canopy::kTextUnit) + gap;
            }
            any = true;
            if (!big && first_small) { if (left) state_x = x; first_small = false; }
            if (!fig.known) {
                text_.panel(layer, fig.value, left, x, 512, canopy::kTextBig, !left, kNoValue, 1.0f);
                x += text_.design_advance(fig.value, canopy::kTextBig) + gap;
                continue;
            }
            const float vsize = big ? canopy::kTextBig : canopy::kTextUnit;
            const float usize = canopy::figure_unit_size(big, fig.unit);
            const auto alert_rgb = darkened(theme_alert_color(fig.alert, th.text), fig.blink ? 0.22f : 1.0f);
            const float* rgb = fig.alert ? alert_rgb.data() : th.text;
            const float va = fig.alert ? a : a * (big ? 1.0f : 0.82f), ua = fig.alert ? a : a * 0.72f;
            if (left) {
                text_.panel(layer, fig.value, true, x, baseline(vsize), vsize, false, rgb, va);
                x += digits_width(fig.value, vsize);
                text_.panel(layer, fig.unit, true, x, baseline(usize), usize, false, rgb, ua);
                x += text_.design_advance(fig.unit, usize);
            } else {
                text_.panel(layer, fig.unit, false, x, baseline(usize), usize, true, rgb, ua);
                x += text_.design_advance(fig.unit, usize);
                text_.panel(layer, fig.value, false, x, baseline(vsize), vsize, true, rgb, va);
                x += digits_width(fig.value, vsize);
            }
            x += gap;
        }
    }
    const float* red = canopy::kAlertRed;
    auto alert_color = [&](int alert, const float* normal) { return canopy::alert_rgb(alert, normal); };
    // The right blade's words, STANDBY, IDLE and the VTX heat warning's:
    // their inboard end where DISARMED's sits on the left blade (from its
    // resting x, 60, not the live one), but not past the edge's margin (14,
    // where the figures start) - CAM OFF SOON is longer than DISARMED - as
    // the VRX Pro places them (hud/hud_canopy.cpp).
    if (!left)
        state_x = std::max(14.0f, 60 + text_.design_advance("DISARMED", canopy::kTextState) -
                                      text_.design_advance(p.state, canopy::kTextState));
    const float state_width = text_.design_advance(p.state, canopy::kTextState);
    // REC, on the same line as the state (the flight timer, once armed), in a
    // gap of its own before it, towards the screen edge - as the VRX Pro draws it (hud/hud_canopy.cpp).
    // A round red dot that flashes while recording, then REC; or, steady, why
    // a recording went off, in amber.
    const bool rec_on = left && (p.recording || !p.rec_failed.empty());
    const std::string rec_word = p.recording ? std::string("REC") : p.rec_failed;
    constexpr float rec_dot = canopy::kRecDot, rec_sp = 6;
    const float rec_word_w = rec_on ? text_.design_advance(rec_word, canopy::kTextRow) : 0.0f;
    const float rec_w = rec_dot + rec_sp + rec_word_w;
    // Outboard of REC, what else is on: the WiFi AP (accent) and Debug
    // (amber), as icons - the VRX Pro's shapes (ui/status_icons.hpp).
    struct StatusMark { bool on; canopy::StatusIcon shape; const float* rgb; };
    // An icon is kStatusIconH rows tall; its width is in columns, which are
    // narrower than rows (as hud/hud_canopy.cpp: * U / UX).
    const float row_col = frame.U / frame.UX;
    const StatusMark marks[2] = {{left && p.wifi, canopy::StatusIcon::Wifi, th.accent},
                                 {left && p.debug, canopy::StatusIcon::Debug, canopy::kAlertAmber}};
    float icons_w = 0;
    for (const auto& m : marks)
        if (m.on) { const auto s = canopy::status_icon(m.shape); icons_w += canopy::kStatusIconH * s.ink_w / s.ink_h * row_col + canopy::kStatusSp; }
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
    // The rules, from their masks (bake_rule), in runs of whole columns:
    // broken around the state label and REC's gap on the ARM line, split where
    // the arm wipe's front is - the accent before it - and ended where the
    // link's sweep has reached. Picked or not, the same rule: the picker marks
    // its side by the name over the blade alone, as the VRX Pro's
    // (draw_canopy_pick).
    for (int row = 0; row < 2; ++row) {
        const float y = row == 0 ? 456.0f : 596.0f, reach = p.picked ? canopy::kFrameEnd : canopy::kFrameEnd * p.rule;
        const Rule& rule = rules_[left ? 0 : 1][row];
        auto column = [&](float x) { return int32_t(std::lround(canopy::project(width_, height_, left, x, y, scale_, place_).x)); };
        auto run = [&](float from, float to, bool accent) {
            if (to <= from) return;
            const int32_t a = column(left ? from : to), b = column(left ? to : from);   // a up to b
            const lv_area_t saved = layer->_clip_area;
            for (size_t i = 0; i < rule.tiles.size(); ++i) {
                const auto& t = rule.tiles[i];
                lv_area_t clip = saved;
                clip.x1 = std::max({clip.x1, a, int32_t(t.x)}); clip.x2 = std::min({clip.x2, b - 1, int32_t(t.x + t.width - 1)});
                if (clip.x1 > clip.x2) continue;
                layer->_clip_area = clip;
                lv_draw_image_dsc_t image; lv_draw_image_dsc_init(&image);
                image.src = &rule.images[i]; image.recolor = color(accent ? th.accent : rest); image.recolor_opa = LV_OPA_COVER;
                image.opa = opacity(p.rail_dim);
                lv_area_t area{t.x, t.y, t.x + t.width - 1, t.y + t.height - 1};
                lv_draw_image(layer, &image, &area);
            }
            layer->_clip_area = saved;
        };
        std::vector<std::array<float, 2>> gaps;
        if (row == 0) {
            if (bar_on) gaps.push_back({rec_a, rec_b});
            gaps.insert(gaps.end(), word_gaps.begin(), word_gaps.end());
        }
        gaps.push_back({reach, reach});   // the end
        float from = -canopy::kBleed;
        for (const auto& g : gaps) {
            const float to = std::min(reach, g[0]);
            if (to > from) {
                const float cut = std::clamp(p.arm_front, from, to);
                run(from, cut, true); run(cut, to, false);
            }
            from = std::max(from, g[1]);
        }
    }
    // The two tracks, their names before them: the thick one, the thin one
    // under it. A data track is named in the text colour, an accent one in
    // its own; the pack's warning (alert) and the video link's (link_alert)
    // colour both. Blinking, the name darkened as the headline and only the
    // track's lit segments dimmed: the unlit ones keep their faint 0.12.
    {
        float label_width = 0;
        for (const auto& t : c.tracks) if (t.shown) label_width = std::max(label_width, text_.design_advance(t.label, canopy::kTextLabel));
        const float start = 14 + label_width + 12;
        for (int i = 0; i < canopy::kTracks; ++i) {
            const auto& t = c.tracks[i];
            if (!t.shown) continue;
            const bool data = t.color == canopy::TrackColor::Data;
            const float k = t.alert && t.blink ? 0.22f : 1.0f;
            const float* track_rgb = t.alert ? theme_alert_color(t.alert, th.data) : alert_color(t.link_alert, data ? th.data : th.accent);
            const auto label_rgb = darkened(t.alert ? theme_alert_color(t.alert, th.text) : alert_color(t.link_alert, data ? th.text : th.accent), k);
            const float a = alpha_of(t.stale);
            text_.panel(layer, t.label, left, 14, i == 0 ? 527 : 537, canopy::kTextLabel, !left, label_rgb.data(), a);
            track(layer, left, start, 271, i == 0 ? 525 : 534, i == 0 ? 9 : 4, t.segments, t.level, track_rgb, a, p.block, k);
        }
    }
    if (!p.state.empty()) {
        const float state_y = 456 + canopy::kTextState * scale_ / frame.U / 2;
        const bool state_blink = p.state_alert && p.primary_blink_dim;
        // At full strength whatever the panel's dimming, idle or stale, as
        // on the VRX Pro (hud/hud_canopy.cpp draws it undimmed); IDLE's mark
        // fades in on its own.
        const float state_alpha = p.state_opacity;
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
            const float xa = canopy::project(width_, height_, left, state_x + w * from, 456, scale_, place_).x;
            const float xb = canopy::project(width_, height_, left, state_x + w * to, 456, scale_, place_).x;
            if (from > 0) clip.x1 = std::max(clip.x1, int32_t(std::lround(std::min(xa, xb))));
            if (to < 1) clip.x2 = std::min(clip.x2, int32_t(std::lround(std::max(xa, xb))) - 1);
            if (clip.x1 <= clip.x2) {
                layer->_clip_area = clip;
                text_.panel(layer, text, left, state_x, state_y, canopy::kTextState, !left, rgb, state_alpha);
                layer->_clip_area = saved;
            }
        };
        // At rest the slate every receiver draws it in (canopy::kRestRgb, as
        // hud/hud_canopy.cpp), the accent while armed.
        // LAND NOW's dim half darkened to 0.30, drawn solid (hud/hud_canopy.cpp).
        const auto state_dark = darkened(theme_alert_color(p.state_alert, th.accent), state_blink ? 0.30f : 1.0f);
        const float* new_rgb = p.state_alert ? state_dark.data() : (left && p.armed ? th.accent : canopy::kRestRgb);
        word(p.state, state_width, sw.new_from, sw.new_to, new_rgb);
        if (word_wipe) word(p.state_old, old_width, sw.old_from, sw.old_to, p.armed ? canopy::kRestRgb : th.accent);
    }
    {
        // The icons' strokes, projected point by point onto the blade, each
        // icon centred on the rail.
        float x = bar_x;
        for (const auto& m : marks) {
            if (!m.on) continue;
            const auto s = canopy::status_icon(m.shape);
            const float k = canopy::kStatusIconH / s.ink_h;   // rows per icon unit
            auto at = [&](canopy::IconPoint q) {
                return canopy::project(width_, height_, true, x + (q.x - s.ink_x) * k * row_col, 456 - canopy::kStatusIconH / 2 + (q.y - s.ink_y) * k, scale_, place_);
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
            x += canopy::kStatusIconH * s.ink_w / s.ink_h * row_col + canopy::kStatusSp;
        }
    }
    if (rec_on) {
        const auto a = canopy::project(width_, height_, true, rec_x, 456 - rec_dot / 2, scale_, place_);
        const auto b = canopy::project(width_, height_, true, rec_x + rec_dot, 456 + rec_dot / 2, scale_, place_);
        if (!p.recording || p.rec_dot) {
            lv_draw_rect_dsc_t dot; lv_draw_rect_dsc_init(&dot); dot.bg_color = color(red); dot.bg_opa = opacity(p.dim * p.block);
            dot.radius = LV_RADIUS_CIRCLE;
            lv_area_t box{int32_t(std::lround(a.x)), int32_t(std::lround(a.y)), int32_t(std::lround(b.x)) - 1, int32_t(std::lround(b.y)) - 1};
            if (p.recording && p.rec_direct) {   // hollow: the stream as it comes
                dot.border_color = dot.bg_color; dot.border_opa = dot.bg_opa; dot.bg_opa = LV_OPA_TRANSP;
                dot.border_width = std::max<int32_t>(2, int32_t(std::lround((b.y - a.y) * canopy::kRecRing / rec_dot)));
            }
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
            const int32_t cut = int32_t(std::lround(canopy::project(width_, height_, true, wx + ww * f, 456, scale_, place_).x));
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
    // The two rows: whose reading it is (an icon in a slot of its own, at the
    // screen edge), then its pieces - on the right blade ending against the
    // icon. Set as the VRX Pro sets them (hud/hud_canopy.cpp): igap (8
    // columns) between an icon and the text either side, a bullet before an
    // icon at 0.68 of the row's colour, each part's gap in tenths of igap
    // (1.6 before the supply). They take the radio's brightness, not a stale
    // flight controller's 0.75 (hud_canopy.cpp likewise).
    const float row_alpha = p.dim * p.block;
    const float igap = 8, icon_slot = 14 * 1.35f * frame.U / frame.UX;
    auto glyph = [](canopy::RowIcon i) -> const char* {
        switch (i) {
        case canopy::RowIcon::Drone: return "\xee\x80\x80";
        case canopy::RowIcon::Goggles: return "\xee\x80\x81";
        case canopy::RowIcon::Distance: return "\xee\x80\x82";
        default: return "";
        }
    };
    for (int i = 0; i < canopy::kRows; ++i) {
        const auto& r = c.rows[i];
        if (!r.shown) continue;
        const float y = i == 0 ? 560 : 584;
        struct Piece { std::string text; std::array<float, 3> rgb; float gap; bool icon; };
        std::vector<Piece> pieces;
        for (const auto& part : r.parts) {
            const float g = pieces.empty() ? 0.0f : igap * part.gap / 10.0f;
            if (part.kind == canopy::RowPart::Kind::Icon) pieces.push_back({glyph(part.icon), darkened(th.text, 1), g, true});
            else if (part.kind == canopy::RowPart::Kind::Bullet) pieces.push_back({part.text, darkened(th.text, 0.68f), g, false});
            else pieces.push_back({part.text, darkened(alert_color(part.alert, th.text), 1), g, false});
        }
        auto width = [&](const Piece& piece) { return piece.icon ? icon_slot : text_.design_advance(piece.text, canopy::kTextRow); };
        float x = 14;
        if (r.icon != canopy::RowIcon::None) {
            text_.panel(layer, glyph(r.icon), left, x, y, canopy::kTextRow, !left, th.text, row_alpha);
            x += icon_slot + igap;
        }
        if (left)
            for (const auto& piece : pieces) {
                x += piece.gap;
                text_.panel(layer, piece.text, true, x, y, canopy::kTextRow, false, piece.rgb.data(), row_alpha);
                x += width(piece);
            }
        else
            for (auto it = pieces.rbegin(); it != pieces.rend(); ++it) {
                text_.panel(layer, it->text, false, x, y, canopy::kTextRow, true, it->rgb.data(), row_alpha);
                x += width(*it) + it->gap;
            }
    }
}
void HudView::status(lv_layer_t* layer) {
    if (!data_.show_status) return;
    const auto& th = hud_theme_at(data_.theme); const std::string title = "KESTREL";
    text_.canvas(layer, title, (width_ - text_.advance(title) * 48 / canopy::kFontPixels) / 2, height_ * 0.39f, 48, false, th.text, 0.9f);
    text_.canvas(layer, data_.status, (width_ - text_.advance(data_.status) * 20 / canopy::kFontPixels) / 2, height_ * 0.44f, 20, false, th.quiet, 1);
}
} // namespace kestrel_ui
