#pragma once
#include "hud_protocol.hpp"
#include "ui/arena.hpp"
#include "ui/canopy.hpp"
#include "ui/projective.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace kestrel_ui {
// Where the ARENA panels sit, as the VRX Pro lays them out (hud/hud_arena.cpp):
// world units at the canopy's depth, each side seen through its wing's yaw
// only - not the canopy's slant, which is the canopy's own (hud_canopy.cpp
// slant_mvp) - at UI scale s; moved whole where the HUD sits
// (ui/hud_place.hpp; canopy::place_shift, as the canopy's wings).
struct ArenaGeometry {
    int width = 0, height = 0;
    float s = 1, fw = 0, fh = 0;
    hud_place::Edges edges;
    ArenaGeometry(int w, int h, float scale, hud_place::Placement place = {})
        : width(w), height(h), s(scale), edges(hud_place::edges(place)) {
        fh = std::tan(0.785f / 2) * 3.2f;
        fw = fh * w / h;
    }
    // The hex panel's rectangle: its left (x0), bottom, width and height.
    float panel_x(bool left) const { return left ? -fw : fw - (arena::kPanelWidth + 0.05f) * s; }
    float panel_y() const { return -fh; }
    float panel_w() const { return arena::kPanelWidth * s; }
    float panel_h() const { return arena::kPanelHeight * s; }
    // The rows' anchor: left edge (left) or right edge (right), and the first
    // bar's bottom.
    float content_x(bool left) const { return left ? -fw + 0.34f : fw - 0.34f; }
    float content_y() const { return -fh + 0.04f + 0.15f + 0.04f * s; }
    float bar_x(bool left) const { return left ? content_x(true) : content_x(false) - arena::kBarWidth * s; }
    canopy::Point project(bool left, float x, float y) const { return canopy::project_world(width, height, left, x, y, s, false, edges); }
    // A world point in the canopy mockup's units, for PerspectiveText::panel.
    std::array<float, 2> mockup(bool left, float x, float y) const {
        const auto f = canopy::screen_frame(width, height, s);
        return {left ? (x - f.LX) / f.UX : (f.RX - x) / f.UX, 620.0f - canopy::kDrop - (y - f.BY) / f.U};
    }
    // The renderer's region for a side: the panel and the longest rows, with a
    // margin, within its half of the screen.
    hud_ipc::Region region(bool left) const {
        const float x0 = left ? -fw : fw - 0.34f - 1.3f * s, x1 = left ? -fw + 0.34f + 1.3f * s : fw;
        const float y0 = -fh, y1 = -fh + panel_h() + 0.02f;
        float a = float(width), b = 0, top = float(height);
        for (float x : {x0, x1}) for (float y : {y0, y1}) {
            const auto p = project(left, x, y);
            a = std::min(a, p.x); b = std::max(b, p.x); top = std::min(top, p.y);
        }
        const int margin = std::max(4, height / 135);
        const int t = std::clamp(int(std::floor(top)) - margin, 0, height - 1);
        int l, r;
        // From the HUD's edge: the frame clips what is past it, as the VRX
        // Pro's scissor does (hud/osd_frame.cpp).
        const int edge_l = int(std::floor(width * edges.left)), edge_r = width - int(std::floor(width * edges.right));
        if (left) { l = edge_l; r = std::clamp(int(std::ceil(b)) + margin, l + 1, width / 2); }
        else { l = std::clamp(int(std::floor(a)) - margin, width / 2, edge_r - 1); r = edge_r; }
        return {uint32_t(l), uint32_t(t), uint32_t(r - l), uint32_t(height - t),
                left ? hud_ipc::Role::LeftWing : hud_ipc::Role::RightWing};
    }
};

// The hex panel (the VRX Pro's CanvasGles::hex_panel, alpha 0.95): a
// trapezoid narrowing 30% to its top, its ground fading towards the top and
// the screen's centre, and a grid of white lines over it fading the same way.
// Baked once, as two A8 masks cropped to where it lands (ground, grid), and
// put together in a theme's ground colour as an ARGB8888 image.
struct ArenaPanelMask {
    int x = 0, y = 0, width = 0, height = 0;
    std::vector<uint8_t> ground, grid;
};
inline ArenaPanelMask bake_arena_panel(const ArenaGeometry& g, bool left) {
    constexpr float kAlpha = 0.95f;
    const float x0 = g.panel_x(left), y0 = g.panel_y(), w = g.panel_w(), h = g.panel_h();
    // The rectangle's corners as the unit square's: (0,0) its top left.
    const std::array<canopy::Point, 4> q{g.project(left, x0, y0 + h), g.project(left, x0 + w, y0 + h),
                                         g.project(left, x0 + w, y0), g.project(left, x0, y0)};
    const canopy::Homography map(q);
    float min_x = float(g.width), min_y = float(g.height), max_x = 0, max_y = 0;
    for (auto p : q) { min_x = std::min(min_x, p.x); max_x = std::max(max_x, p.x); min_y = std::min(min_y, p.y); max_y = std::max(max_y, p.y); }
    ArenaPanelMask m;
    m.x = std::max(0, int(std::floor(min_x)) - 1); m.y = std::max(0, int(std::floor(min_y)) - 1);
    m.width = std::min(g.width, int(std::ceil(max_x)) + 2) - m.x;
    m.height = std::min(g.height, int(std::ceil(max_y)) + 2) - m.y;
    if (m.width <= 0 || m.height <= 0) return {};
    m.ground.assign(size_t(m.width) * m.height, 0); m.grid.assign(size_t(m.width) * m.height, 0);
    // One sample: the ground's alpha and the grid's at a world point.
    auto sample = [&](float wx, float wy, float& ground, float& grid) {
        ground = grid = 0;
        // The trapezoid: each row narrower by 30% at the top, centred.
        const float ry = (wy - y0) / h;
        if (ry < -0.01f || ry > 1.01f) return;
        const float sw = w * (1 - 0.3f * ry), sx = x0 + (w - sw) / 2;
        const float rx = (wx - sx) / sw;
        // (the last column's line lies just past the edge)
        if (rx < 0 || rx > 1 + 0.002f / sw) return;
        auto fade_x = [&](float r) { return left ? 1 - r : r; };
        if (ry >= 0 && ry <= 1 && rx <= 1) ground = std::min(1.0f, kAlpha * 1.25f * fade_x(rx) * (1 - ry));
        // The grid: 8 rows of lines 0.003 high (faded by their tenth of the
        // width), 10 columns 0.002 wide (by their eighth of the height).
        constexpr int kRows = 8, kCols = 10;
        const float base = kAlpha * 0.40f;
        if (const int i = int(std::floor(ry * kRows)); rx <= 1 && i >= 0 && i < kRows && wy < y0 + float(i) / kRows * h + 0.003f) {
            const float mid = (std::floor(std::min(rx, 0.999f) * 10) + 0.5f) / 10;
            const float a = base * fade_x(mid) * (1 - float(i) / kRows);
            if (a > 0.01f) grid = a;
        }
        if (ry < 0 || ry > 1) return;
        const float mid_y = (std::floor(std::min(ry, 0.999f) * kRows) + 0.5f) / kRows;
        if (const int j = int(std::floor(rx * kCols)); j >= 0 && j <= kCols && wx < sx + float(j) / kCols * sw + 0.002f) {
            const float a = base * fade_x(float(j) / kCols) * (1 - mid_y);
            if (a > 0.01f) grid = std::max(grid, a);
        }
    };
    for (int y = 0; y < m.height; ++y) for (int x = 0; x < m.width; ++x) {
        float ground = 0, grid = 0;
        for (float dy : {0.25f, 0.75f}) for (float dx : {0.25f, 0.75f}) {
            const auto uv = map.inverse(m.x + x + dx, m.y + y + dy);
            if (!std::isfinite(uv.x) || !std::isfinite(uv.y)) continue;
            float a, b;
            sample(x0 + uv.x * w, y0 + h - uv.y * h, a, b);
            ground += a / 4; grid += b / 4;
        }
        m.ground[size_t(y) * m.width + x] = uint8_t(std::clamp(ground * 255 + 0.5f, 0.0f, 255.0f));
        m.grid[size_t(y) * m.width + x] = uint8_t(std::clamp(grid * 255 + 0.5f, 0.0f, 255.0f));
    }
    return m;
}
// The panel in a ground colour, the grid over it in white: ARGB8888 (B, G,
// R, A in memory), straight alpha.
inline std::vector<uint8_t> arena_panel_pixels(const ArenaPanelMask& m, const float* rgb) {
    std::vector<uint8_t> out(m.ground.size() * 4);
    for (size_t i = 0; i < m.ground.size(); ++i) {
        const float g = m.ground[i] / 255.0f, l = m.grid[i] / 255.0f;
        const float a = l + g * (1 - l);
        uint8_t* p = &out[i * 4];
        if (a <= 0) { p[0] = p[1] = p[2] = p[3] = 0; continue; }
        for (int c = 0; c < 3; ++c) {
            const float v = (l + rgb[c] * g * (1 - l)) / a;
            p[2 - c] = uint8_t(std::clamp(v * 255 + 0.5f, 0.0f, 255.0f));
        }
        p[3] = uint8_t(std::clamp(a * 255 + 0.5f, 0.0f, 255.0f));
    }
    return out;
}
} // namespace kestrel_ui
