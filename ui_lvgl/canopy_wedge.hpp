#pragma once
#include "hud_protocol.hpp"
#include "ui/canopy.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace kestrel_ui {
// The ground under a canopy panel (canopy::kWedge*) as an A8 mask, cropped to
// where it lands on a width x height screen at UI scale s. The build bakes the
// 1.0x mask into canopy-left/right.kui; the HUD renderer bakes the others once,
// when it starts at another scale, never per frame.
struct WedgeMask {
    int x = 0, y = 0, width = 0, height = 0;
    std::vector<uint8_t> alpha;
};
inline WedgeMask bake_wedge(int width, int height, bool left, float s = 1, const hud_place::Edges& place = {}) {
    struct Vertex { canopy::Point p; float alpha; };
    auto sample = [](const Vertex& a, const Vertex& b, const Vertex& c, float x, float y) {
        const float det = (b.p.y - c.p.y) * (a.p.x - c.p.x) + (c.p.x - b.p.x) * (a.p.y - c.p.y);
        if (std::abs(det) < 0.0001f) return 0.0f;
        const float u = ((b.p.y - c.p.y) * (x - c.p.x) + (c.p.x - b.p.x) * (y - c.p.y)) / det;
        const float v = ((c.p.y - a.p.y) * (x - c.p.x) + (a.p.x - c.p.x) * (y - c.p.y)) / det;
        const float w = 1 - u - v;
        if (u < 0 || v < 0 || w < 0) return 0.0f;
        return u * a.alpha + v * b.alpha + w * c.alpha;
    };
    std::array<Vertex, 4> top, bottom;
    float min_x = float(width), min_y = float(height), max_x = 0, max_y = 0;
    for (int i = 0; i < 4; ++i) {
        top[i] = {canopy::project(width, height, left, canopy::kWedgeX[i], canopy::kWedgeTop[i], s, place), canopy::kWedgeA[i]};
        bottom[i] = {canopy::project(width, height, left, canopy::kWedgeX[i], canopy::kWedgeBot[i], s, place), canopy::kWedgeA[i]};
        for (auto v : {top[i], bottom[i]}) {
            min_x = std::min(min_x, v.p.x); max_x = std::max(max_x, v.p.x);
            min_y = std::min(min_y, v.p.y); max_y = std::max(max_y, v.p.y);
        }
    }
    WedgeMask m;
    m.x = std::max(0, int(std::floor(min_x)) - 1); m.y = std::max(0, int(std::floor(min_y)) - 1);
    m.width = std::min(width, int(std::ceil(max_x)) + 1) - m.x;
    m.height = std::min(height, int(std::ceil(max_y)) + 1) - m.y;
    if (m.width <= 0 || m.height <= 0) return {};
    m.alpha.resize(size_t(m.width) * m.height);
    for (int y = 0; y < m.height; ++y) for (int x = 0; x < m.width; ++x) {
        float alpha = 0;
        for (float dy : {0.25f, 0.75f}) for (float dx : {0.25f, 0.75f}) {
            float a = 0;
            for (int i = 0; i < 3; ++i) {
                a = std::max(a, sample(top[i], bottom[i], top[i + 1], m.x + x + dx, m.y + y + dy));
                a = std::max(a, sample(bottom[i], bottom[i + 1], top[i + 1], m.x + x + dx, m.y + y + dy));
            }
            alpha += a / 4;
        }
        m.alpha[size_t(y) * m.width + x] = uint8_t(std::clamp(alpha * 255, 0.0f, 255.0f));
    }
    return m;
}
// Where a canopy wing's panel lands at UI scale s (1 = 1.0x): the whole
// panel - ground, rules, tracks, every line of type - with a margin, clamped
// to its half of the screen. The HUD renderer's regions (HudView). reach:
// how far inward its type can run, in mockup columns (HudView measures the
// left wing's longest ARM line with its font).
// place: where the HUD sits; the region starts at the HUD's edge, so what is
// drawn past it (the ground's bleed) is clipped there, as the VRX Pro's
// scissor clips it (hud/hud_canopy.cpp).
inline hud_ipc::Region canopy_wing_region(int w, int h, bool left, float s, float reach = 320.0f,
                                          const hud_place::Edges& place = {}) {
    // The panel's extent in mockup units: from past the edge (kBleed) to
    // beyond its tracks and rules (271, 252) and the wedge's tip (300); from
    // over the REC label above the top rule (442, less its type) to the
    // bottom. Projected at s, its corners bound everything panel() draws.
    float x1 = float(w), y1 = float(h), x2 = 0;
    for (float mx : {-canopy::kBleed, 0.0f, 150.0f, std::max(320.0f, reach)}) for (float my : {400.0f, 620.0f}) {
        const auto p = canopy::project(w, h, left, mx, my, s, place);
        x1 = std::min(x1, p.x); x2 = std::max(x2, p.x); y1 = std::min(y1, p.y);
    }
    const int margin = std::max(4, h / 135);
    const int top = std::clamp(int(std::floor(y1)) - margin, 0, h - 1);
    int a, b;
    const int edge_l = int(std::floor(w * place.left)), edge_r = w - int(std::floor(w * place.right));
    if (left) { a = edge_l; b = std::clamp(int(std::ceil(x2)) + margin, a + 1, w / 2); }
    else { a = std::clamp(int(std::floor(x1)) - margin, w / 2, edge_r - 1); b = edge_r; }
    return {uint32_t(a), uint32_t(top), uint32_t(b - a), uint32_t(h - top),
            left ? hud_ipc::Role::LeftWing : hud_ipc::Role::RightWing};
}
} // namespace kestrel_ui
