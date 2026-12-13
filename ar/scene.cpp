#include "ar/scene.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ar {

namespace {
constexpr double kNearM = 0.5;        // nearer to the camera than this: not drawn
constexpr double kGhostNearM = 3.0;   // the ghost, nearer than this: with you, not drawn
constexpr int kHoopSteps = 48;        // pieces round a gate's hoop
constexpr double kStreakS = 0.4;      // a pass's streaks, how long
constexpr int kStreaks = 48;          // and how many
constexpr int kPaneRings = 6, kPaneSpokes = 32;   // the pane's grid, centre to hoop
constexpr double kLineBelowM = 1.25;  // the racing line, under the gates' centres

struct P2 {
    float x, y;   // picture pixels
    float w;      // half the strip's width there
    float k;      // its brightness there (0..1)
};

enum Mode { kAdd, kOver };

Vec3 to_camera(const Pose& pose, const Vec3& w) { return rotate(motion::qconj(pose.q), w - pose.p); }

Rgb mix(const Rgb& a, const Rgb& b, float k) {
    return { a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k };
}

// How much added light covers as well (SceneState::add_alpha), for the scene being built.
float g_add_alpha = 0.5f;

void vtx(Mesh2D* m, float x, float y, const Rgb& c, float a, Mode mode) {
    m->vertex(x, y, c.r * a, c.g * a, c.b * a, mode == kAdd ? a * g_add_alpha : a);
}

// World points into the picture, in runs broken where a point cannot be drawn. A point's
// half-width is width_m seen from where it is, kept between min and max pixels.
std::vector<std::vector<P2>> project(const Lens& lens, const Pose& pose, const std::vector<Vec3>& pts,
                                     const std::vector<float>* k, double width_m, float min_px, float max_px,
                                     bool* whole) {
    std::vector<std::vector<P2>> runs(1);
    *whole = true;
    for (size_t i = 0; i < pts.size(); i++) {
        const Vec3 c = to_camera(pose, pts[i]);
        const double d = norm(c);
        double u, v;
        if (d < kNearM || !lens.project(c, &u, &v)) {
            *whole = false;
            if (!runs.back().empty()) runs.emplace_back();
            continue;
        }
        const float w = (float)std::min<double>(max_px, std::max<double>(min_px, lens.f * width_m / d));
        runs.back().push_back({ (float)u, (float)v, w, k ? (*k)[i] : 1.0f });
    }
    return runs;
}

// A strip along 2D points, its middle at alpha a (times each point's k), fading to nothing
// at its edges: a line of light (kAdd) or a soft dark line (kOver).
void strip(const std::vector<P2>& p, bool closed, const Rgb& c, float a, Mode mode, Mesh2D* out) {
    const int n = (int)p.size();
    if (n < 2) return;
    std::vector<float> nx(n), ny(n);
    for (int i = 0; i < n; i++) {
        const P2& a0 = closed ? p[(i - 1 + n) % n] : p[std::max(i - 1, 0)];
        const P2& a1 = closed ? p[(i + 1) % n] : p[std::min(i + 1, n - 1)];
        float dx = a1.x - a0.x, dy = a1.y - a0.y;
        const float l = std::sqrt(dx * dx + dy * dy);
        if (l < 1e-6f) { dx = 1; dy = 0; } else { dx /= l; dy /= l; }
        nx[i] = -dy;
        ny[i] = dx;
    }
    const int segs = closed ? n : n - 1;
    for (int s = 0; s < segs; s++) {
        const int i = s, j = (s + 1) % n;
        const P2 &A = p[i], &B = p[j];
        const float lix = A.x + nx[i] * A.w, liy = A.y + ny[i] * A.w, rix = A.x - nx[i] * A.w, riy = A.y - ny[i] * A.w;
        const float ljx = B.x + nx[j] * B.w, ljy = B.y + ny[j] * B.w, rjx = B.x - nx[j] * B.w, rjy = B.y - ny[j] * B.w;
        const float ai = a * A.k, aj = a * B.k;
        // one half: edge (nothing) to the middle (a)
        vtx(out, lix, liy, c, 0, mode); vtx(out, A.x, A.y, c, ai, mode); vtx(out, ljx, ljy, c, 0, mode);
        vtx(out, A.x, A.y, c, ai, mode); vtx(out, B.x, B.y, c, aj, mode); vtx(out, ljx, ljy, c, 0, mode);
        // the other
        vtx(out, A.x, A.y, c, ai, mode); vtx(out, rix, riy, c, 0, mode); vtx(out, B.x, B.y, c, aj, mode);
        vtx(out, rix, riy, c, 0, mode); vtx(out, rjx, rjy, c, 0, mode); vtx(out, B.x, B.y, c, aj, mode);
    }
}

void line3d(const Lens& lens, const Pose& pose, const std::vector<Vec3>& pts, bool closed, double width_m,
            float min_px, float max_px, const Rgb& c, float a, Mode mode, Mesh2D* out,
            const std::vector<float>* k = nullptr) {
    bool whole;
    const auto runs = project(lens, pose, pts, k, width_m, min_px, max_px, &whole);
    for (const auto& r : runs) strip(r, closed && whole, c, a, mode, out);
}

// A point in the gate's plane: x across (right), y up, in its radii from the centre.
Vec3 on_gate(const GateNed& g, double x, double y) {
    const double h = g.size / 2;
    return g.c + g.right() * (x * h) + Vec3{ 0, 0, -y * h };
}

// A circle in the gate's plane, s of its radius, as a closed loop.
std::vector<Vec3> hoop(const GateNed& g, double s, int steps = kHoopSteps) {
    std::vector<Vec3> pts;
    for (int i = 0; i < steps; i++) {
        const double a = 2 * kPi * i / steps;
        pts.push_back(on_gate(g, s * std::cos(a), s * std::sin(a)));
    }
    return pts;
}

// The pane: a disc over the gate's inside, faint in the middle, brighter towards the hoop.
void pane(const Lens& lens, const Pose& pose, const GateNed& g, const Rgb& c, float a, Mesh2D* out) {
    if (a <= 0.002f) return;
    P2 grid[kPaneRings + 1][kPaneSpokes];
    bool ok[kPaneRings + 1][kPaneSpokes];
    for (int i = 0; i <= kPaneRings; i++)
        for (int j = 0; j < kPaneSpokes; j++) {
            const double rho = 0.97 * i / kPaneRings, th = 2 * kPi * j / kPaneSpokes;
            const Vec3 cc = to_camera(pose, on_gate(g, rho * std::cos(th), rho * std::sin(th)));
            double u = 0, v = 0;
            ok[i][j] = norm(cc) > kNearM && lens.project(cc, &u, &v);
            const double edge = rho < 0.7 ? 0 : (rho - 0.7) / 0.3;
            grid[i][j] = { (float)u, (float)v, 0, (float)(0.12 + 0.88 * edge * edge) };
        }
    for (int i = 0; i < kPaneRings; i++)
        for (int j = 0; j < kPaneSpokes; j++) {
            const int j1 = (j + 1) % kPaneSpokes;
            if (!ok[i][j] || !ok[i + 1][j] || !ok[i + 1][j1] || !ok[i][j1]) continue;
            const P2 &A = grid[i][j], &B = grid[i + 1][j], &C = grid[i + 1][j1], &D = grid[i][j1];
            vtx(out, A.x, A.y, c, a * A.k, kAdd); vtx(out, B.x, B.y, c, a * B.k, kAdd); vtx(out, C.x, C.y, c, a * C.k, kAdd);
            vtx(out, A.x, A.y, c, a * A.k, kAdd); vtx(out, C.x, C.y, c, a * C.k, kAdd); vtx(out, D.x, D.y, c, a * D.k, kAdd);
        }
}

// An arrowhead at the picture's edge, towards the camera-axes direction c.
void arrow(const Lens& lens, const Vec3& c, const Palette& pal, Mesh2D* out) {
    double ax = c.x, ay = c.y;
    const double l = std::hypot(ax, ay);
    if (l < 1e-9) { ax = 0; ay = -1; } else { ax /= l; ay /= l; }
    const double m = 70, hx = lens.w / 2.0 - m, hy = lens.h / 2.0 - m;
    const double k = std::min(std::fabs(ax) > 1e-9 ? hx / std::fabs(ax) : 1e9, std::fabs(ay) > 1e-9 ? hy / std::fabs(ay) : 1e9);
    const float fx = (float)ax, fy = (float)ay;
    const float tx = (float)(lens.w / 2.0 + ax * k), ty = (float)(lens.h / 2.0 + ay * k);
    const float s = 40, bx = tx - fx * s, by = ty - fy * s;
    const float px = -fy * s * 0.6f, py = fx * s * 0.6f;
    // a dark one under a bright one, a little smaller
    vtx(out, tx + fx * 6, ty + fy * 6, pal.ground, 0.75f, kOver);
    vtx(out, bx + px * 1.25f - fx * 5, by + py * 1.25f - fy * 5, pal.ground, 0.75f, kOver);
    vtx(out, bx - px * 1.25f - fx * 5, by - py * 1.25f - fy * 5, pal.ground, 0.75f, kOver);
    vtx(out, tx, ty, pal.next, 1.0f, kOver);
    vtx(out, bx + px, by + py, pal.next, 1.0f, kOver);
    vtx(out, bx - px, by - py, pal.next, 1.0f, kOver);
}

// Through p0..p3 (Catmull-Rom), from p1 to p2.
Vec3 spline(const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& p3, double t) {
    const double t2 = t * t, t3 = t2 * t;
    return (p1 * 2 + (p2 - p0) * t + (p0 * 2 - p1 * 5 + p2 * 4 - p3) * t2 + (p1 * 3 - p0 - p2 * 3 + p3) * t3) * 0.5;
}
}  // namespace

std::string format_time(double s) {
    char b[32];
    if (s < 0) s = 0;
    const int m = (int)(s / 60);
    if (m) std::snprintf(b, sizeof(b), "%d:%05.2f", m, s - m * 60);
    else std::snprintf(b, sizeof(b), "%.2f", s);
    return b;
}

void build_scene(const Lens& lens, const Pose& pose, const std::vector<GateNed>& gates,
                 const Race& race, double t, const SceneState& st, Scene* out) {
    g_add_alpha = std::min(1.0f, std::max(0.0f, st.add_alpha));
    const int n = (int)gates.size();
    const int next = n ? race.next_gate() % n : 0;
    const Palette& pal = st.pal;
    if (n) {
        out->race.show = true;
        out->race.in_lap = race.in_lap();
        out->race.lap_s = race.lap_time(t);
        out->race.best_s = race.has_best() ? race.best() : 0;
        out->race.gate = next + 1;
        out->race.gates = n;
        out->race.dist_m = pose.pos ? norm(gates[next].c - pose.p) : -1;
        out->race.lap = race.lap_number();
        out->race.has_delta = race.delta(&out->race.delta_s);
    }
    // No position, or no north yet (no compass, not flown forward yet): gates pointing the
    // wrong way are worse than none.
    if (!pose.att || !pose.pos || !pose.north) return;
    Mesh2D* m = &out->mesh;

    // The racing line, under everything: from here to the next gate, then on along the
    // course's own line - the smooth line through the gates in order, round the loop, that
    // their headings follow (smooth_headings) - through the two after it.
    if (st.line && n) {
        const Vec3 below{ 0, 0, kLineBelowM };
        auto gate = [&](int k) { return gates[((next + k) % n + n) % n].c + below; };
        struct Seg { Vec3 p0, p1, p2, p3; };
        std::vector<Seg> segs;
        segs.push_back({ pose.p + below, pose.p + below, gate(0), n > 1 ? gate(1) : gate(0) });
        for (int k = 1; k <= std::min(n - 1, 2); k++)
            segs.push_back({ gate(k - 2), gate(k - 1), gate(k), gate(k + 1) });
        std::vector<Vec3> pts;
        std::vector<double> along;
        double s = 0;
        for (const Seg& g : segs) {
            const int steps = std::max(2, (int)(norm(g.p2 - g.p1) / 0.6));
            for (int k = 0; k < steps; k++) {
                const Vec3 q = spline(g.p0, g.p1, g.p2, g.p3, (double)k / steps);
                if (!pts.empty()) s += norm(q - pts.back());
                pts.push_back(q);
                along.push_back(s);
            }
        }
        std::vector<Vec3> keep;
        std::vector<float> k;
        for (size_t i = 0; i < pts.size(); i++) {
            const double d = along[i];
            if (d < 6) continue;
            const double in = std::min(1.0, (d - 6) / 4), fade = std::min(1.0, (s - d) / (0.3 * s + 1e-9));
            double dash = std::fmod(d / 2.4 - t * 1.6, 1.0);
            if (dash < 0) dash += 1;
            keep.push_back(pts[i]);
            k.push_back((float)(in * fade * (dash > 0.45 ? 1.0 : 0.4)));
        }
        line3d(lens, pose, keep, false, 0.32, 1.5f, 14, pal.after, 0.85f, kAdd, m, &k);
    }

    // Far gates first, so near ones are drawn over them.
    std::vector<int> order(n);
    for (int i = 0; i < n; i++) order[i] = i;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return norm(gates[a].c - pose.p) > norm(gates[b].c - pose.p); });
    for (int i : order) {
        const GateNed& g = gates[i];
        const int rank = (i - next + n) % n;
        const Rgb c = rank == 0 ? pal.next : rank == 1 && n > 2 ? pal.after : pal.other;
        const float it = rank == 0 ? 1.0f : rank == 1 ? 0.62f : 0.3f;
        const float pane_i = rank == 0 ? 0.55f : rank == 1 ? 0.28f : 0.1f;
        const double since = i < (int)st.pass_t.size() ? t - st.pass_t[i] : 1e9;
        const float flash = since >= 0 && since < 0.6 ? (float)(1 - since / 0.6) : 0.0f;
        const double h = g.size / 2;

        // the pane, its rings sliding inwards, a small ring at its centre (no posts: the
        // gates are where they are in the air, nothing holds them up)
        pane(lens, pose, g, c, pane_i * (0.35f + flash * 1.6f), m);
        for (int r = 0; r < 3; r++) {
            double ph = std::fmod(r / 3.0 - t * 0.25 * (1 + flash * 3), 1.0);
            if (ph < 0) ph += 1;
            if (ph < 0.12) continue;
            line3d(lens, pose, hoop(g, ph * 0.95, 40), true, 0.05, 1.0f, 5, c,
                   (float)(std::sin(ph * kPi) * 0.7) * pane_i * (1 + flash), kAdd, m);
        }
        line3d(lens, pose, hoop(g, 0.12, 16), true, 0.04, 1.0f, 4, c, 0.9f * pane_i, kAdd, m);
        // the hoop of light: by day a dark rim under it, then the glow and the core
        const std::vector<Vec3> frame = hoop(g, 1.0);
        if (st.day) line3d(lens, pose, frame, true, 0.22, 3.0f, 22, pal.ground, rank < 2 ? 0.6f : 0.3f, kOver, m);
        line3d(lens, pose, frame, true, 0.38, 3.0f, 36, c, 0.5f * it * (1 + flash * 1.5f), kAdd, m);
        line3d(lens, pose, frame, true, 0.09, 1.2f, 8, mix(c, pal.text, 0.35f + 0.5f * flash), 1.0f * it, kAdd, m);

        // its number, over the next two
        if (rank <= 1) {
            const double d = norm(g.c - pose.p);
            const Vec3 cc = to_camera(pose, g.c + Vec3{ 0, 0, -h - 1.25 });
            double u, v;
            if (d > 5 && norm(cc) > kNearM && lens.project(cc, &u, &v) && lens.inside(u, v)) {
                Plate p;
                p.x = (float)u;
                p.y = (float)v;
                p.size = (float)std::min(64.0, std::max(22.0, lens.f * 0.9 / d));
                p.colour = c;
                p.alpha = rank == 0 ? 1.0f : 0.65f;
                p.number = i + 1;
                out->plates.push_back(p);
            }
        }
    }

    // A gate passed: streaks rush out from the middle of the picture for a moment - the gate
    // itself is beside or behind the camera by then, so its own flare is not seen.
    {
        double last = -1e9;
        for (double pt : st.pass_t) last = std::max(last, pt);
        const double since = t - last;
        if (since >= 0 && since < kStreakS) {
            const double q = since / kStreakS;
            const double e = 1 - (1 - q) * (1 - q) * (1 - q);   // fast out, easing
            const float W = (float)lens.w, H = (float)lens.h, cx0 = W / 2, cy0 = H / 2;
            const float half = std::sqrt(W * W + H * H) / 2;
            for (int k = 0; k < kStreaks; k++) {
                // spread round evenly with a little jitter, each at its own speed (fixed per streak)
                const double an = 2 * kPi * (k + 0.37 * std::sin(k * 12.9898)) / kStreaks;
                const double sp = 0.7 + 0.6 * (0.5 + 0.5 * std::sin(k * 78.233));
                const float r0 = (float)((0.15 + 0.9 * e * sp) * half);
                const float r1 = r0 + (float)((0.12 + 0.35 * (1 - q)) * half);
                const float ca = (float)std::cos(an), sa = (float)std::sin(an);
                const std::vector<P2> ln{ { cx0 + r0 * ca, cy0 + r0 * sa, 2.0f, 0.0f }, { cx0 + r1 * ca, cy0 + r1 * sa, 5.0f, 1.0f } };
                strip(ln, false, k % 3 ? pal.next : pal.text, (float)(1 - q) * 0.9f, kAdd, m);
            }
        }
    }

    // The next gate, when it is not in the picture.
    if (n) {
        const Vec3 c = to_camera(pose, gates[next].c);
        double u, v;
        if (!lens.project(c, &u, &v) || !lens.inside(u, v, 40)) arrow(lens, c, pal, m);
    }

    // The ghost: a ring the size of a quad, not when it is on top of the camera.
    Vec3 gp;
    if (st.ghost && race.ghost_at(t, &gp) && norm(gp - pose.p) > kGhostNearM) {
        const Vec3 fw = pose.forward();
        Vec3 r{ -fw.y, fw.x, 0 };
        const double rl = norm(r);
        r = rl > 1e-6 ? r * (1 / rl) : Vec3{ 1, 0, 0 };
        std::vector<Vec3> ring;
        for (int i = 0; i < 20; i++) {
            const double a = 2 * kPi * i / 20;
            ring.push_back(gp + r * (0.4 * std::cos(a)) + Vec3{ 0, 0, 0.4 * std::sin(a) });
        }
        line3d(lens, pose, ring, true, 0.45, 3.0f, 30, pal.text, 0.3f, kAdd, m);
        line3d(lens, pose, ring, true, 0.08, 1.2f, 6, pal.text, 0.9f, kAdd, m);
    }
}

}  // namespace ar
