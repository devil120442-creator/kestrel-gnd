#include "ar/flow.hpp"

#include <algorithm>
#include <cmath>

namespace ar {

namespace {

inline float at(const std::vector<float>& px, int w, int h, int x, int y) {
    x = x < 0 ? 0 : x >= w ? w - 1 : x;
    y = y < 0 ? 0 : y >= h ? h - 1 : y;
    return px[(size_t)y * w + x];
}

// Between pixels, by the four around.
inline float sample(const std::vector<float>& px, int w, int h, float x, float y) {
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > w - 1.001f) x = w - 1.001f;
    if (y > h - 1.001f) y = h - 1.001f;
    const int x0 = (int)x, y0 = (int)y;
    const float fx = x - x0, fy = y - y0;
    const float* p = &px[(size_t)y0 * w + x0];
    return (p[0] * (1 - fx) + p[1] * fx) * (1 - fy) + (p[w] * (1 - fx) + p[w + 1] * fx) * fy;
}

// A unit vector in the camera's axes from a pixel (the lens's project() the other way).
Vec3 bearing(const Lens& lens, double u, double v) {
    const double dx = u - lens.cx, dy = v - lens.cy, r = std::sqrt(dx * dx + dy * dy);
    if (lens.kind == Lens::kPinhole) {
        const double n = std::sqrt(r * r + lens.f * lens.f);
        return { dx / n, dy / n, lens.f / n };
    }
    const double th = r / lens.f, s = r > 1e-9 ? std::sin(th) / r : 1.0 / lens.f;
    return { dx * s, dy * s, std::cos(th) };
}

Vec3 cross(const Vec3& a, const Vec3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }

// The eigenvector of the smallest eigenvalue of a symmetric 3x3 (Jacobi rotations).
Vec3 smallest_eigenvector(double a[3][3]) {
    double v[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    for (int sweep = 0; sweep < 30; sweep++) {
        double off = 0;
        for (int p = 0; p < 3; p++)
            for (int q = p + 1; q < 3; q++) off += a[p][q] * a[p][q];
        if (off < 1e-30) break;
        for (int p = 0; p < 3; p++)
            for (int q = p + 1; q < 3; q++) {
                if (std::fabs(a[p][q]) < 1e-300) continue;
                const double th = 0.5 * std::atan2(2 * a[p][q], a[q][q] - a[p][p]);
                const double c = std::cos(th), s = std::sin(th);
                for (int k = 0; k < 3; k++) {
                    const double akp = a[k][p], akq = a[k][q];
                    a[k][p] = c * akp - s * akq;
                    a[k][q] = s * akp + c * akq;
                }
                for (int k = 0; k < 3; k++) {
                    const double apk = a[p][k], aqk = a[q][k];
                    a[p][k] = c * apk - s * aqk;
                    a[q][k] = s * apk + c * aqk;
                }
                for (int k = 0; k < 3; k++) {
                    const double vkp = v[k][p], vkq = v[k][q];
                    v[k][p] = c * vkp - s * vkq;
                    v[k][q] = s * vkp + c * vkq;
                }
            }
    }
    int m = 0;
    for (int i = 1; i < 3; i++)
        if (a[i][i] < a[m][m]) m = i;
    return { v[0][m], v[1][m], v[2][m] };
}

// x = A^-1 b, 5x5, by elimination with pivoting. False when singular.
bool solve5(double A[5][5], double b[5], double x[5]) {
    for (int c = 0; c < 5; c++) {
        int piv = c;
        for (int r = c + 1; r < 5; r++)
            if (std::fabs(A[r][c]) > std::fabs(A[piv][c])) piv = r;
        if (std::fabs(A[piv][c]) < 1e-18) return false;
        if (piv != c) {
            for (int j = 0; j < 5; j++) std::swap(A[piv][j], A[c][j]);
            std::swap(b[piv], b[c]);
        }
        for (int r = c + 1; r < 5; r++) {
            const double f = A[r][c] / A[c][c];
            for (int j = c; j < 5; j++) A[r][j] -= f * A[c][j];
            b[r] -= f * b[c];
        }
    }
    for (int r = 4; r >= 0; r--) {
        double s = b[r];
        for (int j = r + 1; j < 5; j++) s -= A[r][j] * x[j];
        x[r] = s / A[r][r];
    }
    return true;
}

}  // namespace

void FlowTracker::build(const uint8_t* grey, int w, int h, Pyramid* p) const {
    p->assign(cfg_.levels, Level());
    Level& l0 = (*p)[0];
    l0.w = w;
    l0.h = h;
    l0.px.resize((size_t)w * h);
    for (size_t i = 0; i < l0.px.size(); i++) l0.px[i] = grey[i];
    for (int k = 1; k < cfg_.levels; k++) {
        const Level& a = (*p)[k - 1];
        Level& b = (*p)[k];
        b.w = a.w / 2;
        b.h = a.h / 2;
        if (b.w < 16 || b.h < 16) { p->resize(k); break; }
        b.px.resize((size_t)b.w * b.h);
        for (int y = 0; y < b.h; y++)
            for (int x = 0; x < b.w; x++) {
                // each from the 4x4 around it, weighted 1 3 3 1 each way: no aliasing down the levels
                static const float kW[4] = { 0.125f, 0.375f, 0.375f, 0.125f };
                float s = 0;
                for (int j = 0; j < 4; j++)
                    for (int i = 0; i < 4; i++) s += kW[i] * kW[j] * at(a.px, a.w, a.h, 2 * x - 1 + i, 2 * y - 1 + j);
                b.px[(size_t)y * b.w + x] = s;
            }
    }
}

// Shi and Tomasi's corners: where the picture changes both ways within the block; the
// strongest first, none within min_dist of one taken.
void FlowTracker::corners(const Level& l, const uint8_t* mask, std::vector<float>* xy) const {
    xy->clear();
    const int w = l.w, h = l.h, r = cfg_.block / 2;
    std::vector<float> ixx((size_t)w * h, 0), iyy((size_t)w * h, 0), ixy((size_t)w * h, 0);
    for (int y = 1; y < h - 1; y++)
        for (int x = 1; x < w - 1; x++) {
            const size_t i = (size_t)y * w + x;
            const float gx = 0.5f * (l.px[i + 1] - l.px[i - 1]), gy = 0.5f * (l.px[i + w] - l.px[i - w]);
            ixx[i] = gx * gx;
            iyy[i] = gy * gy;
            ixy[i] = gx * gy;
        }
    // sums over the block: rows, then columns
    auto box = [&](std::vector<float>& a) {
        std::vector<float> t((size_t)w * h, 0);
        for (int y = 0; y < h; y++) {
            float s = 0;
            const size_t o = (size_t)y * w;
            for (int x = 0; x < w; x++) {
                s += a[o + x];
                if (x > 2 * r) s -= a[o + x - 2 * r - 1];
                if (x >= r) t[o + x - r] = s;
            }
        }
        for (int x = 0; x < w; x++) {
            float s = 0;
            for (int y = 0; y < h; y++) {
                s += t[(size_t)y * w + x];
                if (y > 2 * r) s -= t[(size_t)(y - 2 * r - 1) * w + x];
                if (y >= r) a[(size_t)(y - r) * w + x] = s;
            }
        }
    };
    box(ixx);
    box(iyy);
    box(ixy);
    const int m = std::max(cfg_.mask_margin, cfg_.win / 2 + 1);
    struct C { float s; int x, y; };
    std::vector<C> cand;
    std::vector<float> score((size_t)w * h, 0);
    float best = 0;
    for (int y = m; y < h - m; y++)
        for (int x = m; x < w - m; x++) {
            const size_t i = (size_t)y * w + x;
            const float a = ixx[i], b = ixy[i], c = iyy[i];
            const float e = 0.5f * (a + c) - std::sqrt(0.25f * (a - c) * (a - c) + b * b);
            score[i] = e;
            if (!mask || mask[i]) best = std::max(best, e);   // (the HUD's own edges do not set the bar)
        }
    const float thr = best * (float)cfg_.quality;
    const int mm = cfg_.mask_margin;
    for (int y = m; y < h - m; y++)
        for (int x = m; x < w - m; x++) {
            const size_t i = (size_t)y * w + x;
            const float e = score[i];
            if (e <= thr) continue;
            if (e < score[i - 1] || e < score[i + 1] || e < score[i - w] || e < score[i + w] || e < score[i - w - 1] ||
                e < score[i - w + 1] || e < score[i + w - 1] || e < score[i + w + 1]) continue;
            if (mask && (!mask[i] || !mask[i - mm] || !mask[i + mm] || !mask[i - (size_t)mm * w] || !mask[i + (size_t)mm * w])) continue;
            cand.push_back({ e, x, y });
        }
    std::sort(cand.begin(), cand.end(), [](const C& a, const C& b) { return a.s > b.s; });
    const int cell = std::max(1, cfg_.min_dist), gw = w / cell + 1, gh = h / cell + 1;
    std::vector<int> grid((size_t)gw * gh, -1);
    std::vector<C> taken;
    for (const C& c : cand) {
        if ((int)taken.size() >= cfg_.max_corners) break;
        const int gx = c.x / cell, gy = c.y / cell;
        bool near = false;
        for (int j = std::max(0, gy - 1); j <= std::min(gh - 1, gy + 1) && !near; j++)
            for (int i = std::max(0, gx - 1); i <= std::min(gw - 1, gx + 1) && !near; i++) {
                const int k = grid[(size_t)j * gw + i];
                if (k < 0) continue;
                const int dx = taken[k].x - c.x, dy = taken[k].y - c.y;
                near = dx * dx + dy * dy < cell * cell;
            }
        if (near) continue;
        grid[(size_t)gy * gw + gx] = (int)taken.size();
        taken.push_back(c);
        xy->push_back((float)c.x);
        xy->push_back((float)c.y);
    }
}

// One point from picture a to picture b, coarse to fine: at each level the shift that makes
// b's window look like a's (Lucas and Kanade's, the gradients taken in a).
bool FlowTracker::track(const Pyramid& a, const Pyramid& b, float x, float y, float gx0, float gy0, float* ox, float* oy) const {
    const int levels = (int)std::min(a.size(), b.size()), r = cfg_.win / 2;
    // from the guess, at the coarsest level's scale
    float dx = (gx0 - x) / (float)(1 << (levels - 1)), dy = (gy0 - y) / (float)(1 << (levels - 1));
    std::vector<float> tpl((size_t)cfg_.win * cfg_.win), gxs(tpl.size()), gys(tpl.size());
    for (int k = levels - 1; k >= 0; k--) {
        const Level& la = a[k];
        const Level& lb = b[k];
        const float s = 1.0f / (float)(1 << k), cx = x * s, cy = y * s;
        double gxx = 0, gxy = 0, gyy = 0;
        size_t n = 0;
        for (int j = -r; j <= r; j++)
            for (int i = -r; i <= r; i++, n++) {
                const float px = cx + i, py = cy + j;
                tpl[n] = sample(la.px, la.w, la.h, px, py);
                const float gx = 0.5f * (sample(la.px, la.w, la.h, px + 1, py) - sample(la.px, la.w, la.h, px - 1, py));
                const float gy = 0.5f * (sample(la.px, la.w, la.h, px, py + 1) - sample(la.px, la.w, la.h, px, py - 1));
                gxs[n] = gx;
                gys[n] = gy;
                gxx += gx * gx;
                gxy += gx * gy;
                gyy += gy * gy;
            }
        const double det = gxx * gyy - gxy * gxy;
        if (det < 1e-3 * tpl.size() * tpl.size()) {   // nothing to hold on to at this level
            if (k == 0) return false;
            dx *= 2;
            dy *= 2;
            continue;
        }
        for (int it = 0; it < cfg_.iters; it++) {
            double bx = 0, by = 0;
            n = 0;
            for (int j = -r; j <= r; j++)
                for (int i = -r; i <= r; i++, n++) {
                    const float d = tpl[n] - sample(lb.px, lb.w, lb.h, cx + dx + i, cy + dy + j);
                    bx += d * gxs[n];
                    by += d * gys[n];
                }
            const float ux = (float)((gyy * bx - gxy * by) / det), uy = (float)((gxx * by - gxy * bx) / det);
            dx += ux;
            dy += uy;
            if (ux * ux + uy * uy < 1e-4f) break;
        }
        if (cx + dx < r || cy + dy < r || cx + dx > lb.w - 1 - r || cy + dy > lb.h - 1 - r) {
            if (k == 0) return false;
        }
        if (k > 0) {
            dx *= 2;
            dy *= 2;
        }
    }
    *ox = x + dx;
    *oy = y + dy;
    return true;
}

bool FlowTracker::step(const uint8_t* grey, const uint8_t* mask, int w, int h, std::vector<TrackedPoint>* pairs,
                       const Guess& guess) {
    pairs->clear();
    Pyramid cur;
    build(grey, w, h, &cur);
    const bool usable = have_ && !prev_.empty() && prev_[0].w == w && prev_[0].h == h;
    if (usable) {
        std::vector<float> xy;
        corners(prev_[0], prev_mask_.empty() ? nullptr : prev_mask_.data(), &xy);
        for (size_t i = 0; i + 1 < xy.size(); i += 2) {
            float x1, y1, xb, yb, gx = xy[i], gy = xy[i + 1];
            if (guess && !guess(xy[i], xy[i + 1], &gx, &gy)) { gx = xy[i]; gy = xy[i + 1]; }
            if (!track(prev_, cur, xy[i], xy[i + 1], gx, gy, &x1, &y1)) continue;
            if (x1 < 0 || y1 < 0 || x1 > w - 1 || y1 > h - 1) continue;
            if (!track(cur, prev_, x1, y1, x1 - (gx - xy[i]), y1 - (gy - xy[i + 1]), &xb, &yb)) continue;
            const float ex = xb - xy[i], ey = yb - xy[i + 1];
            if (ex * ex + ey * ey > cfg_.back_px * cfg_.back_px) continue;
            if (mask && !mask[(size_t)std::lround(y1) * w + std::lround(x1)]) continue;   // followed onto the HUD
            pairs->push_back({ xy[i], xy[i + 1], x1, y1 });
        }
    }
    prev_.swap(cur);
    if (mask) prev_mask_.assign(mask, mask + (size_t)w * h);
    else prev_mask_.clear();
    have_ = true;
    return usable && pairs->size() >= 30;
}

bool turned_pixel(const Lens& lens, const Quat& turn, float x, float y, float* ox, float* oy) {
    // the point's direction in the second camera: the turn the other way
    const Vec3 b = rotate(motion::qconj(turn), bearing(lens, x, y));
    double u, v;
    if (!lens.project(b, &u, &v)) return false;
    *ox = (float)u;
    *oy = (float)v;
    return true;
}

bool fit_travel(const Lens& lens, const std::vector<TrackedPoint>& pts, const Quat& turn0, TravelFit* out) {
    const size_t n = pts.size();
    if (n < 30) return false;
    std::vector<Vec3> b1(n), b2(n), c(n);
    for (size_t i = 0; i < n; i++) {
        b1[i] = bearing(lens, pts[i].x0, pts[i].y0);
        b2[i] = bearing(lens, pts[i].x1, pts[i].y1);
    }
    const double scale = 0.5 / lens.f;   // half a pixel, as an angle: where a misfit starts to count less
    // A start for the direction: with the gyro's turn taken off, each point's move lies in a
    // plane through the direction of travel - the direction is what all the planes share.
    Quat turn = turn0;
    double m[3][3] = {};
    for (size_t i = 0; i < n; i++) {
        c[i] = cross(b1[i], rotate(turn, b2[i]));
        const double v[3] = { c[i].x, c[i].y, c[i].z };
        for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++) m[a][b] += v[a] * v[b];
    }
    Vec3 t = smallest_eigenvector(m);
    auto residuals = [&](const Quat& q, const Vec3& dir, std::vector<double>* r) {
        r->resize(n);
        for (size_t i = 0; i < n; i++) {
            const Vec3 ci = cross(b1[i], rotate(q, b2[i]));
            (*r)[i] = dot(ci, dir) / std::max(norm(cross(b1[i], dir)), 0.15);
        }
    };
    auto tangent = [](const Vec3& d, Vec3* u, Vec3* v) {
        const Vec3 a = std::fabs(d.x) < 0.9 ? Vec3{ 1, 0, 0 } : Vec3{ 0, 1, 0 };
        *u = cross(d, a);
        *u = *u * (1.0 / norm(*u));
        *v = cross(d, *u);
    };
    // The turn (3) and the direction (2 on its sphere) together, misfits that are too large
    // counting less each round (Cauchy's weight).
    std::vector<double> r0, r1;
    double JtJ[5][5] = {};
    for (int round = 0; round < 12; round++) {
        Vec3 u, v;
        tangent(t, &u, &v);
        residuals(turn, t, &r0);
        std::vector<double> J(n * 5);
        const double eps = 1e-6;
        for (int p = 0; p < 5; p++) {
            Quat q = turn;
            Vec3 d = t;
            if (p < 3) {
                double w[3] = { 0, 0, 0 };
                w[p] = eps;
                q = motion::qnorm(motion::qmul(motion::qexp(w), turn));
            } else {
                d = t + (p == 3 ? u : v) * eps;
                d = d * (1.0 / norm(d));
            }
            residuals(q, d, &r1);
            for (size_t i = 0; i < n; i++) J[i * 5 + p] = (r1[i] - r0[i]) / eps;
        }
        double A[5][5] = {}, g[5] = {};
        for (size_t i = 0; i < n; i++) {
            const double wgt = 1.0 / (1.0 + (r0[i] / scale) * (r0[i] / scale));
            for (int a = 0; a < 5; a++) {
                g[a] -= wgt * J[i * 5 + a] * r0[i];
                for (int b = 0; b < 5; b++) A[a][b] += wgt * J[i * 5 + a] * J[i * 5 + b];
            }
        }
        for (int a = 0; a < 5; a++)
            for (int b = 0; b < 5; b++) JtJ[a][b] = A[a][b];
        // the gyro is nearly right: the turn is held near it
        for (int a = 0; a < 3; a++) A[a][a] += 1.0 / (0.01 * 0.01) * 1e-6 + 1e-9;
        for (int a = 3; a < 5; a++) A[a][a] *= 1.0 + 1e-3;
        double x[5];
        if (!solve5(A, g, x)) return false;
        double step = std::sqrt(x[3] * x[3] + x[4] * x[4]);
        if (step > 0.5) { x[3] *= 0.5 / step; x[4] *= 0.5 / step; }
        const double w[3] = { x[0], x[1], x[2] };
        turn = motion::qnorm(motion::qmul(motion::qexp(w), turn));
        t = t + u * x[3] + v * x[4];
        t = t * (1.0 / norm(t));
        if (std::fabs(x[0]) + std::fabs(x[1]) + std::fabs(x[2]) + step < 1e-7) break;
    }
    residuals(turn, t, &r0);
    // Which of the two ways along it: points move away from where the camera is going.
    std::vector<double> along, par;
    double s2 = 0;
    int used = 0;
    for (size_t i = 0; i < n; i++) {
        const Vec3 d = rotate(turn, b2[i]) - b1[i];
        par.push_back(norm(d) * lens.f);
        if (std::fabs(r0[i]) * lens.f < 1.5) {
            along.push_back(dot(d, t));
            s2 += r0[i] * r0[i];
            used++;
        }
    }
    if (used < 20) return false;
    std::nth_element(along.begin(), along.begin() + along.size() / 2, along.end());
    if (along[along.size() / 2] > 0) t = t * -1.0;
    std::sort(par.begin(), par.end());
    out->dir = t;
    out->turn = turn;
    out->used = used;
    out->rms_px = std::sqrt(s2 / used) * lens.f;
    out->parallax_px = par[par.size() / 2];
    out->parallax90_px = par[(size_t)(par.size() * 0.9)];
    // The direction's own spread: the misfit through the fit's curvature in its two numbers.
    const double a = JtJ[3][3], b = JtJ[3][4], d = JtJ[4][4], det = a * d - b * b;
    out->sd_deg = det > 1e-30 ? std::sqrt(std::max(0.0, (a + d) / det * s2 / used)) / kDeg : 180.0;
    return true;
}

}  // namespace ar
