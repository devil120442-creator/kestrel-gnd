// The freestyle tricks over the picture on the AR9311 receivers (HUD > Trick Score): the VRX
// Pro's look (hud/hud_tricks.cpp) drawn with LVGL from BackendState::tricks, which the app fills
// from motion::Tricks each frame. Tiered by points - white, lime and glowing, cyan with sparks,
// amber on a stamp with a shake - every word outlined so it reads over sky; the score on a plate,
// the combo's multiplier in a ring of the time left, a big call-out when a combo banks, and the
// flight's card on disarming (above Betaflight's STATS page while that is up).
//
// What it costs: these receivers repaint a whole 1080p frame in ~30 ms, and the overlay's every
// other frame (update_tricks) for the second or two a trick is up. So each frame is first laid
// out without drawing (View::update_tricks): every word, box, arc and spark as a rectangle and
// what it shows, and only those that changed since the last repaint are repainted - where they
// were and where they are, a few rectangles - never a band of empty screen. Text stays at
// fixed sizes (a size that changed every frame would be rasterised every frame): words slide and fade rather
// than scale or turn, and a number counting up is drawn digit by digit, so it is rasterised
// once for each digit, not once for each frame it counts. The sparks are worked out from the
// time since the trick landed, not kept, so any repaint draws them the same.
#include "view.hpp"
#include "ui/hud_theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace kestrel_ui {
namespace {

constexpr float kPi = 3.14159265358979f;
// The trick's timeline, ms after it was read (the VRX Pro's).
constexpr int64_t kLandMs = 440, kHoldMs = 1150, kFlyMs = 300, kArriveMs = kHoldMs + kFlyMs;
constexpr int64_t kCountUpMs = 700, kCardInMs = 250, kCardOutMs = 600, kCalloutMs = 2200;
constexpr int64_t kFar = int64_t(1) << 40;
// Repainted at most this often while something moves (update_tricks): two 60 Hz frames, less
// the frame clock's jitter.
constexpr int64_t kRepaintMs = 29;

const float kLime[3] = { 0.70f, 1.00f, 0.00f };
const float kCyan[3] = { 0.00f, 0.90f, 1.00f };
const float kGold[3] = { 1.00f, 0.69f, 0.13f };
const float kRed[3] = { 1.00f, 0.30f, 0.25f };
const float kWhite[3] = { 1.0f, 1.0f, 1.0f };
const float kDark[3] = { 0.0f, 0.03f, 0.055f };
const float kInk[3] = { 0.02f, 0.06f, 0.09f };
const char* const kCallout[6] = { "", "", "NICE!", "SICK!", "HUGE!", "INSANE!" };

float clamp01(float t) { return t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t; }
float ease_out(float t) { t = 1.0f - clamp01(t); return 1.0f - t * t * t; }
float ease_back(float t) {
    t = clamp01(t);
    const float c = 1.70158f, u = t - 1.0f;
    return 1.0f + (c + 1.0f) * u * u * u + c * u * u;
}
int tier_of(int points) { return points >= 900 ? 3 : points >= 300 ? 2 : points >= 150 ? 1 : 0; }
const float* tier_colour(int t) { return t >= 3 ? kGold : t == 2 ? kCyan : t == 1 ? kLime : kWhite; }
float noise(uint32_t s) {
    s ^= s >> 16; s *= 0x7feb352dU; s ^= s >> 15; s *= 0x846ca68bU; s ^= s >> 16;
    return (s & 0xffffff) / 16777216.0f;
}
std::string commas(int v) {
    const std::string raw = std::to_string(std::max(0, v));
    std::string out;
    for (size_t i = 0; i < raw.size(); i++) {
        if (i > 0 && (raw.size() - i) % 3 == 0) out += ',';
        out += raw[i];
    }
    return out;
}
lv_color_t colour(const float* rgb) { return lv_color_make(uint8_t(rgb[0] * 255), uint8_t(rgb[1] * 255), uint8_t(rgb[2] * 255)); }
lv_opa_t opa(float v) { return lv_opa_t(std::clamp(v * 255.0f, 0.0f, 255.0f)); }

// The layout pass (View::update_tricks): while g_marks is set, the drawing helpers below draw
// nothing and say instead where they would draw and a hash of what (TrickMark).
std::vector<TrickMark>* g_marks = nullptr;
uint64_t mix(uint64_t h, uint64_t v) { return (h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2))) * 0x100000001b3ULL; }
uint64_t bits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
uint64_t rgb_bits(const float* c) { return c ? (bits(c[0]) << 40) ^ (bits(c[1]) << 20) ^ bits(c[2]) : 0; }
void mark(lv_area_t r, uint64_t what) { g_marks->push_back({ r, what }); }
// Drawing, what lies outside the rectangle being painted is not asked of LVGL: Trick Score is
// drawn once for each rectangle update_tricks invalidates, and most of it is outside each.
bool outside(const lv_layer_t* layer, const lv_area_t& r) {
    const lv_area_t& c = layer->_clip_area;
    return r.x2 < c.x1 || r.x1 > c.x2 || r.y2 < c.y1 || r.y1 > c.y2;
}

void box(lv_layer_t* layer, float x, float y, float w, float h, float radius, const float* fill, float fill_a,
         const float* edge = nullptr, float edge_a = 0, float edge_w = 0) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = int32_t(radius);
    d.bg_color = colour(fill);
    d.bg_opa = opa(fill_a);
    if (edge && edge_w > 0) { d.border_color = colour(edge); d.border_opa = opa(edge_a); d.border_width = std::max(1, int(edge_w)); }
    else d.border_opa = LV_OPA_TRANSP;
    const lv_area_t a{ int32_t(x), int32_t(y), int32_t(x + w) - 1, int32_t(y + h) - 1 };
    if (g_marks) {
        uint64_t k = mix(1, uint64_t(d.radius));
        k = mix(k, lv_color_to_u32(d.bg_color)); k = mix(k, d.bg_opa);
        k = mix(k, lv_color_to_u32(d.border_color)); k = mix(k, d.border_opa); k = mix(k, uint64_t(d.border_width));
        mark(a, k);
        return;
    }
    if (outside(layer, a)) return;
    lv_draw_rect(layer, &d, &a);
}
// round: round ends (each a disc LVGL masks out - dear for a short stroke drawn often, as a spark).
void line(lv_layer_t* layer, float x0, float y0, float x1, float y1, float w, const float* c, float a, bool round = true) {
    if (a <= 0.01f) return;
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1 = { lv_value_precise_t(x0), lv_value_precise_t(y0) };
    d.p2 = { lv_value_precise_t(x1), lv_value_precise_t(y1) };
    d.color = colour(c);
    d.width = std::max(1, int(w));
    d.opa = opa(a);
    d.round_start = d.round_end = round;
    const float m = d.width * 0.5f + 2;
    const lv_area_t r{ int32_t(std::floor(std::min(x0, x1) - m)), int32_t(std::floor(std::min(y0, y1) - m)),
                       int32_t(std::ceil(std::max(x0, x1) + m)), int32_t(std::ceil(std::max(y0, y1) + m)) };
    if (g_marks) {
        mark(r, mix(mix(mix(mix(mix(mix(mix(2, bits(x0)), bits(y0)), bits(x1)), bits(y1)), uint64_t(d.width)), (uint64_t(d.opa) << 32) | lv_color_to_u32(d.color)), round));
        return;
    }
    if (outside(layer, r)) return;
    lv_draw_line(layer, &d);
}
// An arc from 12 o'clock clockwise, `frac` of the way round.
void arc(lv_layer_t* layer, float x, float y, float r, float w, float frac, const float* c, float a) {
    if (a <= 0.01f || frac <= 0.0f) return;
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center = { int32_t(x), int32_t(y) };
    d.radius = uint16_t(r);
    d.width = std::max(1, int(w));
    d.color = colour(c);
    d.opa = opa(a);
    d.rounded = frac < 0.999f;
    d.start_angle = 270;
    d.end_angle = frac >= 0.999f ? 270 + 359.9f : 270 + 360.0f * frac;
    if (d.end_angle >= 360) d.end_angle -= 360;
    const int32_t m = int32_t(d.radius) + 2;
    const lv_area_t bb{ d.center.x - m, d.center.y - m, d.center.x + m, d.center.y + m };
    if (g_marks) {
        mark(bb, mix(mix(mix(mix(mix(3, uint64_t(d.radius)), uint64_t(d.width)), (uint64_t(d.opa) << 32) | lv_color_to_u32(d.color)),
                     bits(float(d.end_angle))), uint64_t(d.rounded)));
        return;
    }
    if (outside(layer, bb)) return;
    lv_draw_arc(layer, &d);
}

void tri(lv_layer_t* layer, float x0, float y0, float x1, float y1, float x2, float y2, const float* c, float a) {
    if (a <= 0.01f) return;
    lv_draw_triangle_dsc_t d;
    lv_draw_triangle_dsc_init(&d);
    d.bg_color = colour(c);
    d.bg_opa = opa(a);
    d.p[0] = { lv_value_precise_t(x0), lv_value_precise_t(y0) };
    d.p[1] = { lv_value_precise_t(x1), lv_value_precise_t(y1) };
    d.p[2] = { lv_value_precise_t(x2), lv_value_precise_t(y2) };
    const lv_area_t r{ int32_t(std::floor(std::min({ x0, x1, x2 }))) - 1, int32_t(std::floor(std::min({ y0, y1, y2 }))) - 1,
                       int32_t(std::ceil(std::max({ x0, x1, x2 }))) + 1, int32_t(std::ceil(std::max({ y0, y1, y2 }))) + 1 };
    if (g_marks) {
        mark(r, mix(mix(mix(mix(mix(mix(mix(4, bits(x0)), bits(y0)), bits(x1)), bits(y1)), bits(x2)), bits(y2)),
                 (uint64_t(d.bg_opa) << 32) | lv_color_to_u32(d.bg_color)));
        return;
    }
    if (outside(layer, r)) return;
    lv_draw_triangle(layer, &d);
}
// A gradient across a rectangle, top to bottom (vertical) or left to right.
void grad(lv_layer_t* layer, float x, float y, float w, float h, const float* c0, float a0, const float* c1, float a1,
          bool vertical) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_COVER;
    d.bg_grad.dir = vertical ? LV_GRAD_DIR_VER : LV_GRAD_DIR_HOR;
    d.bg_grad.stops_count = 2;
    d.bg_grad.stops[0].color = colour(c0); d.bg_grad.stops[0].opa = opa(a0); d.bg_grad.stops[0].frac = 0;
    d.bg_grad.stops[1].color = colour(c1); d.bg_grad.stops[1].opa = opa(a1); d.bg_grad.stops[1].frac = 255;
    d.border_opa = LV_OPA_TRANSP;
    const lv_area_t r{ int32_t(x), int32_t(y), int32_t(x + w) - 1, int32_t(y + h) - 1 };
    if (r.x2 < r.x1 || r.y2 < r.y1) return;
    if (g_marks) {
        mark(r, mix(mix(mix(mix(mix(5, rgb_bits(c0)), bits(a0)), rgb_bits(c1)), bits(a1)), vertical));
        return;
    }
    if (outside(layer, r)) return;
    lv_draw_rect(layer, &d, &r);
}

}  // namespace

// Text that reads over anything: a dark edge on it (two copies, up-left and down-right, which
// between them edge every side), and a glow in `glow` under that - one copy lower down, a coloured
// shadow. Three draws a word, since four-way outlines and halos (nine draws) cost the AR9311s
// frames; the VRX Pro, whose GPU has room, keeps its full outline and halo (OSD::px_text_fx,
// seventeen draws).
// align: 0 left of x, 1 centred, 2 right of it.
void View::trick_text(lv_layer_t* layer, const std::string& s, float x, float baseline, float px, int align,
                      const float* c, float a, const float* glow, float glow_a) {
    if (s.empty() || a <= 0.01f) return;
    const bool right = align == 2;
    if (align == 1) x -= text_.canvas_advance(s, px) * 0.5f;
    static const int kDir[2][2] = { { 1, 1 }, { -1, -1 } };
    const bool glows = glow && glow_a > 0.01f;
    // Its copies' rectangle: the word moved out by the glow's (or the outline's) offset.
    const int m = glows ? std::max(2, int(px * 0.10f + 0.5f)) : std::max(1, int(px * 0.05f + 0.5f));
    lv_area_t r = text_.canvas_area(s, x, baseline, px, right);
    r = { r.x1 - m, r.y1 - m, r.x2 + m, r.y2 + m };
    if (g_marks) {
        uint64_t k = 6;
        for (char ch : s) k = mix(k, uint8_t(ch));
        k = mix(mix(mix(mix(mix(mix(k, bits(x)), bits(baseline)), bits(px)), uint64_t(right)), rgb_bits(c)), bits(a));
        if (glows) k = mix(mix(k, rgb_bits(glow)), bits(glow_a));
        mark(r, k);
        return;
    }
    if (outside(layer, r)) return;
    const int o = std::max(1, int(px * 0.05f + 0.5f));
    if (std::lround(px * text_.scale()) > 48) {
        // A big word (the trick's name, the score, a call-out): its copies as one image once
        // it holds still (PerspectiveText::canvas_stack), the same pixels within 4 of 255.
        std::vector<PerspectiveText::Copy> copies;
        if (glows) copies.push_back({ { glow[0], glow[1], glow[2] }, a * glow_a * 0.5f, 0, std::max(2, int(px * 0.10f + 0.5f)) });
        for (const auto& d : kDir) copies.push_back({ { kDark[0], kDark[1], kDark[2] }, a * 0.75f, d[0] * o, d[1] * o });
        copies.push_back({ { c[0], c[1], c[2] }, a, 0, 0 });
        text_.canvas_stack(layer, s, x, baseline, px, right, copies);
        return;
    }
    if (glows) {
        const int g = std::max(2, int(px * 0.10f + 0.5f));
        text_.canvas(layer, s, x, baseline, px, right, glow, a * glow_a * 0.5f, 0, g);
    }
    for (const auto& d : kDir) text_.canvas(layer, s, x, baseline, px, right, kDark, a * 0.75f, d[0] * o, d[1] * o);
    text_.canvas(layer, s, x, baseline, px, right, c, a);
}

// A number counting up, as trick_text draws it, a character at a time where the whole would set
// it: the digits are rasterised once, not each figure the count passes through.
void View::trick_number(lv_layer_t* layer, const std::string& s, float x, float baseline, float px, int align,
                        const float* c, float a, const float* glow, float glow_a) {
    if (s.empty() || a <= 0.01f) return;
    if (align) x -= text_.canvas_advance(s, px) * (align == 2 ? 1.0f : 0.5f);
    for (size_t i = 0; i < s.size(); i++)
        trick_text(layer, s.substr(i, 1), x + (i ? text_.canvas_advance(s.substr(0, i), px) : 0.0f), baseline, px, 0, c, a, glow, glow_a);
}

// Where each part sits, and whether it moved: each area repainted when it changes.
void View::update_tricks(uint64_t now) {
    const TrickState& ts = model_.backend.tricks;
    const float u = unit(), cx = width_ * 0.5f;
    const int64_t t = ts.now_ms;
    const bool show = ts.on && !model_.menu_open && model_.scene == SceneMode::Live && !model_.channel_open;
    const int64_t age = ts.have_last ? t - ts.last_ms : kFar;
    const int64_t bq = ts.banked_ms ? t - ts.banked_ms : kFar;
    const bool scoring = show && ts.flying && (ts.tricks > 0 || ts.combo_n > 0);
    const bool popup = show && ts.have_last && age < kArriveMs + 900;     // and its sparks
    const bool callout = show && ts.banked_n >= 2 && bq < kCalloutMs;
    const bool card = show && ts.summary;
    const int64_t ca = card ? t - ts.summary_ms : kFar;

    const float pop_y = height_ * 0.30f;
    const float card_y = ts.stats_page ? 34.0f * u : pop_y - 75.0f * u;
    const lv_area_t areas[3] = {
        { int32_t(cx - 440 * u), int32_t(20 * u), int32_t(cx + 560 * u), int32_t(270 * u) },
        { int32_t(cx - 760 * u), int32_t(pop_y - 200 * u), int32_t(cx + 760 * u), int32_t(pop_y + 170 * u) },
        { int32_t(cx - 620 * u), int32_t(card_y - 20 * u), int32_t(cx + 620 * u), int32_t(card_y + 170 * u) },
    };
    // Each area's state: moving (repaint every frame) or what it shows (repaint when it changes).
    std::string keys[3];
    const bool combo_live = ts.combo_n >= 1 && ts.combo_until_ms > t;
    if (scoring) {
        const bool moving = combo_live || bq < kCountUpMs + 900 || (ts.have_last && age < kArriveMs + 300);
        keys[0] = moving ? "m" + std::to_string(t) : "s" + std::to_string(ts.score) + ":" + std::to_string(ts.combo_n);
    }
    if (popup || callout) keys[1] = "m" + std::to_string(t);
    if (card) {
        const bool moving = ca < 1900 || ts.new_best || ts.summary_for_ms - ca < kCardOutMs;
        keys[2] = (moving ? "m" + std::to_string(t) : "s" + std::to_string(ts.ended_score)) + (ts.stats_page ? "t" : "c");
    }
    bool still = true, moving = false;
    for (int i = 0; i < 3; i++) {
        const bool m = !keys[i].empty() && keys[i][0] == 'm';
        still = still && keys[i] == trick_keys_[i] && !m;
        moving = moving || m;
    }
    (void)now;
    if (still) return;   // nothing moves, nothing changed: what is on the screen stays
    // While something moves, a repaint every other frame (30 a second at 60 Hz): each one costs
    // these receivers 2-9 ms of the UI thread, and a burst of tricks keeps one moving for ten
    // seconds and more (the combo's ring runs down 2.5 s after each trick) - kestrel-gnd went
    // from ~70% to 120% of a core in a flight. The timelines are by the clock, so a skipped frame
    // only shows its motion a frame later. With nothing moving, a change is repainted at once.
    // Until the next repaint, what is drawn is what was painted (trick_shown_): LVGL repaints
    // parts of this layer for others too (a HUD change under it), and the newer state there
    // would tear what moves.
    if (moving && t - trick_shown_.now_ms < kRepaintMs && t >= trick_shown_.now_ms) return;
    for (int i = 0; i < 3; i++) { trick_keys_[i] = keys[i]; trick_areas_[i] = areas[i]; }
    hidden_tricks_ = keys[0].empty() && keys[1].empty() && keys[2].empty();
    trick_shown_ = ts;

    // This frame laid out without drawing, and compared with the last: what changed is repainted,
    // where it was and where it is now.
    std::vector<TrickMark> marks;
    g_marks = &marks;
    draw_tricks(nullptr);
    g_marks = nullptr;
    auto key = [](const TrickMark& m) {
        return mix(mix(mix(mix(m.what, uint64_t(uint32_t(m.area.x1))), uint64_t(uint32_t(m.area.y1))), uint64_t(uint32_t(m.area.x2))),
                   uint64_t(uint32_t(m.area.y2)));
    };
    std::vector<uint64_t> now_keys, then_keys;
    for (const auto& m : marks) now_keys.push_back(key(m));
    for (const auto& m : trick_marks_) then_keys.push_back(key(m));
    std::vector<uint64_t> sorted_now = now_keys, sorted_then = then_keys;
    std::sort(sorted_now.begin(), sorted_now.end());
    std::sort(sorted_then.begin(), sorted_then.end());
    std::vector<lv_area_t> dirty;
    const lv_area_t screen{ 0, 0, width_ - 1, height_ - 1 };
    auto add = [&](lv_area_t r) {
        r = { std::max(r.x1, screen.x1), std::max(r.y1, screen.y1), std::min(r.x2, screen.x2), std::min(r.y2, screen.y2) };
        if (r.x1 <= r.x2 && r.y1 <= r.y2) dirty.push_back(r);
    };
    for (size_t i = 0; i < marks.size(); i++)
        if (!std::binary_search(sorted_then.begin(), sorted_then.end(), now_keys[i])) add(marks[i].area);
    for (size_t i = 0; i < trick_marks_.size(); i++)
        if (!std::binary_search(sorted_now.begin(), sorted_now.end(), then_keys[i])) add(trick_marks_[i].area);
    trick_marks_ = std::move(marks);
    // A few rectangles that never overlap, found in a time that grows with the marks, not their
    // square (a burst is fifty of them): each changed rectangle marks the tiles it touches, a tile
    // keeping the box of what changed in it; a row's run of marked tiles is one rectangle, joined
    // with the run under it that spans the same tiles. Past four, the same with tiles twice as big:
    // each rectangle costs a pass over all LVGL draws (Trick Score's and the rest of the screen's),
    // which outweighs the pixels a fifth saves (counted with valgrind: four came out cheapest).
    std::vector<lv_area_t> rects;
    for (int tile = 32;; tile *= 2) {
        const int tw = (width_ + tile - 1) / tile, th = (height_ + tile - 1) / tile;
        std::vector<lv_area_t> box(size_t(tw) * th, lv_area_t{ 1, 1, 0, 0 });   // x1 > x2: nothing
        for (const auto& r : dirty)
            for (int ty = r.y1 / tile; ty <= r.y2 / tile; ty++)
                for (int tx = r.x1 / tile; tx <= r.x2 / tile; tx++) {
                    const lv_area_t c{ std::max(r.x1, tx * tile), std::max(r.y1, ty * tile), std::min(r.x2, tx * tile + tile - 1),
                                       std::min(r.y2, ty * tile + tile - 1) };
                    auto& b = box[size_t(ty) * tw + tx];
                    b = b.x1 > b.x2 ? c : lv_area_t{ std::min(b.x1, c.x1), std::min(b.y1, c.y1), std::max(b.x2, c.x2), std::max(b.y2, c.y2) };
                }
        struct Run { int from, to; lv_area_t area; };
        std::vector<Run> above, row;
        rects.clear();
        for (int ty = 0; ty <= th; ty++) {
            row.clear();
            for (int tx = 0; ty < th && tx < tw; tx++) {
                const auto& b = box[size_t(ty) * tw + tx];
                if (b.x1 > b.x2) continue;
                if (!row.empty() && row.back().to == tx - 1) {
                    auto& a = row.back().area;
                    a = { std::min(a.x1, b.x1), std::min(a.y1, b.y1), std::max(a.x2, b.x2), std::max(a.y2, b.y2) };
                    row.back().to = tx;
                } else {
                    row.push_back({ tx, tx, b });
                }
            }
            for (const auto& r : above) {
                auto same = std::find_if(row.begin(), row.end(), [&](const Run& n) { return n.from == r.from && n.to == r.to; });
                if (same == row.end()) { rects.push_back(r.area); continue; }
                auto& a = same->area;
                a = { std::min(a.x1, r.area.x1), std::min(a.y1, r.area.y1), std::max(a.x2, r.area.x2), std::max(a.y2, r.area.y2) };
            }
            above.swap(row);
        }
        if (rects.size() <= 4 || tile >= std::max(width_, height_)) break;
    }
    for (const auto& r : rects) lv_obj_invalidate_area(tricks_obj_, &r);
}

void View::draw_tricks(lv_layer_t* layer) {
    const TrickState& ts = trick_shown_;
    const auto& theme = hud_theme_at(model_.theme);
    const float u = unit(), cx = width_ * 0.5f;
    const int64_t t = ts.now_ms;
    const int64_t age = ts.have_last ? t - ts.last_ms : kFar;
    const int64_t bq = ts.banked_ms ? t - ts.banked_ms : kFar;
    const float pop_y = height_ * 0.30f;
    const float ring_x = cx - 92 * u, ring_y = 188 * u, ring_r = 40 * u, score_y = 92 * u;
    // Sparks out of (x, y), worked out from when they flew: n of them, flying out and falling.
    // Nothing may be drawn outside the area it is repainted with (LVGL never clears what spills),
    // so a spark leaving its area is not drawn.
    auto sparks = [&](const lv_area_t& clip, float x, float y, int n, const float* c, float speed, float since_s, float size,
                      uint32_t seed) {
        const float life = 0.85f;
        if (since_s < 0.0f || since_s > life) return;
        const float k = 2.6f, fl = 1.0f - since_s / life;
        const float drift = (1.0f - std::exp(-k * since_s)) / k;
        for (int i = 0; i < n; i++) {
            const float an = noise(seed + i * 3) * 2.0f * kPi, sp = speed * (0.35f + 0.65f * noise(seed + i * 3 + 1));
            const float vx = std::cos(an) * sp, vy = std::sin(an) * sp * 0.7f - 150 * u;
            const float px = x + vx * drift, py = y + vy * drift + 300 * u * since_s * since_s;
            const float tail = 0.025f * std::exp(-k * since_s);
            const float qx = px - vx * tail, qy = py - vy * tail, m = size * 2 + 2;
            if (std::min(px, qx) - m < clip.x1 || std::max(px, qx) + m > clip.x2 ||
                std::min(py, qy) - m < clip.y1 || std::max(py, qy) + m > clip.y2) continue;
            // Flat-ended, as the VRX Pro's (px_line), and each its own mark: a burst repaints round
            // its sparks, not the band they fly across (with the trick's name and stamp under it).
            line(layer, px, py, qx, qy, (size * (0.6f + 0.8f * noise(seed + i * 3 + 2))) * fl + 1, c, fl, false);
        }
    };

    // ---- the score and the combo ----
    const bool scoring = ts.flying && (ts.tricks > 0 || ts.combo_n > 0) && !trick_keys_[0].empty();
    if (scoring) {
        int shown = ts.score;
        float glow = 0.0f;
        if (bq < kCountUpMs + 350) {
            const float k = ease_out(float(bq - 350) / kCountUpMs);
            shown = ts.score_before + int(std::lround((ts.score - ts.score_before) * k));
            glow = 1.0f;
        } else if (bq < kCountUpMs + 750) {
            glow = 1.0f - clamp01(float(bq - 350 - kCountUpMs) / 400.0f);
        }
        const float pw = 340 * u, ph = 84 * u;
        box(layer, cx - pw / 2, score_y - ph / 2 - 10 * u, pw, ph, 16 * u, theme.ground, 0.62f, theme.data, 0.35f, 2 * u);
        trick_text(layer, "SCORE", cx - pw / 2 + 20 * u, score_y + 2 * u, 20 * u, 0, theme.quiet, 0.95f);
        trick_number(layer, commas(shown), cx + pw / 2 - 20 * u, score_y + 16 * u, 54 * u, 2, kWhite, 1.0f, kLime, glow);
        if (ts.banked_n >= 2) sparks(trick_areas_[0], cx, score_y, 30, kLime, 700 * u, bq / 1000.0f, 4 * u, uint32_t(ts.banked_ms));

        // The newest trick's points count into the combo when they land.
        const bool in_combo = ts.have_last && ts.combo_n > 0 && ts.last_ms == ts.combo_until_ms - ts.combo_ms;
        const bool on_way = in_combo && age < kArriveMs;
        const int shown_n = on_way ? ts.combo_n - 1 : ts.combo_n;
        const int shown_p = on_way ? ts.combo_points - ts.last_points : ts.combo_points;
        const int64_t arrived = in_combo ? age - kArriveMs : kFar;
        if (shown_n >= 1 && ts.combo_until_ms > t) {
            const float left = clamp01(float(ts.combo_until_ms - t) / ts.combo_ms);
            const float* rc = left > 0.55f ? kCyan : left > 0.25f ? kGold : kRed;
            const float blink = left < 0.25f ? (std::sin(t / 1000.0f * 2.0f * kPi * 5.0f) > 0.0f ? 1.0f : 0.35f) : 1.0f;
            box(layer, ring_x - ring_r - 12 * u, ring_y - ring_r - 12 * u, 2 * ring_r + 24 * u, 2 * ring_r + 24 * u,
                ring_r + 12 * u, theme.ground, 0.62f);
            arc(layer, ring_x, ring_y, ring_r, 8 * u, 1.0f, kWhite, 0.12f);
            arc(layer, ring_x, ring_y, ring_r + 3 * u, 14 * u, left, rc, 0.22f * blink);
            arc(layer, ring_x, ring_y, ring_r, 8 * u, left, rc, blink);
            const int mult = std::max(1, std::min(5, shown_n));
            const float pop = arrived >= 0 && arrived < 260 ? 1.0f - arrived / 260.0f : 0.0f;
            trick_text(layer, "x" + std::to_string(mult), ring_x, ring_y + 13 * u, 36 * u, 1, kWhite, 1.0f, rc, 0.6f + pop);
            trick_text(layer, "COMBO", ring_x + 72 * u, ring_y - 26 * u, 18 * u, 0, theme.quiet, 1.0f);
            const std::string pts = commas(shown_p);
            trick_text(layer, pts, ring_x + 72 * u, ring_y + 18 * u, 44 * u, 0, kWhite, 1.0f, kLime, pop);
            if (shown_n >= 3) {
                const float fl = 0.6f + 0.4f * std::sin(t / 1000.0f * 10.0f);
                const float px = ring_x + 72 * u + text_.canvas_advance(pts, 44 * u) + 30 * u;
                trick_text(layer, "ON FIRE", px, ring_y + 14 * u, 24 * u, 0, kGold, fl, kGold, 0.8f);
            }
        }
    }

    // ---- a combo banked: its call-out, big, where the trick was ----
    const bool callout = ts.banked_n >= 2 && bq < kCalloutMs && !trick_keys_[1].empty();
    if (callout) {
        const float a = clamp01(bq / 80.0f) * clamp01((kCalloutMs - bq) / 400.0f);
        const float dy = -40 * u * (1.0f - ease_back(bq / 350.0f));
        trick_text(layer, kCallout[std::min(5, ts.banked_mult)], cx, pop_y + 20 * u + dy, 104 * u, 1, kLime, a, kLime, 1.0f);
        trick_text(layer, "x" + std::to_string(ts.banked_mult) + "  -  " + commas(ts.banked_points), cx, pop_y + 84 * u + dy,
                   38 * u, 1, kWhite, a);
    }

    // ---- the trick just landed ----
    if (!callout && ts.have_last && age < kArriveMs + 900 && !trick_keys_[1].empty()) {
        const int tier = tier_of(ts.last_points);
        const float* col = tier_colour(tier);
        const float out = clamp01(float(age - kHoldMs) / kFlyMs);
        const float a = clamp01(age / 120.0f) * (1.0f - ease_out(out));
        float sx = 0, sy = 0;
        if (tier >= 3 && age >= kLandMs && age < kLandMs + 450) {
            const float k = 1.0f - (age - kLandMs) / 450.0f;
            sx = (noise(uint32_t(t)) - 0.5f) * 18 * u * k;
            sy = (noise(uint32_t(t) + 1) - 0.5f) * 12 * u * k;
        }
        const float y = pop_y - 60 * u * (1.0f - ease_back(age / 380.0f)) - 16 * u * ease_out(out) + sy, x = cx + sx;
        static const float kPx[4] = { 64, 64, 72, 84 };
        float name_px = kPx[tier] * u;
        {
            const float room = 1300 * u - (tier >= 3 ? 140 * u : 0), w = text_.canvas_advance(ts.last_name, name_px);
            if (w > room) name_px *= room / w;
        }
        if (a > 0.01f) {
            if (tier >= 3) {
                const float w = text_.canvas_advance(ts.last_name, name_px) + 120 * u, h = 124 * u;
                box(layer, x - w / 2 - 6 * u, y - 20 * u - h / 2 - 6 * u, w + 12 * u, h + 12 * u, 22 * u, kGold, 0.0f, kGold, 0.15f * a, 10 * u);
                box(layer, x - w / 2, y - 20 * u - h / 2, w, h, 18 * u, kGold, 0.18f * a, kGold, 0.95f * a, 5 * u);
            }
            static const float kGlow[4] = { 0.0f, 0.6f, 0.85f, 1.0f };
            const float burst = age >= kLandMs ? std::exp(-(age - kLandMs) / 250.0f) : 0.0f;
            trick_text(layer, ts.last_name, x, y, name_px, 1, col, a, col, std::min(1.0f, kGlow[tier] + 0.8f * burst));
            if (age >= kLandMs - 20) {
                const float pa = float(age - (kLandMs - 20));
                const float pal = clamp01(pa / 100.0f) * (1.0f - ease_out(out));
                const float py = y + 64 * u - 24 * u * (1.0f - ease_back(pa / 260.0f));
                trick_text(layer, "+" + std::to_string(ts.last_points), cx, py, 38 * u, 1, kLime, pal, kLime, 0.6f);
            }
        }
        static const int kSparks[4] = { 10, 18, 28, 48 };
        sparks(trick_areas_[1], cx, pop_y - 20 * u, kSparks[tier], col, (600 + 260 * tier) * u, (age - kLandMs) / 1000.0f, (3 + tier) * u,
               uint32_t(ts.last_ms));
    }

    // ---- the flight's card ----
    if (ts.summary && !trick_keys_[2].empty()) {
        const int64_t ca = t - ts.summary_ms;
        const float a = clamp01(float(ca) / kCardInMs) * clamp01(float(ts.summary_for_ms - ca) / kCardOutMs);
        const float cw = 1180 * u, ch = 150 * u, x0 = cx - cw / 2;
        const float y0 = (ts.stats_page ? 34 * u : pop_y - ch / 2) - 30 * u * (1.0f - ease_back(ca / 450.0f));
        box(layer, x0, y0, cw, ch, 20 * u, theme.ground, 0.82f * a, kLime, 0.55f * a, 3 * u);
        box(layer, x0 + 20 * u, y0, cw - 40 * u, 4 * u, 0, kLime, a);
        trick_text(layer, "FLIGHT", x0 + 40 * u, y0 + 58 * u, 22 * u, 0, theme.quiet, a);
        const int counted = int(std::lround(ts.ended_score * ease_out((ca - 300) / 1100.0f)));
        const float done = clamp01((ca - 1400) / 300.0f);
        trick_number(layer, commas(counted), x0 + 40 * u, y0 + 128 * u, 68 * u, 0, kWhite, a, kLime, ts.new_best ? done : 0.0f);
        if (ts.new_best && ca >= 1450) {
            const float b = clamp01((ca - 1450) / 200.0f) * (0.8f + 0.2f * std::sin(ca / 1000.0f * 6.0f));
            box(layer, x0 + 330 * u, y0 + 76 * u, 168 * u, 46 * u, 23 * u, kLime, a * b);
            trick_text(layer, "NEW BEST", x0 + 414 * u, y0 + 108 * u, 24 * u, 1, kInk, a * b);
            sparks(trick_areas_[2], x0 + 414 * u, y0 + 100 * u, 24, kLime, 600 * u, (ca - 1450) / 1000.0f, 4 * u, uint32_t(ts.summary_ms));
        } else if (!ts.new_best && ts.best > 0) {
            trick_text(layer, "BEST " + commas(ts.best), x0 + 340 * u, y0 + 110 * u, 22 * u, 0, theme.quiet,
                       a * clamp01((ca - 1300) / 200.0f));
        }
        const float f1 = clamp01((ca - 600) / 300.0f), f2 = clamp01((ca - 820) / 300.0f), f3 = clamp01((ca - 1040) / 300.0f);
        const float fx = x0 + 530 * u;
        trick_text(layer, "TRICKS", fx, y0 + 62 * u, 19 * u, 0, theme.quiet, a * f1);
        trick_text(layer, std::to_string(ts.ended_tricks), fx, y0 + 108 * u, 34 * u, 0, kWhite, a * f1);
        trick_text(layer, "BEST COMBO", fx + 130 * u, y0 + 62 * u, 19 * u, 0, theme.quiet, a * f2);
        trick_text(layer, ts.ended_best_combo > 0 ? commas(ts.ended_best_combo) : "-", fx + 130 * u, y0 + 108 * u, 34 * u, 0,
                   kWhite, a * f2);
        if (!ts.best_trick.empty()) {
            // Its slot runs to the card's edge: a long name is set smaller to fit it.
            const float slot = x0 + cw - 30 * u - (fx + 320 * u);
            float bpx = 28 * u;
            const float bw = text_.canvas_advance(ts.best_trick, bpx);
            if (bw > slot) bpx = std::max(14 * u, bpx * slot / bw);
            trick_text(layer, "BEST TRICK", fx + 320 * u, y0 + 62 * u, 19 * u, 0, theme.quiet, a * f3);
            trick_text(layer, ts.best_trick, fx + 320 * u, y0 + 108 * u, bpx, 0, kGold, a * f3);
        }
    }
}


// ---- HUD > Trick Library --------------------------------------------------------------------
// A page over the picture: every trick, the chosen one flown by a quad (the app's poses), how it is
// flown, its points and level, and how often it has landed. After its first paint only the stage
// and the sticks repaint, each frame; the list and the card when the trick or its record changes.
namespace {
struct V3 { float x, y, z; };
V3 vsub(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
float vdot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 vcross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
V3 vnorm(V3 a) { const float m = std::sqrt(vdot(a, a)); return { a.x / m, a.y / m, a.z / m }; }
constexpr int kPose = 16, kHz = 60, kPause = 70;
V3 pose_p(const float* q) { return { q[9], q[10], q[11] }; }
V3 to_world(const float* q, V3 v) {
    return { q[9] + q[0] * v.x + q[1] * v.y + q[2] * v.z, q[10] + q[3] * v.x + q[4] * v.y + q[5] * v.z,
             q[11] + q[6] * v.x + q[7] * v.y + q[8] * v.z };
}
}  // namespace

void View::update_library(uint64_t now) {
    const bool open = model_.library_open && model_.backend.trick_library && !model_.backend.trick_library->empty();
    if (lv_obj_has_flag(library_obj_, LV_OBJ_FLAG_HIDDEN) == open) {
        if (open) lv_obj_remove_flag(library_obj_, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(library_obj_, LV_OBJ_FLAG_HIDDEN);
    }
    if (!open) { library_shown_ = false; return; }
    std::string sig = std::to_string(model_.library_selected) + ":" + std::to_string(model_.theme) + ":" +
                      std::to_string(model_.library_since_us);
    for (const auto& s : model_.backend.trick_library_stats) sig += ":" + std::to_string(s.landed) + s.best;
    if (!library_shown_ || sig != library_sig_) {
        lv_obj_invalidate(library_obj_);
    } else {
        lv_obj_invalidate_area(library_obj_, &library_stage_);
        lv_obj_invalidate_area(library_obj_, &library_sticks_);
    }
    library_shown_ = true;
    library_sig_ = sig;
    library_now_ = now;
}

void View::draw_library(lv_layer_t* layer) {
    if (!model_.backend.trick_library) return;
    const auto& moves = *model_.backend.trick_library;
    const auto& stats = model_.backend.trick_library_stats;
    const auto& theme = hud_theme_at(model_.theme);
    const int sel = std::clamp(model_.library_selected, 0, int(moves.size()) - 1);
    // DISPLAY > UI Scaling, as on the VRX Pro: below 1x the whole page is drawn
    // smaller, centred; above it its headings and key line grow (ts), while the
    // list and the stage, which fill the page, keep their size.
    const float shrink = std::min(1.0f, ui_scale()), ts = std::max(1.0f, ui_scale());
    const float sx = width_ / 1920.0f * shrink, sy = height_ / 1080.0f * shrink, u = sy;
    const float ox = width_ * (1 - shrink) / 2, oy = height_ * (1 - shrink) / 2;
    auto X = [&](float v) { return ox + v * sx; };
    auto Y = [&](float v) { return oy + v * sy; };
    static const float kSkyTop[3] = { 0.05f, 0.16f, 0.27f }, kSkyLow[3] = { 0.18f, 0.36f, 0.50f };
    static const float kGndFar[3] = { 0.11f, 0.20f, 0.14f }, kGndNear[3] = { 0.05f, 0.10f, 0.07f };
    static const float kHaze[3] = { 0.63f, 0.86f, 1.0f }, kGrid[3] = { 0.47f, 0.78f, 0.63f };
    static const float kSteel[3] = { 0.16f, 0.19f, 0.23f }, kLight[3] = { 0.86f, 0.89f, 0.92f };
    static const float kBlack[3] = { 0, 0, 0 };
    static const float* const kLevelCol[3] = { kLime, kCyan, kGold };
    static const char* const kLevel[3] = { "BEGINNER", "INTERMEDIATE", "ADVANCED" };

    // The page and the list.
    box(layer, 0, 0, float(width_), float(height_), 0, theme.ground, 0.55f);
    box(layer, X(90), Y(50), 1740 * sx, 980 * sy, 22 * u, theme.ground, 0.92f, kCyan, 0.25f, 2 * u);
    trick_text(layer, "TRICK LIBRARY", X(140), Y(118), fit("TRICK LIBRARY", 40 * u * ts, 330 * sx), 0, theme.text, 1);
    int landed_n = 0;
    for (const auto& s : stats) if (s.landed > 0) landed_n++;
    const std::string landed_line = std::to_string(landed_n) + " / " + std::to_string(moves.size()) + " LANDED";
    trick_text(layer, landed_line, X(700), Y(118), fit(landed_line, 24 * u * ts, 200 * sx), 2,
               kLime, 1);
    const float row = std::min(64.0f, 820.0f / float(moves.size()));
    for (int k = 0; k < int(moves.size()); k++) {
        const float y = Y(150 + k * row);
        const bool on = k == sel;
        const int landed = k < int(stats.size()) ? stats[k].landed : 0;
        if (on) {
            grad(layer, X(130), y, 580 * sx, (row - 8) * u, kCyan, 0.28f, kCyan, 0.02f, false);
            box(layer, X(130), y + 8 * u, 6 * u, (row - 24) * u, 3 * u, kCyan, 1);
        }
        const float dx = X(162), dy = y + (row * 0.5f - 4) * u, r = 9 * u;
        const float* lc = kLevelCol[std::clamp(moves[k].level, 0, 2)];
        if (landed > 0) { tri(layer, dx, dy - r, dx + r, dy, dx, dy + r, lc, 1); tri(layer, dx, dy - r, dx - r, dy, dx, dy + r, lc, 1); }
        else {
            line(layer, dx, dy - r, dx + r, dy, 2 * u, theme.quiet, 0.6f); line(layer, dx + r, dy, dx, dy + r, 2 * u, theme.quiet, 0.6f);
            line(layer, dx, dy + r, dx - r, dy, 2 * u, theme.quiet, 0.6f); line(layer, dx - r, dy, dx, dy - r, 2 * u, theme.quiet, 0.6f);
        }
        const float fs = std::min(28.0f, row * 0.44f), base = y + (row * 0.5f + fs * 0.32f) * u;
        text_.canvas(layer, moves[k].name, X(188), base, fs * u, false, on ? theme.text : landed ? kLight : theme.quiet, 1);
        text_.canvas(layer, std::to_string(moves[k].points[0]), X(690), base, (fs - 2) * u, true, on ? kLime : theme.quiet, 1);
    }
    text_.canvas(layer, "UP / DOWN: choose    OK: again    BACK: close", X(140), Y(1000),
                 fit("UP / DOWN: choose    OK: again    BACK: close", 20 * u * ts, 1640 * sx), false, theme.quiet, 1);

    // ---- the stage ----
    const TrickLibraryMove& m = moves[sel];
    const float bx = X(750), by = Y(150), bw = 1040 * sx, bh = 540 * sy;
    library_stage_ = { int32_t(bx) - 2, int32_t(by) - 2, int32_t(bx + bw) + 2, int32_t(by + bh) + 2 };
    const int n = int(m.poses.size() / kPose);
    if (n > 0) {
        const float secs = float(library_now_ > model_.library_since_us ? library_now_ - model_.library_since_us : 0) / 1e6f;
        const int i = std::min(n - 1, int(secs * kHz) % (n + kPause));
        const float* cur = &m.poses[size_t(i) * kPose];
        // The view: framed on the path, drifting round it.
        V3 lo{ 1e9f, 1e9f, 1e9f }, hi{ -1e9f, -1e9f, -1e9f };
        for (int j = 0; j < n; j++) {
            const V3 p = pose_p(&m.poses[size_t(j) * kPose]);
            lo = { std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z) };
            hi = { std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z) };
        }
        const V3 c{ (lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2 };
        const float size = std::max({ 2.2f, hi.x - lo.x, hi.y - lo.y, hi.z - lo.z }), d = size * 1.05f + 2.6f;
        const float ang = 0.75f + 0.25f * std::sin(secs * 0.35f);
        const V3 eye{ c.x + d * 0.88f * std::sin(ang), c.y + d * 0.34f, c.z - d * 0.88f * std::cos(ang) };
        const V3 f = vnorm(vsub(c, eye)), r = vnorm(vcross(f, { 0, 1, 0 })), up = vcross(r, f);
        auto P = [&](V3 q, float* x, float* y, float* z) {
            const V3 v = vsub(q, eye);
            *z = vdot(v, f);
            if (*z < 0.29f) return false;
            const float s = bh * 1.05f / *z;
            *x = bx + bw / 2 + vdot(v, r) * s;
            *y = by + bh * 0.6f - vdot(v, up) * s;
            return true;
        };
        // Lines kept to the stage (it is what repaints): cut where they pass behind the eye, then
        // where they leave the stage - never dropped whole, or long grid lines vanish.
        auto seg = [&](V3 p, V3 q, float w, const float* col, float a) {
            constexpr float kNear = 0.3f;
            const float dp = vdot(vsub(p, eye), f), dq = vdot(vsub(q, eye), f);
            if (dp < kNear && dq < kNear) return;
            if (dp < kNear || dq < kNear) {
                const float k = (kNear - dp) / (dq - dp);
                const V3 mm{ p.x + (q.x - p.x) * k, p.y + (q.y - p.y) * k, p.z + (q.z - p.z) * k };
                if (dp < kNear) p = mm; else q = mm;
            }
            float xa, ya, za, xb, yb, zb;
            if (!P(p, &xa, &ya, &za) || !P(q, &xb, &yb, &zb)) return;
            const float h = w * 0.5f + 2;
            const float x_lo = bx + h, x_hi = bx + bw - h, y_lo = by + h, y_hi = by + bh - h;
            float t0 = 0, t1 = 1;
            const float ddx = xb - xa, ddy = yb - ya;
            const float pp[4] = { -ddx, ddx, -ddy, ddy }, qq[4] = { xa - x_lo, x_hi - xa, ya - y_lo, y_hi - ya };
            for (int k = 0; k < 4; k++) {
                if (pp[k] == 0.0f) { if (qq[k] < 0.0f) return; continue; }
                const float r2 = qq[k] / pp[k];
                if (pp[k] < 0.0f) t0 = std::max(t0, r2); else t1 = std::min(t1, r2);
                if (t0 >= t1) return;
            }
            line(layer, xa + ddx * t0, ya + ddy * t0, xa + ddx * t1, ya + ddy * t1, w, col, a);
        };
        // Sky, ground, a haze on the horizon.
        float hx, hy, hz;
        float horizon = by + bh * 0.45f;
        if (P({ eye.x + f.x * 400, eye.y, eye.z + f.z * 400 }, &hx, &hy, &hz)) horizon = std::clamp(hy, by + 4 * u, by + bh - 4 * u);
        grad(layer, bx, by, bw, horizon - by, kSkyTop, 1, kSkyLow, 1, true);
        grad(layer, bx, horizon, bw, by + bh - horizon, kGndFar, 1, kGndNear, 1, true);
        grad(layer, bx, horizon - 50 * u, bw, 50 * u, kHaze, 0, kHaze, 0.22f, true);
        // The ground grid, a metre square (as the VRX Pro's), fogged with distance.
        const float gy = lo.y - 1.1f;
        for (int k = -10; k <= 10; k++)
            for (int dir = 0; dir < 2; dir++)
                for (int sg = 0; sg < 3; sg++) {
                    const float a0 = -10 + sg * 20.0f / 3, a1 = a0 + 20.0f / 3;
                    const V3 p = dir ? V3{ c.x + a0, gy, c.z + k } : V3{ c.x + k, gy, c.z + a0 };
                    const V3 q = dir ? V3{ c.x + a1, gy, c.z + k } : V3{ c.x + k, gy, c.z + a1 };
                    const V3 mid{ (p.x + q.x) / 2, gy, (p.z + q.z) / 2 };
                    const float fog = std::clamp(1.0f - (vdot(vsub(mid, eye), f) - d) / 12.0f, 0.08f, 1.0f);
                    seg(p, q, 1.5f * u, kGrid, (k == 0 ? 0.35f : 0.22f) * fog);
                }
        // The trail: a glow under a bright core, fading behind it.
        for (int j = std::max(3, i - 60); j <= i; j += 3) {
            const float k = 1.0f - float(i - j) / 60.0f;
            const V3 p = pose_p(&m.poses[size_t(j - 3) * kPose]), q = pose_p(&m.poses[size_t(j) * kPose]);
            seg(p, q, (10 + 12 * k) * u, kCyan, 0.10f * k);
            seg(p, q, (2 + 4 * k) * u, kCyan, 0.75f * k);
        }
        // Its shadow.
        {
            float x, y, z;
            if (P({ cur[9], gy, cur[11] }, &x, &y, &z)) {
                const float rx = 0.75f * bh * 1.05f / z;          // about the quad's own span, on the ground
                if (x - rx > bx && x + rx < bx + bw && y + rx * 0.3f < by + bh) box(layer, x - rx, y - rx * 0.3f, 2 * rx, 0.6f * rx, 0.3f * rx, kBlack, 0.4f);
            }
        }
        const float L = 0.72f;
        const V3 arm[4] = { { L, 0, L }, { -L, 0, L }, { L, 0, -L }, { -L, 0, -L } };
        // Ghosts along the way behind it: frame and body.
        for (int k = 4; k >= 1; k--) {
            const int j = i - k * 16;
            if (j < 0) continue;
            const float* g = &m.poses[size_t(j) * kPose];
            const float a = 0.12f + 0.08f * (4 - k);
            for (const V3& am : arm) seg(to_world(g, { 0, 0, 0 }), to_world(g, am), 2 * u, kLight, a);
        }
        // The quad, far parts first: arms and prop discs (front lime, back amber), the body, the lens.
        struct Part { float z; int k; };
        Part parts[4];
        for (int k = 0; k < 4; k++) { float x, y, z; parts[k] = { P(to_world(cur, arm[k]), &x, &y, &z) ? z : 0.0f, k }; }
        std::sort(parts, parts + 4, [](const Part& a, const Part& b) { return a.z > b.z; });
        float ox, oy, oz;
        const bool have_o = P(to_world(cur, { 0, 0, 0 }), &ox, &oy, &oz);
        const float secs_spin = secs * 40.0f;
        for (const Part& pt : parts) {
            const V3 am = arm[pt.k];
            float mx, my, mz;
            if (!have_o || !P(to_world(cur, am), &mx, &my, &mz)) continue;
            const float sc = bh / mz;
            seg(to_world(cur, { 0, 0, 0 }), to_world(cur, am), std::max(2.0f, 0.11f * sc), kSteel, 1);
            seg(to_world(cur, { 0, 0, 0 }), to_world(cur, am), std::max(1.0f, 0.03f * sc), kLight, 0.8f);
            const float* pc = pt.k < 2 ? kLime : kGold;
            float rx[12], ry[12];
            bool ok = true;
            for (int q = 0; q < 12 && ok; q++) {
                const float an = q * 2 * kPi / 12;
                float z;
                ok = P(to_world(cur, { am.x + 0.42f * std::cos(an), 0.07f, am.z + 0.42f * std::sin(an) }), &rx[q], &ry[q], &z) &&
                     rx[q] > bx + 4 && rx[q] < bx + bw - 4 && ry[q] > by + 4 && ry[q] < by + bh - 4;
            }
            if (ok) {
                for (int q = 0; q < 12; q++) {
                    const int q2 = (q + 1) % 12;
                    tri(layer, mx, my, rx[q], ry[q], rx[q2], ry[q2], pc, 0.22f);
                    line(layer, rx[q], ry[q], rx[q2], ry[q2], std::max(1.5f, 0.035f * sc), pc, 0.95f);
                }
                for (int b = 0; b < 2; b++) {
                    const float a0 = secs_spin + pt.k + b * kPi;
                    seg(to_world(cur, { am.x + 0.36f * std::cos(a0), 0.07f, am.z + 0.36f * std::sin(a0) }),
                        to_world(cur, { am.x + 0.36f * std::cos(a0 + 0.5f), 0.07f, am.z + 0.36f * std::sin(a0 + 0.5f) }),
                        std::max(2.0f, 0.05f * sc), kWhite, 0.5f);
                }
                const float gr = 0.10f * sc;
                box(layer, mx - gr, my - gr, 2 * gr, 2 * gr, gr, pc, 0.55f);
            }
        }
        {
            const V3 bd[4] = { { -0.2f, 0.06f, -0.34f }, { 0.2f, 0.06f, -0.34f }, { 0.2f, 0.06f, 0.34f }, { -0.2f, 0.06f, 0.34f } };
            float qx[4], qy[4];
            bool ok = true;
            for (int k = 0; k < 4 && ok; k++) { float z; ok = P(to_world(cur, bd[k]), &qx[k], &qy[k], &z) && qx[k] > bx && qx[k] < bx + bw && qy[k] > by && qy[k] < by + bh; }
            if (ok) {
                tri(layer, qx[0], qy[0], qx[1], qy[1], qx[2], qy[2], kSteel, 1);
                tri(layer, qx[0], qy[0], qx[2], qy[2], qx[3], qy[3], kSteel, 1);
                for (int k = 0; k < 4; k++) line(layer, qx[k], qy[k], qx[(k + 1) % 4], qy[(k + 1) % 4], 2 * u, kCyan, 0.9f);
                float lx, ly, lz;
                if (P(to_world(cur, { 0, 0.14f, 0.4f }), &lx, &ly, &lz)) {
                    const float lr = 0.07f * bh / lz;
                    box(layer, lx - lr * 1.8f, ly - lr * 1.8f, lr * 3.6f, lr * 3.6f, lr * 1.8f, kCyan, 0.35f);
                    box(layer, lx - lr, ly - lr, 2 * lr, 2 * lr, lr, kWhite, 0.9f);
                }
            }
        }
        box(layer, bx, by, bw, bh, 18 * u, kCyan, 0.0f, kCyan, 0.3f, 2 * u);

        // The sticks (mode 2) as the move goes.
        const float* st = cur + 12;   // pitch, yaw, roll, thrust
        const float R = 70 * u, scy = by + bh + 130 * u;
        library_sticks_ = { int32_t(bx + 760 * u - R - 40 * u), int32_t(scy - R - 30 * u), int32_t(bx + 940 * u + R + 40 * u),
                            int32_t(scy + R + 10 * u) };
        auto stick = [&](float cx, float hx2, float hy3) {
            box(layer, cx - R, scy - R, 2 * R, 2 * R, R, kWhite, 0.05f, theme.quiet, 0.45f, 3 * u);
            const float kx = cx + hx2 * (R - 16 * u), ky = scy + hy3 * (R - 16 * u);
            line(layer, cx, scy, kx, ky, 8 * u, kWhite, 0.35f);
            const bool lit = std::fabs(hx2) > 0.2f || std::fabs(hy3) > 0.2f;
            if (lit) box(layer, kx - 28 * u, ky - 28 * u, 56 * u, 56 * u, 28 * u, kLime, 0.25f);
            box(layer, kx - 17 * u, ky - 17 * u, 34 * u, 34 * u, 17 * u, lit ? kLime : kLight, 1);
        };
        auto cl = [](float v) { return std::clamp(v, -1.0f, 1.0f); };
        stick(bx + 760 * u, cl(st[1] / 700.0f), cl(-(st[3] - 1.0f) / 1.1f));
        stick(bx + 940 * u, cl(st[2] / 900.0f), cl(st[0] / 800.0f));
        text_.canvas(layer, "THROTTLE / YAW", bx + 760 * u - text_.canvas_advance("THROTTLE / YAW", 18 * u) / 2, scy + R + 32 * u,
                     18 * u, false, theme.quiet, 1);
        text_.canvas(layer, "PITCH / ROLL", bx + 940 * u - text_.canvas_advance("PITCH / ROLL", 18 * u) / 2, scy + R + 32 * u,
                     18 * u, false, theme.quiet, 1);
    }

    // On the stage: its name, level and points; its record.
    trick_text(layer, m.name, bx + 34 * u, by + 70 * u, 54 * u, 0, theme.text, 1);
    const int lv = std::clamp(m.level, 0, 2);
    const float lw = text_.canvas_advance(kLevel[lv], 20 * u) + 30 * u;
    box(layer, bx + 34 * u, by + 92 * u, lw, 34 * u, 17 * u, kLevelCol[lv], 0.0f, kLevelCol[lv], 1, 2 * u);
    text_.canvas(layer, kLevel[lv], bx + 34 * u + 15 * u, by + 116 * u, 20 * u, false, kLevelCol[lv], 1);
    float px = bx + 34 * u + lw + 14 * u;
    for (int k = 0; k < (m.multi ? 3 : 1); k++) {
        const std::string sp = k == 0 ? std::to_string(m.points[0]) : std::string(k == 1 ? "DOUBLE " : "TRIPLE ") + std::to_string(m.points[k]);
        const float w = text_.canvas_advance(sp, 20 * u) + 28 * u;
        box(layer, px, by + 92 * u, w, 34 * u, 17 * u, k == 0 ? kLime : kGold, 1);
        text_.canvas(layer, sp, px + 14 * u, by + 116 * u, 20 * u, false, kInk, 1);
        px += w + 10 * u;
    }
    const TrickLibraryStat st = sel < int(stats.size()) ? stats[sel] : TrickLibraryStat{};
    trick_text(layer, st.landed ? "LANDED " + std::to_string(st.landed) : "NOT LANDED YET", bx + bw - 34 * u, by + 62 * u, 26 * u, 2,
               st.landed ? kCyan : theme.quiet, 1);
    {
        const float gx = bx + bw - 334 * u, gw = 300 * u, gh = 10 * u, gyb = by + 80 * u;
        const float pr = std::clamp(float(st.landed - st.prev) / float(std::max(1, st.goal - st.prev)), 0.0f, 1.0f);
        box(layer, gx, gyb, gw, gh, gh / 2, kWhite, 0.12f);
        if (pr > 0) grad(layer, gx, gyb, std::max(gh, gw * pr), gh, kCyan, 1, kLime, 1, false);
        text_.canvas(layer, "NEXT: " + std::to_string(st.goal), bx + bw - 34 * u, by + 116 * u, 18 * u, true, theme.quiet, 1);
    }
    if (!st.best.empty()) trick_text(layer, "BEST: " + st.best, bx + bw - 34 * u, by + bh - 24 * u, 22 * u, 2, kGold, 1, kGold, 0.5f);

    // How it is flown, and what is read.
    auto wrap = [&](const std::string& s, float x, float y, float maxw, float fpx, float lh, const float* c) {
        std::string ln, word;
        auto flush = [&] { if (!ln.empty()) { text_.canvas(layer, ln, x, y, fpx, false, c, 1); y += lh; ln.clear(); } };
        for (size_t k = 0; k <= s.size(); k++) {
            if (k < s.size() && s[k] != ' ') { word += s[k]; continue; }
            if (word.empty()) continue;
            const std::string test = ln.empty() ? word : ln + " " + word;
            if (!ln.empty() && text_.canvas_advance(test, fpx) > maxw) { flush(); ln = word; }
            else ln = test;
            word.clear();
        }
        flush();
        return y;
    };
    const float hy2 = wrap(m.how, bx + 6 * u, by + bh + 60 * u, 640 * sx, 26 * u, 38 * u, theme.text);
    text_.canvas(layer, "READ AS", bx + 6 * u, hy2 + 12 * u, 18 * u, false, theme.quiet, 1);
    wrap(m.reads, bx + 6 * u, hy2 + 42 * u, 640 * sx, 21 * u, 28 * u, theme.quiet);
}

}  // namespace kestrel_ui
