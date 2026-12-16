// HUD > Trick Score > Trick Library: a page over the picture listing every trick the score reads
// (motion/trick_moves.hpp). The chosen one is flown by a small wireframe quad - from the same rate
// script the detector's tests fly, so what it shows is what is read - over a ground grid with its
// trail, beside how it is flown, its points, the sticks as they move, and how often it has landed.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "ui/hud_theme.hpp"
#include "hud/osd_detail.hpp"

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr int kHz = 60;            // poses a second, as flown by fly_move
constexpr int kPauseFrames = 70;   // held at the end before it flies again

struct V3 { float x, y, z; };
V3 sub(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
V3 norm(V3 a) { const float m = std::sqrt(dot(a, a)); return { a.x / m, a.y / m, a.z / m }; }

// A fixed chase view on a path: looking at its middle from behind, to the right and above, far
// enough back for all of it.
struct View {
    V3 c, eye, f, r, u;
    float lo_y;
    void frame(const std::vector<motion::MovePose>& path) {
        V3 lo = { 1e9f, 1e9f, 1e9f }, hi = { -1e9f, -1e9f, -1e9f };
        for (const motion::MovePose& q : path) {
            lo = { std::min(lo.x, q.p[0]), std::min(lo.y, q.p[1]), std::min(lo.z, q.p[2]) };
            hi = { std::max(hi.x, q.p[0]), std::max(hi.y, q.p[1]), std::max(hi.z, q.p[2]) };
        }
        c = { (lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2 };
        const float size = std::max({ 2.2f, hi.x - lo.x, hi.y - lo.y, hi.z - lo.z });
        const float d = size * 1.05f + 2.6f;
        eye = { c.x + d * 0.62f, c.y + d * 0.34f, c.z - d * 0.70f };
        f = norm(sub(c, eye));
        r = norm(cross(f, { 0, 1, 0 }));
        u = cross(r, f);
        lo_y = lo.y;
    }
    // Into the box (pixels, y down); false behind the eye. z: the distance, for sorting and widths.
    bool project(V3 q, float bx, float by, float bw, float bh, float* sx, float* sy, float* z) const {
        const V3 d = sub(q, eye);
        *z = dot(d, f);
        if (*z < 0.1f) return false;
        const float s = bh * 1.05f / *z;
        *sx = bx + bw / 2 + dot(d, r) * s;
        *sy = by + bh / 2 - dot(d, u) * s;
        return true;
    }
};

V3 body_to_world(const motion::MovePose& q, V3 v) {
    return { q.p[0] + q.R[0] * v.x + q.R[1] * v.y + q.R[2] * v.z,
             q.p[1] + q.R[3] * v.x + q.R[4] * v.y + q.R[5] * v.z,
             q.p[2] + q.R[6] * v.x + q.R[7] * v.y + q.R[8] * v.z };
}

}  // namespace

void OSD::draw_trick_library(int W, int H, float x0, float y0, float pw, float ph, float t) {
    const std::vector<motion::TrickMove>& moves = motion::trick_moves();
    if (lib_paths_.size() != moves.size()) {
        lib_paths_.clear();
        for (const motion::TrickMove& m : moves) lib_paths_.push_back(motion::fly_move(m, kHz));
    }
    pthread_mutex_lock(&osd_mutex);
    const int sel = std::max(0, std::min((int)moves.size() - 1, lib_sel_));
    const uint64_t t0 = lib_t0_us_;
    pthread_mutex_unlock(&osd_mutex);

    const HudTheme& T = hud_theme_current();
    static const float kLime[3] = { 0.70f, 1.0f, 0.0f }, kCyan[3] = { 0.0f, 0.9f, 1.0f }, kGold[3] = { 1.0f, 0.69f, 0.13f };
    static const float kBlack[3] = { 0, 0, 0 }, kWhite[3] = { 1, 1, 1 }, kInk[3] = { 0.04f, 0.07f, 0.03f };
    static const float kSteel[3] = { 0.16f, 0.19f, 0.23f }, kLight[3] = { 0.86f, 0.89f, 0.92f };
    static const float kSkyTop[3] = { 0.05f, 0.16f, 0.27f }, kSkyLow[3] = { 0.18f, 0.36f, 0.50f };
    static const float kGndNear[3] = { 0.05f, 0.10f, 0.07f }, kGndFar[3] = { 0.11f, 0.20f, 0.14f };
    static const float kHaze[3] = { 0.63f, 0.86f, 1.0f }, kGrid[3] = { 0.47f, 0.78f, 0.63f };
    static const float* const kLevelCol[3] = { kLime, kCyan, kGold };
    static const char* const kLevel[3] = { "BEGINNER", "INTERMEDIATE", "ADVANCED" };
    // DISPLAY > UI Scale. Below 1x the whole page is drawn smaller, centred;
    // above it the words grow (ts), the list's rows with them (it scrolls to
    // keep the chosen trick in view), and the stage keeps its size.
    const float uis = std::clamp(osd_vars.ui_scale, 0.5f, 2.0f);
    const float shrink = std::min(1.0f, uis), ts = std::max(1.0f, uis);
    const float fx0 = x0, fy0 = y0, fpw = pw, fph = ph;          // the whole picture: dimmed
    x0 += pw * (1.0f - shrink) * 0.5f; y0 += ph * (1.0f - shrink) * 0.5f;
    pw *= shrink; ph *= shrink;
    // The mock-up's 1920 x 1080 layout, scaled into the picture.
    const float sx = pw / 1920.0f, sy = ph / 1080.0f, u = sy;
    // A font size (pixels) made smaller where the text would be wider than maxw (pixels).
    auto fit = [&](const char* s_, float fpx, float maxw) {
        const float w = px_text_w(s_, fpx);
        return w > maxw && w > 0 ? fpx * maxw / w : fpx;
    };
    auto X = [&](float v) { return x0 + v * sx; };
    auto Y = [&](float v) { return y0 + v * sy; };
    const float a = t;
    const uint64_t now = get_time_us();
    const float secs = (float)((now - t0) % 1000000000ULL) / 1e6f;
    // A vertical gradient over a rectangle.
    auto vgrad = [&](float x, float y, float w, float h, const float* c0, float a0, const float* c1, float a1) {
        const float k = px_a_;
        px_vertex(x, y, c0, a0 * k); px_vertex(x + w, y, c0, a0 * k); px_vertex(x + w, y + h, c1, a1 * k);
        px_vertex(x, y, c0, a0 * k); px_vertex(x + w, y + h, c1, a1 * k); px_vertex(x, y + h, c1, a1 * k);
    };
    auto hgrad = [&](float x, float y, float w, float h, const float* c, float a0, float a1) {
        const float k = px_a_;
        px_vertex(x, y, c, a0 * k); px_vertex(x + w, y, c, a1 * k); px_vertex(x + w, y + h, c, a1 * k);
        px_vertex(x, y, c, a0 * k); px_vertex(x + w, y + h, c, a1 * k); px_vertex(x, y + h, c, a0 * k);
    };

    px_begin(W, H, x0 + pw * 0.5f, y0 + ph * 0.5f, 1.0f, 1.0f);
    // The page: the picture dimmed, a panel.
    px_fill(fx0, fy0, fpw, fph, T.ground, 0.55f * a);
    px_fill(X(90), Y(50), 1740 * sx, 980 * sy, T.ground, 0.9f * a);
    px_frame(X(90), Y(50), 1740 * sx, 980 * sy, std::max(1.0f, 2.0f * u), kCyan, 0.25f * a);
    const float title_px = 40 * u * ts;
    px_text_fx("技巧庫", X(140), Y(118), title_px, 0, T.text, a);
    char buf[96];
    int landed_n = 0;
    for (int k = 0; k < (int)moves.size(); k++) if (motion::Tricks::get().move_stat(k).landed > 0) landed_n++;
    snprintf(buf, sizeof(buf), "%d / %d LANDED", landed_n, (int)moves.size());
    {   // right-aligned at the list's edge, or after the title where a large one reaches it
        const float cpx = 24 * u * ts, cw = px_text_w(buf, cpx);
        const float right = std::max(X(700), X(140) + px_text_w("技巧庫", title_px) + 24 * u + cw);
        px_text(buf, std::min(right, X(1790)), Y(118), cpx, 2, kLime, a);
    }

    // The list: a diamond (filled once landed, in its level's colour), the name, the points.
    char name[48];
    const int nm = (int)moves.size();
    const float row = std::min(64.0f, 820.0f / (float)nm) * ts;
    const int vis = std::max(1, std::min(nm, (int)(820.0f / row)));   // rows that fit
    const int first = std::max(0, std::min(nm - vis, sel - vis / 2));  // the window round the chosen one
    for (int k = first; k < first + vis; k++) {
        const float y = Y(150 + (k - first) * row);
        const bool on = k == sel;
        const motion::Tricks::MoveStat st = motion::Tricks::get().move_stat(k);
        if (on) {
            hgrad(X(130), y, 580 * sx, (row - 8) * u, kCyan, 0.28f * a, 0.02f * a);
            px_fill(X(130), y + 8 * u, 6 * u, (row - 24) * u, kCyan, a);
        }
        const float dx = X(162), dy = y + (row * 0.5f - 4) * u, r = 9 * u * ts;
        const float d[8] = { dx, dy - r, dx + r, dy, dx, dy + r, dx - r, dy };
        if (st.landed > 0) px_poly(d, 4, kLevelCol[motion::trick_move_level(moves[k])], a);
        else for (int e = 0; e < 4; e++) px_line(d[2 * e], d[2 * e + 1], d[(2 * e + 2) % 8], d[(2 * e + 3) % 8], 2 * u, T.quiet, 0.6f * a);
        motion::trick_move_name(moves[k], name, sizeof(name));
        const float fs = std::min(28.0f * ts, row * 0.44f), base = y + (row * 0.5f + fs * 0.32f) * u;
        snprintf(buf, sizeof(buf), "%d", motion::trick_move_points(moves[k]));
        const float pts_w = px_text_w(buf, (fs - 2) * u);
        px_text(name, X(188), base, fit(name, fs * u, X(690) - X(188) - pts_w - 16 * u), 0, on ? T.text : st.landed ? kLight : T.quiet, a);
        px_text(buf, X(690), base, (fs - 2) * u, 2, on ? kLime : T.quiet, a);
    }
    {
        const char* keys = "上下：選擇    OK：再來    BACK：關閉";
        px_text(keys, X(140), Y(1000), fit(keys, 20 * u * ts, 1640 * sx), 0, T.quiet, a);
    }

    // ---- the stage ----
    const motion::TrickMove& m = moves[sel];
    const std::vector<motion::MovePose>& path = lib_paths_[sel];
    const float bx = X(750), by = Y(150), bw = 1040 * sx, bh = 540 * sy;
    const int n = (int)path.size();
    const int i = std::min(n - 1, (int)(secs * kHz) % (n + kPauseFrames));
    View v;
    v.frame(path);
    // The camera drifts round the move: re-aimed from a turning bearing, as far back.
    {
        const float d = std::sqrt(dot(sub(v.c, v.eye), sub(v.c, v.eye)));
        const float ang = 0.75f + 0.25f * std::sin(secs * 0.35f);
        v.eye = { v.c.x + d * 0.88f * std::sin(ang), v.c.y + d * 0.34f, v.c.z - d * 0.88f * std::cos(ang) };
        v.f = norm(sub(v.c, v.eye));
        v.r = norm(cross(v.f, { 0, 1, 0 }));
        v.u = cross(v.r, v.f);
    }
    auto P = [&](V3 q, float* x, float* y, float* z) {
        if (!v.project(q, bx, by, bw, bh, x, y, z)) return false;
        *y += bh * 0.1f;                                          // the action a little low
        return true;
    };
    // Lines clipped to the stage, as before.
    auto line = [&](float xa, float ya, float xb, float yb, float w, const float* c, float al) {
        const float h = w * 0.5f, x_lo = bx + h, x_hi = bx + bw - h, y_lo = by + h, y_hi = by + bh - h;
        float t0c = 0.0f, t1c = 1.0f;
        const float ddx = xb - xa, ddy = yb - ya;
        const float pp[4] = { -ddx, ddx, -ddy, ddy }, qq[4] = { xa - x_lo, x_hi - xa, ya - y_lo, y_hi - ya };
        for (int k = 0; k < 4; k++) {
            if (pp[k] == 0.0f) { if (qq[k] < 0.0f) return; continue; }
            const float r = qq[k] / pp[k];
            if (pp[k] < 0.0f) t0c = std::max(t0c, r); else t1c = std::min(t1c, r);
            if (t0c >= t1c) return;
        }
        px_line(xa + ddx * t0c, ya + ddy * t0c, xa + ddx * t1c, ya + ddy * t1c, w, c, al);
    };
    auto line3 = [&](V3 p, V3 q, float w, const float* c, float al) {
        constexpr float kNear = 0.3f;
        const float dp = dot(sub(p, v.eye), v.f), dq = dot(sub(q, v.eye), v.f);
        if (dp < kNear && dq < kNear) return;
        if (dp < kNear || dq < kNear) {
            const float k = (kNear - dp) / (dq - dp);
            const V3 mm = { p.x + (q.x - p.x) * k, p.y + (q.y - p.y) * k, p.z + (q.z - p.z) * k };
            if (dp < kNear) p = mm; else q = mm;
        }
        float xa, ya, za, xb, yb, zb;
        if (!P(p, &xa, &ya, &za) || !P(q, &xb, &yb, &zb)) return;
        line(xa, ya, xb, yb, w, c, al);
    };
    // Sky and ground, split at the horizon (a point far ahead, level with the eye).
    float hx, hy, hz;
    const V3 far = { v.eye.x + v.f.x * 400, v.eye.y, v.eye.z + v.f.z * 400 };
    float horizon = by + bh * 0.45f;
    if (P(far, &hx, &hy, &hz)) horizon = std::max(by + 4 * u, std::min(by + bh - 4 * u, hy));
    vgrad(bx, by, bw, horizon - by, kSkyTop, a, kSkyLow, a);
    vgrad(bx, horizon, bw, by + bh - horizon, kGndFar, a, kGndNear, a);
    vgrad(bx, horizon - 50 * u, bw, 50 * u, kHaze, 0.0f, kHaze, 0.22f * a);
    vgrad(bx, horizon, bw, 18 * u, kHaze, 0.18f * a, kHaze, 0.0f);
    // The grid on the ground, fading into the distance.
    const float gy = v.lo_y - 1.1f;
    const float dist = std::sqrt(dot(sub(v.c, v.eye), sub(v.c, v.eye)));
    for (int k = -14; k <= 14; k++) {
        for (int dir = 0; dir < 2; dir++) {
            const V3 p0 = dir ? V3{ v.c.x - 14, gy, v.c.z + k } : V3{ v.c.x + k, gy, v.c.z - 14 };
            const V3 p1 = dir ? V3{ v.c.x + 14, gy, v.c.z + k } : V3{ v.c.x + k, gy, v.c.z + 14 };
            // In pieces, each fogged by its distance.
            for (int s = 0; s < 7; s++) {
                const float a0 = s / 7.0f, a1 = (s + 1) / 7.0f;
                const V3 q0 = { p0.x + (p1.x - p0.x) * a0, gy, p0.z + (p1.z - p0.z) * a0 };
                const V3 q1 = { p0.x + (p1.x - p0.x) * a1, gy, p0.z + (p1.z - p0.z) * a1 };
                const V3 mid = { (q0.x + q1.x) / 2, gy, (q0.z + q1.z) / 2 };
                const float fz = dot(sub(mid, v.eye), v.f);
                const float fog = std::max(0.05f, std::min(1.0f, 1.0f - (fz - dist) / 14.0f));
                line3(q0, q1, 1.5f * u, kGrid, (k == 0 ? 0.35f : 0.22f) * fog * a);
            }
        }
    }
    // The trail: a glow under a bright core, fading behind the quad.
    auto pp3 = [&](int j) { return V3{ path[j].p[0], path[j].p[1], path[j].p[2] }; };
    for (int j = std::max(1, i - 90); j <= i; j++) {
        const float k = 1.0f - (float)(i - j) / 90.0f;
        line3(pp3(j - 1), pp3(j), (8.0f + 14.0f * k) * u, kCyan, 0.10f * k * a);
        line3(pp3(j - 1), pp3(j), (2.0f + 4.0f * k) * u, kCyan, 0.75f * k * a);
    }
    // Its shadow.
    {
        float x, y, z;
        if (P({ path[i].p[0], gy, path[i].p[2] }, &x, &y, &z)) {
            const float rx = 120.0f * u * 6.0f / std::max(3.0f, z);
            float e[32];
            for (int k = 0; k < 16; k++) { e[2 * k] = x + rx * std::cos(k * kPi / 8); e[2 * k + 1] = y + rx * 0.3f * std::sin(k * kPi / 8); }
            px_poly(e, 16, kBlack, 0.4f * a);
        }
    }
    // The quad: arms, prop discs (front lime, back amber) spinning, the body, the camera's lens.
    // Ghost copies along the way behind it, faint, outlines only.
    const float L = 0.72f;
    const V3 arm[4] = { { L, 0, L }, { -L, 0, L }, { L, 0, -L }, { -L, 0, -L } };
    auto draw_quad = [&](const motion::MovePose& s, float al, bool ghost) {
        struct Part { float z; int kind, k; };
        Part parts[6];
        int np = 0;
        auto depth = [&](V3 b) { float x, y, z; return P(body_to_world(s, b), &x, &y, &z) ? z : 0.0f; };
        for (int k = 0; k < 4; k++) parts[np++] = { depth(arm[k]), 0, k };
        parts[np++] = { depth({ 0, 0.06f, 0 }) - 0.01f, 1, 0 };
        std::sort(parts, parts + np, [](const Part& p, const Part& q) { return p.z > q.z; });
        for (int pi = 0; pi < np; pi++) {
            const Part& pt = parts[pi];
            float ox, oy, oz;
            if (!P(body_to_world(s, { 0, 0, 0 }), &ox, &oy, &oz)) continue;
            if (pt.kind == 0) {
                const V3 a3 = arm[pt.k];
                float mx, my, mz;
                if (!P(body_to_world(s, a3), &mx, &my, &mz)) continue;
                const float sc = bh / mz;
                if (ghost) {
                    px_line(ox, oy, mx, my, std::max(1.5f, 0.05f * sc), kLight, 0.5f * al);
                } else {
                    px_line(ox, oy, mx, my, std::max(2.0f, 0.11f * sc), kSteel, al);
                    px_line(ox, oy, mx, my, std::max(1.0f, 0.03f * sc), kLight, 0.8f * al);
                }
                const float* pc = pt.k < 2 ? kLime : kGold;
                float ring[56];
                bool ok = true;
                for (int q = 0; q < 28 && ok; q++) {
                    const float an = q * 2 * kPi / 28;
                    float z;
                    ok = P(body_to_world(s, { a3.x + 0.42f * std::cos(an), 0.07f, a3.z + 0.42f * std::sin(an) }), &ring[2 * q], &ring[2 * q + 1], &z);
                }
                if (!ok) continue;
                px_poly(ring, 28, pc, (ghost ? 0.08f : 0.22f) * al);
                for (int q = 0; q < 28; q++) {
                    const int r2 = (q + 1) % 28;
                    px_line(ring[2 * q], ring[2 * q + 1], ring[2 * r2], ring[2 * r2 + 1], std::max(1.5f, 0.035f * sc), pc,
                            (ghost ? 0.3f : 0.95f) * al);
                }
                if (!ghost) {
                    // Two blades' blur, turning.
                    for (int b = 0; b < 2; b++) {
                        float px0 = 0, py0 = 0;
                        for (int q = 0; q <= 6; q++) {
                            const float an = secs * 40.0f + pt.k + b * kPi + q * 0.09f;
                            float x, y, z;
                            if (!P(body_to_world(s, { a3.x + 0.36f * std::cos(an), 0.07f, a3.z + 0.36f * std::sin(an) }), &x, &y, &z)) break;
                            if (q) px_line(px0, py0, x, y, std::max(2.0f, 0.05f * sc), kWhite, 0.5f * al);
                            px0 = x; py0 = y;
                        }
                    }
                    px_glow(mx, my, 0.16f * sc, pc, 0.9f * al);
                }
            } else {
                const V3 b[4] = { { -0.2f, 0.06f, -0.34f }, { 0.2f, 0.06f, -0.34f }, { 0.2f, 0.06f, 0.34f }, { -0.2f, 0.06f, 0.34f } };
                float q[8];
                bool ok = true;
                for (int k = 0; k < 4 && ok; k++) { float z; ok = P(body_to_world(s, b[k]), &q[2 * k], &q[2 * k + 1], &z); }
                if (!ok) continue;
                px_poly(q, 4, ghost ? kLight : kSteel, (ghost ? 0.25f : 1.0f) * al);
                for (int k = 0; k < 4; k++) px_line(q[2 * k], q[2 * k + 1], q[(2 * k + 2) % 8], q[(2 * k + 3) % 8], 2 * u, ghost ? kLight : kCyan, (ghost ? 0.4f : 0.9f) * al);
                if (!ghost) {
                    float lx, ly, lz;
                    if (P(body_to_world(s, { 0, 0.14f, 0.4f }), &lx, &ly, &lz)) {
                        px_glow(lx, ly, 0.13f * bh / lz, kCyan, al);
                        px_glow(lx, ly, 0.05f * bh / lz, kWhite, al);
                    }
                }
            }
        }
    };
    for (int k = 5; k >= 1; k--) {
        const int j = i - k * 14;
        if (j >= 0) draw_quad(path[j], (0.12f + 0.07f * (5 - k)) * a, true);
    }
    draw_quad(path[i], a, false);
    px_frame(bx, by, bw, bh, std::max(1.0f, 2.0f * u), kCyan, 0.3f * a);

    // On the stage: the name, its level, its points; how often landed, toward what; the best.
    motion::trick_move_name(m, name, sizeof(name));
    // (The words on the stage grow with UI Scale, down from its top edge.)
    const float name_px = fit(name, 54 * u * ts, bw - 392 * u);   // (clear of the landed count on the right)
    px_text_fx(name, bx + 34 * u, by + 16 * u + name_px, name_px, 0, T.text, a);
    const float row2 = by + 16 * u + name_px + 22 * u;           // the level and the points under the name
    const int lv = motion::trick_move_level(m);
    const float lw = px_text_w(kLevel[lv], 20 * u * ts) + 30 * u;
    px_frame(bx + 34 * u, row2, lw, 34 * u * ts, std::max(1.0f, 2.0f * u), kLevelCol[lv], a);
    px_text(kLevel[lv], bx + 34 * u + lw / 2, row2 + 24 * u * ts, 20 * u * ts, 1, kLevelCol[lv], a);
    float pxp = bx + 34 * u + lw + 14 * u;
    for (int k = 1; k <= (m.multi ? 3 : 1); k++) {
        if (k == 1) snprintf(buf, sizeof(buf), "%d", motion::trick_move_points(m, 1));
        else snprintf(buf, sizeof(buf), "%s %d", k == 2 ? "DOUBLE" : "TRIPLE", motion::trick_move_points(m, k));
        pxp += px_pill(buf, pxp, row2, 20 * u * ts, k == 1 ? kLime : kGold, kInk, a, false) + 10 * u;
    }
    const motion::Tricks::MoveStat st = motion::Tricks::get().move_stat(sel);
    const int goal = motion::trick_move_goal(st.landed);
    if (st.landed > 0) snprintf(buf, sizeof(buf), "已落地 %d", st.landed); else snprintf(buf, sizeof(buf), "尚未落地");
    px_text_fx(buf, bx + bw - 34 * u, by + 34 * u + 28 * u * ts, 26 * u * ts, 2, st.landed ? kCyan : T.quiet, a);
    {
        const float gx = bx + bw - 334 * u, gw = 300 * u, gh = 10 * u * ts, gyb = by + 52 * u + 28 * u * ts;
        const int prev = st.landed > 0 ? (goal <= 1 ? 0 : goal == 5 ? 1 : goal == 10 ? 5 : goal == 25 ? 10 : goal == 50 ? 25 : goal == 100 ? 50 : goal == 250 ? 100 : goal - 250) : 0;
        const float pr = std::max(0.0f, std::min(1.0f, (float)(st.landed - prev) / std::max(1, goal - prev)));
        px_fill(gx, gyb, gw, gh, kWhite, 0.12f * a);
        if (pr > 0) {
            const float k = px_a_;
            const float w2 = std::max(gh, gw * pr);
            px_vertex(gx, gyb, kCyan, a * k); px_vertex(gx + w2, gyb, kLime, a * k); px_vertex(gx + w2, gyb + gh, kLime, a * k);
            px_vertex(gx, gyb, kCyan, a * k); px_vertex(gx + w2, gyb + gh, kLime, a * k); px_vertex(gx, gyb + gh, kCyan, a * k);
        }
        snprintf(buf, sizeof(buf), "NEXT: %d", goal);
        px_text(buf, bx + bw - 34 * u, gyb + gh + 26 * u * ts, 18 * u * ts, 2, T.quiet, a);
    }
    if (st.turns > 1) {
        char best[48];
        motion::trick_name(m.kind, st.turns, m.dir, best, sizeof(best));
        snprintf(buf, sizeof(buf), "BEST: %s", best);
        px_text_fx(buf, bx + bw - 34 * u, by + bh - 24 * u, fit(buf, 22 * u * ts, bw - 68 * u), 2, kGold, a, kGold, 0.5f);
    }

    // How it is flown, and what is read.
    auto wrap = [&](const char* s, float x, float y, float maxw, float fpx, float lh, const float* c) {
        char ln[224] = "", word[64];
        const char* q = s;
        while (*q) {
            int wl = 0;
            while (*q == ' ') q++;
            while (*q && *q != ' ' && wl < 63) word[wl++] = *q++;
            word[wl] = 0;
            if (!wl) break;
            char test[224];
            snprintf(test, sizeof(test), ln[0] ? "%s %s" : "%s%s", ln, word);
            if (px_text_w(test, fpx) > maxw && ln[0]) {
                px_text(ln, x, y, fpx, 0, c, a);
                y += lh;
                snprintf(ln, sizeof(ln), "%s", word);
            } else {
                snprintf(ln, sizeof(ln), "%s", test);
            }
        }
        if (ln[0]) px_text(ln, x, y, fpx, 0, c, a);
        return y;
    };
    // (Under the stage the room is fixed: these grow to 1.4x at most.)
    const float lo = std::min(ts, 1.4f);
    const float hy2 = wrap(m.how, bx + 6 * u, by + bh + 34 * u + 26 * u * lo, 640 * sx, 26 * u * lo, 38 * u * lo, T.text);
    px_text("READ AS", bx + 6 * u, hy2 + 32 * u + 18 * u * lo, 18 * u * lo, 0, T.quiet, a);
    wrap(m.reads, bx + 6 * u, hy2 + 50 * u + 30 * u * lo, 640 * sx, 21 * u * lo, 28 * u * lo, T.quiet);

    // The sticks (mode 2) as the move goes: round gimbals, the knob lit while it is pushed.
    const motion::MovePose& s = path[i];
    auto clampf = [](float q) { return std::max(-1.0f, std::min(1.0f, q)); };
    auto stick = [&](float cx, float hx2, float hy3, const char* label) {
        const float R = 70 * u, cy = by + bh + 130 * u;
        px_glow(cx, cy, R, kWhite, 0.05f * a);
        px_arc(cx, cy, R, 3 * u, 0, 2 * kPi, T.quiet, 0.45f * a);
        const float kx = cx + hx2 * (R - 16 * u), ky = cy + hy3 * (R - 16 * u);
        px_line(cx, cy, kx, ky, 8 * u, kWhite, 0.35f * a);
        const bool lit = std::fabs(hx2) > 0.2f || std::fabs(hy3) > 0.2f;
        if (lit) px_glow(kx, ky, 34 * u, kLime, 0.5f * a);
        float k[32];
        for (int q = 0; q < 16; q++) { k[2 * q] = kx + 17 * u * std::cos(q * kPi / 8); k[2 * q + 1] = ky + 17 * u * std::sin(q * kPi / 8); }
        px_poly(k, 16, lit ? kLime : kLight, a);
        px_text(label, cx, cy + R + 14 * u + 18 * u * lo, 18 * u * lo, 1, T.quiet, a);
    };
    stick(bx + 760 * u, clampf(s.yaw / 700.0f), clampf(-(s.thrust - 1.0f) / 1.1f), "油門 / 偏航");
    stick(bx + 940 * u, clampf(s.roll / 900.0f), clampf(s.pitch / 800.0f), "俯仰 / 翻滾");
    px_flush();
}
