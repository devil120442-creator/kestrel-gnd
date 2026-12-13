// PoseFilter's Kalman filter: where the aircraft is and how fast, how far the world's
// level and north are off, and what the motion model needs to know, all in one estimate
// with its uncertainty - each measurement moves each of them by what it says about it.
//
// What is estimated (16 numbers):
//   place (3) and velocity (3), NED;
//   how far world-from-gyro-start is off, as a small turn about north, east and down (3):
//     the last is north's error;
//   the accelerometer's offset in the camera's axes (3) - or, without the accelerometer,
//     the push the motion model misses, north east and down (3);
//   the drag over speed and the wind, north and east (3; only without it);
//   the thrust, as the acceleration it gives along the body's up (1; without it).
//
// How it moves between pictures:
//   with the accelerometer - the velocity gained is what it measured, turned into the
//     world, plus gravity;
//   without - by what pushes a multirotor: its thrust along its own up, gravity, and
//     a drag that goes with its speed through the air:
//     dv/dt = f up + g - k (v - wind).
//
// What is measured: a GPS fix's place and velocity at the fix's own time, the height, and
// the flight controller's level (believed at rest, hardly in flight).
//
// The fixes are late (0.15 to 0.45 s when drawn), so the filter's time is the newest
// fix's - every measurement before that has arrived - and what is drawn is carried from
// there to the picture by the same motion model (ekf_predict).
#include "ar/pose.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ar {

using motion::qconj;
using motion::qexp;
using motion::qmul;
using motion::qnorm;
using motion::qslerp;

namespace {
constexpr double kG = 9.80665;
enum { P0 = 0, V0 = 3, TH = 6, BA = 9, KD = 12, WX = 13, WY = 14, FT = 15, N = 16 };
}  // namespace

void PoseFilter::ekf_reset() {
    ek_.ok = false;
    mq_.clear();
}

// A measurement, kept in order of its time until the filter's time reaches it.
void PoseFilter::ekf_measure(const Meas& m) {
    auto at = std::upper_bound(mq_.begin(), mq_.end(), m.t, [](double t, const Meas& x) { return t < x.t; });
    mq_.insert(at, m);
    if (mq_.size() > 64) mq_.erase(mq_.begin());
}

void PoseFilter::ekf_start(double t) {
    ek_ = Ekf();
    ek_.ok = true;
    ek_.t = t;
    ek_.p = { fx_.x, fx_.y, -alt_ };
    ek_.v = { fv_.x, fv_.y, -alt_rate_ };
    ek_.k = cfg_.thrust_drag;
    ek_.f = kG;
    auto var = [&](int i, double sd) { ek_.P[i][i] = sd * sd; };
    for (int i = 0; i < 3; i++) {
        var(P0 + i, i < 2 ? 1.0 : 0.5);
        var(V0 + i, 1.0);
        var(BA + i, cfg_.ekf_accel ? 0.3 : 1.0);
    }
    var(TH, 2.0 * kDeg);
    var(TH + 1, 2.0 * kDeg);
    var(TH + 2, cfg_.ekf_north_sd_deg * kDeg);
    var(KD, 0.15);
    var(WX, 4.0);
    var(WY, 4.0);
    var(FT, 3.0);
    mq_.clear();
}

// One measurement of one number: h is what it measures of each estimate, innov how far
// the measurement is from what was expected, r its variance.
void PoseFilter::ekf_fuse(const double h[16], double innov, double r) {
    double ph[N], s = r;
    for (int i = 0; i < N; i++) {
        ph[i] = 0;
        for (int j = 0; j < N; j++) ph[i] += ek_.P[i][j] * h[j];
    }
    for (int i = 0; i < N; i++) s += h[i] * ph[i];
    if (s <= 0) return;
    double k[N];
    for (int i = 0; i < N; i++) k[i] = ph[i] / s;
    for (int i = 0; i < N; i++)
        for (int j = 0; j < N; j++) ek_.P[i][j] -= k[i] * ph[j];
    for (int i = 0; i < N; i++)
        for (int j = i + 1; j < N; j++) ek_.P[i][j] = ek_.P[j][i] = 0.5 * (ek_.P[i][j] + ek_.P[j][i]);
    const double d[N] = { k[0] * innov, k[1] * innov, k[2] * innov, k[3] * innov, k[4] * innov, k[5] * innov,
                          k[6] * innov, k[7] * innov, k[8] * innov, k[9] * innov, k[10] * innov, k[11] * innov,
                          k[12] * innov, k[13] * innov, k[14] * innov, k[15] * innov };
    ek_.p = ek_.p + Vec3{ d[P0], d[P0 + 1], d[P0 + 2] };
    ek_.v = ek_.v + Vec3{ d[V0], d[V0 + 1], d[V0 + 2] };
    for (int i = 0; i < 3; i++) { ek_.th[i] += d[TH + i]; ek_.ba[i] += d[BA + i]; }
    ek_.k = std::max(0.05, std::min(ek_.k + d[KD], 1.5));
    ek_.wx += d[WX];
    ek_.wy += d[WY];
    ek_.f = std::max(0.0, std::min(ek_.f + d[FT], 80.0));
}

// The turn the measurements asked of the world, made: world-from-gyro-start turned by it.
void PoseFilter::ekf_fold() {
    if (ek_.th[0] == 0 && ek_.th[1] == 0 && ek_.th[2] == 0) return;
    c_ = qnorm(qmul(qexp(ek_.th), c_));
    if (course_ok_) north_turned_ += ek_.th[2];
    ek_.th[0] = ek_.th[1] = ek_.th[2] = 0;
}

// What pushes it between a and b, by the model or by the accelerometer: the velocity gained
// (dv), and - when F is given - how that depends on the estimates.
void PoseFilter::ekf_motion(const G& a, const G& b, const Vec3& v, bool flying, Vec3* dv, double F[16][16]) const {
    const double dt = b.t - a.t;
    const Quat wc = qmul(c_, qslerp(a.q, b.q, 0.5));
    const bool accel = cfg_.ekf_accel && a.has_u && b.has_u;
    if (accel) {
        const Vec3 du = rotate(c_, b.u - a.u);
        double m[9];
        motion::qmat(wc, m);
        const Vec3 bias{ m[0] * ek_.ba[0] + m[1] * ek_.ba[1] + m[2] * ek_.ba[2],
                         m[3] * ek_.ba[0] + m[4] * ek_.ba[1] + m[5] * ek_.ba[2],
                         m[6] * ek_.ba[0] + m[7] * ek_.ba[1] + m[8] * ek_.ba[2] };
        *dv = du - bias * dt + Vec3{ 0, 0, kG * dt };
        if (F) {
            // a turn th of the world turns what was measured: th x du
            F[V0][TH + 1] += du.z;  F[V0][TH + 2] -= du.y;
            F[V0 + 1][TH] -= du.z;  F[V0 + 1][TH + 2] += du.x;
            F[V0 + 2][TH] += du.y;  F[V0 + 2][TH + 1] -= du.x;
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 3; j++) F[V0 + i][BA + j] -= m[i * 3 + j] * dt;
        }
        return;
    }
    if (!flying) {
        // Not flying (carried, on the ground): no model.
        *dv = {};
        return;
    }
    // Flying: the thrust along the body's up, gravity, and the drag against the air.
    const Vec3 up = rotate(qmul(wc, qconj(mount_)), { 0, 0, -1 });
    const double f = ek_.f, k = ek_.k;
    // (ba, without the accelerometer: what else pushes it - what this model misses, as it
    // was at the last fixes.)
    *dv = { (f * up.x - k * (v.x - ek_.wx) + ek_.ba[0]) * dt, (f * up.y - k * (v.y - ek_.wy) + ek_.ba[1]) * dt,
            (f * up.z + kG - k * v.z + ek_.ba[2]) * dt };
    if (F) {
        for (int i = 0; i < 3; i++) F[V0 + i][BA + i] += dt;
        // a turn th of the world turns the thrust: f (th x up)
        F[V0][TH + 1] += f * up.z * dt;      F[V0][TH + 2] -= f * up.y * dt;
        F[V0 + 1][TH] -= f * up.z * dt;      F[V0 + 1][TH + 2] += f * up.x * dt;
        F[V0 + 2][TH] += f * up.y * dt;      F[V0 + 2][TH + 1] -= f * up.x * dt;
        F[V0][FT] += up.x * dt;
        F[V0 + 1][FT] += up.y * dt;
        F[V0 + 2][FT] += up.z * dt;
        for (int i = 0; i < 3; i++) F[V0 + i][V0 + i] -= k * dt;
        F[V0][KD] -= (v.x - ek_.wx) * dt;
        F[V0 + 1][KD] -= (v.y - ek_.wy) * dt;
        F[V0 + 2][KD] -= v.z * dt;
        F[V0][WX] += k * dt;
        F[V0 + 1][WY] += k * dt;
    }
}

// The filter carried from a's time to b's.
void PoseFilter::ekf_step(const G& a, const G& b) {
    const double dt = b.t - a.t;
    if (dt <= 0) return;
    const bool gap = dt > 0.25;
    const bool flying = armed_ && !gap;
    double F[16][16], T[16][16];
    for (int i = 0; i < N; i++)
        for (int j = 0; j < N; j++) F[i][j] = i == j ? 1.0 : 0.0;
    for (int i = 0; i < 3; i++) F[P0 + i][V0 + i] = dt;
    Vec3 dv{};
    const bool accel = cfg_.ekf_accel && a.has_u && b.has_u && !gap;
    if (gap) dv = {};
    else ekf_motion(a, b, ek_.v, flying, &dv, F);
    ek_.p = ek_.p + ek_.v * dt + dv * (0.5 * dt);
    ek_.v = ek_.v + dv;
    for (int i = 0; i < N; i++)
        for (int j = 0; j < N; j++) {
            double s = 0;
            for (int k = 0; k < N; k++) s += F[i][k] * ek_.P[k][j];
            T[i][j] = s;
        }
    for (int i = 0; i < N; i++)
        for (int j = 0; j < N; j++) {
            double s = 0;
            for (int k = 0; k < N; k++) s += T[i][k] * F[j][k];
            ek_.P[i][j] = s;
        }
    // What the model does not know, growing with time.
    auto grow = [&](int i, double sd_per_root_s) { ek_.P[i][i] += sd_per_root_s * sd_per_root_s * dt; };
    const double qa = accel ? cfg_.ekf_q_accel : flying ? cfg_.ekf_q_model : cfg_.ekf_q_coast;
    grow(V0, qa);
    grow(V0 + 1, qa);
    grow(V0 + 2, qa);
    grow(TH, 0.02 * kDeg);
    grow(TH + 1, 0.02 * kDeg);
    grow(TH + 2, cfg_.ekf_q_north_dps * kDeg);
    for (int i = 0; i < 3; i++) grow(BA + i, accel ? 0.005 : flying ? cfg_.ekf_q_push : 0.0);
    grow(KD, 0.002);
    grow(WX, cfg_.ekf_q_wind);
    grow(WY, cfg_.ekf_q_wind);
    grow(FT, cfg_.ekf_q_thrust);
    ek_.t = b.t;
}

// Up to time th (ekf_delay_s behind the newest picture): each picture's step, then the
// measurements that fall in it.
void PoseFilter::ekf_advance(double th) {
    if (!ek_.ok || g_.size() < 2) return;
    auto it = std::upper_bound(g_.begin(), g_.end(), ek_.t, [](double tt, const G& s) { return tt < s.t; });
    if (it == g_.begin()) {   // the history starts after the filter's time: on from there
        if (g_.front().t - ek_.t > 1.0) { ekf_reset(); return; }
        G a = g_.front();
        a.t = ek_.t;
        ekf_step(a, g_.front());
        it = g_.begin() + 1;
    }
    // Picture by picture up to th, then the part of a step that ends at th itself: a fix is
    // used as soon as it is in, not a fix later.
    for (; it != g_.end(); ++it) {
        const G& a = *(it - 1);
        const bool last = it->t > th;
        if (last && th <= ek_.t) break;
        G a0 = a, b0 = *it;
        const double span = it->t - a.t;
        if (a0.t < ek_.t && span > 0) {   // the filter's time is between two pictures: from there
            const double f = (ek_.t - a.t) / span;
            a0.q = qslerp(a.q, it->q, f);
            if (a.has_u && it->has_u) a0.u = lerp(a.u, it->u, f);
            a0.t = ek_.t;
        }
        if (last && span > 0) {
            const double f = (th - a.t) / span;
            b0.q = qslerp(a.q, it->q, f);
            if (a.has_u && it->has_u) b0.u = lerp(a.u, it->u, f);
            b0.t = th;
        }
        ekf_step(a0, b0);
        if (still_) {
            // At rest: where it is held, not moving.
            ek_.p = { fx_.x, fx_.y, -alt_ };
            ek_.v = {};
            ek_.f = kG;
            if (!cfg_.ekf_accel) ek_.ba[0] = ek_.ba[1] = ek_.ba[2] = 0;
            for (int i = 0; i < 6; i++) {
                for (int j = 0; j < N; j++) ek_.P[i][j] = ek_.P[j][i] = 0;
                ek_.P[i][i] = i < 3 ? 0.04 : 0.01;
            }
        }
        ekf_measurements();
        if (last) break;
    }
}

// The measurements up to the filter's time, each carried the little way to it.
void PoseFilter::ekf_measurements() {
    size_t n = 0;
    while (n < mq_.size() && mq_[n].t <= ek_.t + 1e-6) {
        const Meas& m = mq_[n++];
        if (still_ || ek_.t - m.t > 0.5) continue;
        const double age = ek_.t - m.t;
        double h[N];
        if (m.kind == Meas::kFix) {
            const double z[4] = { m.a + m.c * age, m.b + m.d * age, m.c, m.d };
            const int at[4] = { P0, P0 + 1, V0, V0 + 1 };
            // A fix far from where it can be: not this one (a run of them: start over there).
            const double off = std::hypot(z[0] - ek_.p.x, z[1] - ek_.p.y);
            if (off > 8.0 + 3.0 * std::sqrt(ek_.P[P0][P0] + ek_.P[P0 + 1][P0 + 1])) {
                if (++ek_.far > 5) { ek_.p.x = z[0]; ek_.p.y = z[1]; ek_.v.x = z[2]; ek_.v.y = z[3]; ek_.far = 0; }
                continue;
            }
            ek_.far = 0;
            for (int e = 0; e < 4; e++) {
                std::memset(h, 0, sizeof(h));
                h[at[e]] = 1;
                const double sd = e < 2 ? cfg_.ekf_gps_pos_m : cfg_.ekf_gps_vel;
                double* x = e == 0 ? &ek_.p.x : e == 1 ? &ek_.p.y : e == 2 ? &ek_.v.x : &ek_.v.y;
                const double innov = z[e] - *x, s2 = ek_.P[at[e]][at[e]] + sd * sd;
                if (innov * innov > cfg_.ekf_gate * cfg_.ekf_gate * s2) {
                    // Not something flying does (a start from nothing, a jump): taken as it
                    // is, and neither the level nor north nor the wind learns from it.
                    *x = z[e];
                    for (int j = 0; j < N; j++) ek_.P[at[e]][j] = ek_.P[j][at[e]] = 0;
                    ek_.P[at[e]][at[e]] = sd * sd;
                    continue;
                }
                ekf_fuse(h, innov, sd * sd);
            }
        } else if (m.kind == Meas::kHeight) {
            std::memset(h, 0, sizeof(h));
            h[P0 + 2] = 1;
            ekf_fuse(h, -(m.a + m.b * age) - ek_.p.z, cfg_.ekf_baro_m * cfg_.ekf_baro_m);
        }
    }
    mq_.erase(mq_.begin(), mq_.begin() + n);
    ekf_fold();
}

// The flight controller's level, as a turn of the world about north and east (radians).
void PoseFilter::ekf_level(double rx, double ry, double sd_deg) {
    if (!ek_.ok) return;
    double h[N];
    const double r = sd_deg * kDeg * sd_deg * kDeg;
    std::memset(h, 0, sizeof(h));
    h[TH] = 1;
    ekf_fuse(h, rx - ek_.th[0], r);
    std::memset(h, 0, sizeof(h));
    h[TH + 1] = 1;
    ekf_fuse(h, ry - ek_.th[1], r);
    ekf_fold();
}

bool PoseFilter::ekf_north_sure() const {
    return ek_.ok && std::sqrt(ek_.P[TH + 2][TH + 2]) < cfg_.ekf_north_sure_deg * kDeg;
}

// North was turned from outside (the course's snap): it is that uncertain again.
void PoseFilter::ekf_north_reset() {
    if (!ek_.ok) return;
    for (int j = 0; j < N; j++) ek_.P[TH + 2][j] = ek_.P[j][TH + 2] = 0;
    ek_.P[TH + 2][TH + 2] = cfg_.ekf_north_sd_deg * kDeg * cfg_.ekf_north_sd_deg * kDeg;
}

// From the filter's time on to t (a picture's, or a little past the newest): the same
// motion, no measurements. Also the acceleration at the end.
bool PoseFilter::ekf_predict(double t, Vec3* p, Vec3* v, Vec3* acc) const {
    if (!ek_.ok || g_.size() < 2) return false;
    Vec3 pp = ek_.p, vv = ek_.v, aa{};
    double tt = ek_.t;
    auto it = std::upper_bound(g_.begin(), g_.end(), tt, [](double x, const G& s) { return x < s.t; });
    if (it == g_.begin()) ++it;
    for (; it != g_.end() && tt < t; ++it) {
        G a = *(it - 1);
        const G& b = *it;
        if (b.t - a.t > 0.25) { tt = b.t; continue; }
        if (a.t < tt) {
            const double f = (tt - a.t) / (b.t - a.t);
            a.q = qslerp(a.q, b.q, f);
            if (a.has_u && b.has_u) a.u = lerp(a.u, b.u, f);
            a.t = tt;
        }
        const double dt = b.t - a.t;
        if (dt <= 0) continue;
        Vec3 dv;
        ekf_motion(a, b, vv, armed_, &dv, nullptr);
        aa = dv * (1.0 / dt);
        const double use = std::min(dt, t - tt);
        pp = pp + vv * use + aa * (0.5 * use * use);
        vv = vv + aa * use;
        tt += use;
    }
    if (t > tt) {   // past the newest picture: on as it was going
        const double d = std::min(t - tt, 0.1);
        pp = pp + vv * d + aa * (0.5 * d * d);
        vv = vv + aa * d;
    }
    *p = pp;
    *v = vv;
    *acc = aa;
    return true;
}

std::string PoseFilter::ekf_debug() const {
    if (!ek_.ok) return "off";
    char b[256];
    std::snprintf(b, sizeof(b), "drag %.2f wind %+.1f %+.1f thrust %.1f push %+.2f %+.2f %+.2f sd: north %.1f level %.1f %.1f deg, place %.2f m",
                  ek_.k, ek_.wx, ek_.wy, ek_.f, ek_.ba[0], ek_.ba[1], ek_.ba[2], std::sqrt(ek_.P[TH + 2][TH + 2]) / kDeg,
                  std::sqrt(ek_.P[TH][TH]) / kDeg, std::sqrt(ek_.P[TH + 1][TH + 1]) / kDeg, std::sqrt(ek_.P[P0][P0] + ek_.P[P0 + 1][P0 + 1]));
    return b;
}

}  // namespace ar
