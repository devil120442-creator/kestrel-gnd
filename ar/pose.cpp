#include "ar/pose.hpp"

#include <algorithm>
#include <cmath>

namespace ar {

using motion::qconj;
using motion::qexp;
using motion::qlog;
using motion::qmul;
using motion::qnorm;
using motion::qslerp;

namespace {
constexpr double kKeepGyroS = 5.0;     // gyro history kept, for flight-controller samples to look back into
constexpr double kGyroGapS = 0.25;     // a longer gap between two gyro samples is no data
constexpr double kGyroAheadS = 0.05;   // carried on past the newest for this long
constexpr size_t kKeepAtt = 8;

double angle_between_deg(const Quat& a, const Quat& b) {
    double r[3];
    qlog(qmul(qconj(a), b), r);
    return std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]) / kDeg;
}
}  // namespace

void PoseFilter::reset() {
    g_.clear();
    a_.clear();
    nf_ = nh_ = 0;
    still_ = false;
    quiet_since_ = -1;
    fast_n_ = 1000;
    raw_speed_ = -1;
    fix_seen_t_ = -1e9;
    end_hold();
    last_hold_ok_ = false;
    fx_ok_ = alt_ok_ = ground_ok_ = false;
    gx_ = gy_ = gz_ = Glide();
    ekf_reset();
    asked_t_ = -1e9;
    ep_ok_ = false;
    gyro_reset();
}

void PoseFilter::end_hold() {
    hold_n_ = hold_hn_ = 0;
    hold_x_ = hold_y_ = hold_alt_ = 0;
    hold_t0_ = hold_ht0_ = -1;
}

// No turn past still_turn_deg in any quarter second of the last still_after_s: by the
// camera's gyro, or without one by the flight controller's attitude.
bool PoseFilter::quiet(double t) const {
    if (gyro_live(t)) {
        Quat a, b;
        if (!gyro_at(t, &b)) return false;
        for (double k = 0.25; k <= cfg_.still_after_s + 1e-9; k += 0.25) {
            if (!gyro_at(t - k, &a)) return false;
            if (angle_between_deg(a, b) > cfg_.still_turn_deg) return false;
            b = a;
        }
        return true;
    }
    if (a_.size() < 3 || t - a_.back().t > 0.5) return false;
    for (size_t i = 0; i + 1 < a_.size(); i++)
        if (a_.back().t - a_[i].t <= cfg_.still_after_s && angle_between_deg(a_[i].q, a_.back().q) > 2 * cfg_.still_turn_deg)
            return false;
    return true;
}

void PoseFilter::update_still(double t) {
    if (quiet(t) && fast_n_ < cfg_.still_speed_n) {
        if (quiet_since_ < 0) quiet_since_ = t;
        if (!still_ && t - quiet_since_ >= cfg_.still_after_s * 0.25) { still_ = true; end_hold(); }
    } else {
        quiet_since_ = -1;
        if (still_) { still_ = false; end_hold(); }
    }
}

void PoseFilter::gyro_reset() {
    g_.clear();
    c_ = Quat();
    level_ = north_ = course_ok_ = false;
    tv_wait_.clear();
    tv_bin_.clear();
    tv_bin_yaw_.clear();
    tv_hist_.clear();
    tv_have_fix_ = false;
    tv_turned_ = 0;
    tv_seconds_ = 0;
    tv_bin_s_ = tv_last_ = -1e18;
    ekf_reset();
    thr_ok_ = thr_have_ = false;
    thr_n_ = thr_yy_ = 0;
    for (int i = 0; i < 4; i++) {
        thr_b_[i] = 0;
        for (int j = 0; j < 4; j++) thr_a_[i][j] = 0;
    }
    course_n_ = 0;
    last_corr_t_ = -1;
}

void PoseFilter::gyro(double t, const Quat& q) {
    if (!g_.empty() && t <= g_.back().t) {
        if (t == g_.back().t) g_.back().q = q;
        return;
    }
    g_.push_back({ t, q, {}, false });
    if (cfg_.ekf_fc_accel && g_.size() >= 2) {
        // The flight controller's accelerometer, turned by the gyro and summed from the last
        // picture to this one.
        const G& a = g_[g_.size() - 2];
        G& b = g_.back();
        const double dt = b.t - a.t;
        Vec3 acc;
        if (dt > 0 && dt < 0.25 && fc_acc_at(0.5 * (a.t + b.t), &acc)) {
            fu_ = fu_ + rotate(qslerp(a.q, b.q, 0.5), acc) * (9.80665 * dt);
            b.u = fu_;
            b.has_u = true;
        }
    }
    if (g_.size() > 256 && g_.front().t < t - kKeepGyroS) {
        auto keep = std::lower_bound(g_.begin(), g_.end(), t - kKeepGyroS,
                                     [](const G& s, double tt) { return s.t < tt; });
        g_.erase(g_.begin(), keep);
    }
    update_still(t);
    if (!cfg_.ekf) return;
    // The filter: started once level, north, a fix and a height are known; carried to its
    // time; and what is drawn carried from there to this picture.
    if (!ek_.ok && level_ && north_ && fx_ok_ && alt_ok_ && t - fx_t_ < 1.0) ekf_start(fx_t_);
    if (!ek_.ok) return;
    // Its time: the newest fix's (every measurement before that is in), or ekf_delay_s
    // behind this picture with no fix lately.
    ekf_advance(std::max(std::min(ek_fix_t_, t), t - cfg_.ekf_delay_s));
    Vec3 p, v, acc;
    if (!ekf_draws() || !ekf_predict(t, &p, &v, &acc)) return;
    const double now = std::max(asked_t_, t);
    gx_.a_max_s = gy_.a_max_s = 0.1;
    gx_.retarget(p.x, v.x, acc.x, t, now, cfg_.ease_s, cfg_.extrapolate_s, 5.0);
    gy_.retarget(p.y, v.y, acc.y, t, now, cfg_.ease_s, cfg_.extrapolate_s, 5.0);
    if (!ekf_draws_height()) return;
    gz_.a_max_s = 0.1;
    gz_.retarget(-p.z, -v.z, -acc.z, t, now, cfg_.ease_s, cfg_.extrapolate_s, 5.0);
}

void PoseFilter::fc_accel(double t, const Vec3& a_flu_g) {
    t -= cfg_.fc_acc_delay_s;
    if (!fcs_.empty() && t <= fcs_.back().t) return;
    // forward-left-up to the body's forward-right-down, then the camera's axes
    fcs_.push_back({ t, rotate(qconj(fc_mount_), Vec3{ a_flu_g.x, -a_flu_g.y, -a_flu_g.z }) });
    if (fcs_.size() > 400) fcs_.erase(fcs_.begin(), fcs_.begin() + 200);
}

// The flight controller's acceleration at t: between its samples, or the newest held a
// little past it.
bool PoseFilter::fc_acc_at(double t, Vec3* a) const {
    if (fcs_.empty() || t < fcs_.front().t) return false;
    if (t >= fcs_.back().t) {
        if (t - fcs_.back().t > 0.08) return false;
        *a = fcs_.back().a;
        return true;
    }
    auto it = std::upper_bound(fcs_.begin(), fcs_.end(), t, [](double x, const FA& s) { return x < s.t; });
    const FA& y = *it;
    const FA& x = *(it - 1);
    if (y.t - x.t > 0.1) return false;
    *a = lerp(x.a, y.a, (t - x.t) / (y.t - x.t));
    return true;
}

void PoseFilter::accel(double t, const Vec3& u) {
    if (cfg_.ekf_fc_accel) return;   // the flight controller's makes it instead
    if (g_.empty() || g_.back().t != t) return;
    g_.back().u = u;
    g_.back().has_u = true;
}

void PoseFilter::travel(double t1, double t2, const Vec3& dir, int used, double parallax90_deg) {
    if (!cfg_.travel_north) return;
    if (used < cfg_.travel_min_used || parallax90_deg < cfg_.travel_min_parallax_deg || !level_) return;
    if (tv_wait_.size() > 256) tv_wait_.erase(tv_wait_.begin());
    tv_wait_.push_back({ t1, 0.5 * (t1 + t2), dir });
}

// A fix (its true time, its velocity): the readings between the fix before and this one
// each against the velocity then.
void PoseFilter::travel_fix(double t, const Vec3& v) {
    const bool pair = tv_have_fix_ && t > tv_fix_t_ && t - tv_fix_t_ < 0.5;
    size_t n = 0;
    for (; n < tv_wait_.size() && tv_wait_[n].tm <= t; n++) {
        const Travel& r = tv_wait_[n];
        if (!pair || r.tm < tv_fix_t_) continue;
        const Vec3 vm = lerp(tv_fix_v_, v, (r.tm - tv_fix_t_) / (t - tv_fix_t_));
        Quat qg;
        if (std::hypot(vm.x, vm.y) < cfg_.travel_min_speed || !gyro_at(r.t1, &qg)) continue;
        const Vec3 w = rotate(qmul(c_, qg), r.dir);
        if (std::hypot(w.x, w.y) < 0.5) continue;   // going nearly straight up or down
        const double d = angle_diff(std::atan2(w.y, w.x) / kDeg, std::atan2(vm.y, vm.x) / kDeg);
        const double sec = std::floor(r.tm);
        if (sec != tv_bin_s_) {
            travel_second();
            tv_bin_s_ = sec;
        }
        tv_bin_.push_back(d);
        tv_bin_yaw_.push_back(heading_of(c_));
    }
    tv_wait_.erase(tv_wait_.begin(), tv_wait_.begin() + n);
    tv_have_fix_ = true;
    tv_fix_t_ = t;
    tv_fix_v_ = v;
}

// Once a second: the median of the last travel_window_s of readings is how far north is off
// (the pose's north clockwise of the true one by that). Each reading is kept with how far
// north had been turned when it was taken, so a turn made since counts for it.
void PoseFilter::travel_second() {
    const double now = tv_bin_s_ + 1;
    if (tv_bin_yaw_.size() != tv_bin_.size()) tv_bin_yaw_.assign(tv_bin_.size(), heading_of(c_));
    for (size_t i = 0; i < tv_bin_.size(); i++) tv_hist_.push_back({ now, tv_bin_[i], tv_bin_yaw_[i] });
    tv_bin_.clear();
    tv_bin_yaw_.clear();
    const double yaw_now = heading_of(c_);
    size_t old = 0;
    while (old < tv_hist_.size() && now - tv_hist_[old].t > cfg_.travel_window_s) old++;
    tv_hist_.erase(tv_hist_.begin(), tv_hist_.begin() + old);
    auto median = [&](double span, int need, double* out) {
        std::vector<double> b;
        double ref = 0;
        for (const Reading& r : tv_hist_) {
            if (now - r.t > span) continue;
            // as it would read against north now, however north was turned since (by
            // this, the course, the flight controller's heading, the lean or the filter)
            const double d = r.d + angle_diff(yaw_now, r.turned);
            if (b.empty()) ref = d;
            b.push_back(angle_diff(d, ref));   // (about the first, so that +-180 has a median)
        }
        if ((int)b.size() < need) return false;
        std::nth_element(b.begin(), b.begin() + b.size() / 2, b.end());
        *out = angle_diff(b[b.size() / 2] + ref, 0);
        return true;
    };
    double med = 0, turn = 0;
    // At once only at the start (no north yet, or its first seconds of readings and far
    // off: a wrong heading at take-off). Later the gyro has carried north on, and readings
    // far off for a moment are the readings' own (a tight turn, little to see).
    const bool early = !north_ || tv_seconds_ < cfg_.travel_snap_first_s;
    if (early && median(2.0, cfg_.travel_snap_n, &med) && (!north_ || std::fabs(med) > cfg_.travel_snap_deg)) {
        turn = -med;
    } else if (median(cfg_.travel_window_s, cfg_.travel_min_n, &med)) {
        turn = -med * cfg_.travel_gain;
    } else {
        return;
    }
    c_ = qnorm(qmul(axis_angle(0, 0, 1, turn * kDeg), c_));
    if (course_ok_) north_turned_ += turn * kDeg;
    tv_turned_ += turn;
    tv_seconds_++;
    north_ = true;
    if (std::fabs(turn) > 5.0) ekf_north_reset();
    tv_last_ = now;
}

bool PoseFilter::gyro_live(double t) const {
    return !g_.empty() && t - g_.back().t <= kGyroAheadS && t >= g_.front().t;
}

bool PoseFilter::gyro_at(double t, Quat* q) const {
    if (g_.empty() || t < g_.front().t) return false;
    const G& last = g_.back();
    if (t >= last.t) {
        if (t - last.t > kGyroAheadS) return false;
        if (g_.size() < 2) { *q = last.q; return true; }
        // On at the newest rate.
        const G& prev = g_[g_.size() - 2];
        if (last.t - prev.t > kGyroGapS) { *q = last.q; return true; }
        double r[3];
        qlog(qmul(qconj(prev.q), last.q), r);
        const double k = (t - last.t) / (last.t - prev.t);
        r[0] *= k; r[1] *= k; r[2] *= k;
        *q = qnorm(qmul(last.q, qexp(r)));
        return true;
    }
    auto hi = std::upper_bound(g_.begin(), g_.end(), t, [](double tt, const G& s) { return tt < s.t; });
    auto lo = hi - 1;
    if (hi->t - lo->t > kGyroGapS) return false;
    *q = qslerp(lo->q, hi->q, (t - lo->t) / (hi->t - lo->t));
    return true;
}

double PoseFilter::gyro_rate_dps(double t) const {
    const double h = 0.05;
    Quat a, b;
    if (!gyro_at(t - h, &a) || !gyro_at(t + h, &b)) {
        if (!gyro_at(t - 2 * h, &a) || !gyro_at(t, &b)) return 1e9;   // unknown: too fast to trust
    }
    return angle_between_deg(a, b) / (2 * h);
}

// The gyro's heading lined up with the GPS course: flying straight and fast enough.
void PoseFilter::course_north(double t, const Vec3& v) {
    if (!level_) return;
    const double speed = std::hypot(v.x, v.y);
    const double course = std::atan2(v.y, v.x) / kDeg;
    // The course a second ago (kept from fixes 0.8-1.5 s back) and whether it held.
    bool steady = false;
    if (crs_prev_t_ >= 0 && t - crs_prev_t_ >= 0.8) {
        steady = t - crs_prev_t_ <= 1.5 && std::fabs(angle_diff(course, crs_prev_)) < cfg_.course_max_turn_dps;
        crs_prev_ = course;
        crs_prev_t_ = t;
    } else if (crs_prev_t_ < 0 || t - crs_prev_t_ > 1.5) {
        crs_prev_ = course;
        crs_prev_t_ = t;
    } else {
        steady = std::fabs(angle_diff(course, crs_prev_)) < cfg_.course_max_turn_dps * (t - crs_prev_t_ + 0.5);
    }
    Quat qg, q1;
    const bool straight = speed >= cfg_.course_min_speed && steady && gyro_at(t, &qg) && gyro_at(t - 1.0, &q1) &&
                          angle_between_deg(q1, qg) < cfg_.course_max_turn_dps;
    if (!straight) {
        if (!course_ok_) course_n_ = 0;
        return;
    }
    const double yaw = heading_of(qmul(qmul(c_, qg), qconj(mount_)));
    const double e = angle_diff(course, yaw);
    if (!course_ok_) {
        // Not known yet: course_snap_n straight fixes in a row agreeing within 10 degrees.
        if (course_n_ && std::fabs(angle_diff(e, course_first_)) > 10.0) course_n_ = 0;
        if (!course_n_) { course_first_ = e; course_s_ = course_c_ = 0; }
        course_n_++;
        course_s_ += std::sin(e * kDeg);
        course_c_ += std::cos(e * kDeg);
        if (course_n_ < cfg_.course_snap_n) return;
        // The snap: north to these readings' mean; they start the average.
        const double mean = std::atan2(course_s_, course_c_);
        if (!course_mode()) {
            // With a compass these readings only check the flight controller's heading:
            // near the course, it stays the heading; far off, it is wrong - north is turned
            // to the course at once and kept by it until the two agree again (fc_attitude).
            if (std::fabs(mean) < cfg_.course_distrust_deg * kDeg) { course_n_ = 0; return; }
            agree_n_ = 0;
        }
        // The snap: north to these readings' mean; they start the average.
        c_ = qnorm(qmul(axis_angle(0, 0, 1, mean), c_));
        ekf_north_reset();
        north_ = course_ok_ = true;
        north_s_ = course_s_;      // these readings are against the gyro before the snap,
        north_c_ = course_c_;
        north_turned_ = mean;      // which the snap turned by their mean
        course_t_ = t;
        course_n_ = 0;
        return;
    }
    // One more reading of north: e is against north as it is now, e + north_turned_ against
    // the gyro at the start; the average of those, older ones fading, is where north goes.
    if (ek_.ok) return;   // the filter keeps north from here
    if (std::fabs(e) > cfg_.course_reject_deg) return;   // a slide, not the gyro's drift
    const double dt = std::min(10.0, std::max(0.0, t - course_t_));
    course_t_ = t;
    const double keep = std::exp(-dt / cfg_.tau_course_s);
    const double a = (e * kDeg) + north_turned_;
    north_s_ = north_s_ * keep + std::sin(a);
    north_c_ = north_c_ * keep + std::cos(a);
    const double mean = std::atan2(north_s_, north_c_);
    const double turn = std::remainder(mean - north_turned_, 2 * kPi);
    c_ = qnorm(qmul(axis_angle(0, 0, 1, turn), c_));
    north_turned_ += turn;
}

// North from the lean (PoseConfig::thrust_tau_s). t and v: a fix's true time and velocity.
//
// Between two fixes the velocity changes by what pushes the aircraft: its thrust's level
// part - g times the lean, in the world as north is taken to be - less its drag, which on
// a multirotor goes with its speed through the air:
//
//     dv/dt = g R(d) lean - k (v - wind)
//
// d is how far north is off, and with k and k*wind it is what fits the last thrust_tau_s
// of fixes best (least squares, older fixes fading). Unlike the course flown this has no
// slip in it: where the nose points against where it goes does not come into it.
namespace {
// x = A^-1 b for a symmetric positive 4x4 (Gauss-Jordan); also the inverse's first diagonal term.
bool solve4(const double A[4][4], const double b[4], double x[4], double* inv00) {
    double m[4][9];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) { m[i][j] = A[i][j]; m[i][4 + j] = i == j ? 1 : 0; }
        m[i][8] = b[i];
    }
    for (int c = 0; c < 4; c++) {
        int piv = c;
        for (int r = c + 1; r < 4; r++) if (std::fabs(m[r][c]) > std::fabs(m[piv][c])) piv = r;
        if (std::fabs(m[piv][c]) < 1e-9) return false;
        if (piv != c) for (int j = 0; j < 9; j++) std::swap(m[piv][j], m[c][j]);
        const double d = 1.0 / m[c][c];
        for (int j = 0; j < 9; j++) m[c][j] *= d;
        for (int r = 0; r < 4; r++) {
            if (r == c) continue;
            const double f = m[r][c];
            if (f != 0) for (int j = 0; j < 9; j++) m[r][j] -= f * m[c][j];
        }
    }
    for (int i = 0; i < 4; i++) x[i] = m[i][8];
    *inv00 = m[0][4];
    return true;
}
}  // namespace

void PoseFilter::thrust_north(double t, const Vec3& v) {
    if (cfg_.thrust_tau_s <= 0 || !level_) { thr_have_ = false; return; }
    const double dt = t - thr_t_;
    const Vec3 v0 = thr_v_;
    const bool pair = thr_have_ && dt > 0.05 && dt < 0.35;
    thr_have_ = true;
    thr_t_ = t;
    thr_v_ = v;
    if (!pair) return;
    const Vec3 vm = (v + v0) * 0.5;
    if (std::hypot(vm.x, vm.y) < cfg_.thrust_min_speed) return;
    Quat qg;
    if (!gyro_at(t - 0.5 * dt, &qg)) return;
    // The velocity's change, and the lean's pull: g times the body's up, level part over upright.
    const Vec3 g = (v - v0) * (1.0 / dt);
    const Vec3 up = rotate(qmul(qmul(c_, qg), qconj(mount_)), { 0, 0, -1 });
    if (-up.z < 0.4) return;   // on its side or over: no lean to read
    const Vec3 h{ 9.81 * up.x / -up.z, 9.81 * up.y / -up.z, 0 };
    // Two readings, north and east: g - h = d (-h.y, h.x) - k vm + (k wind).
    const double rows[2][4] = { { -h.y, -vm.x, 1, 0 }, { h.x, -vm.y, 0, 1 } };
    const double y[2] = { g.x - h.x, g.y - h.y };
    const double keep = std::exp(-dt / cfg_.thrust_tau_s);
    for (int i = 0; i < 4; i++) {
        thr_b_[i] *= keep;
        for (int j = 0; j < 4; j++) thr_a_[i][j] *= keep;
    }
    thr_n_ = thr_n_ * keep + 2;
    thr_yy_ = thr_yy_ * keep + y[0] * y[0] + y[1] * y[1];
    for (int e = 0; e < 2; e++)
        for (int i = 0; i < 4; i++) {
            thr_b_[i] += rows[e][i] * y[e];
            for (int j = 0; j < 4; j++) thr_a_[i][j] += rows[e][i] * rows[e][j];
        }
    // What is known beforehand, weakly: the drag about thrust_drag, the wind a few m/s.
    double A[4][4], b[4], x[4], inv00 = 0;
    for (int i = 0; i < 4; i++) {
        b[i] = thr_b_[i];
        for (int j = 0; j < 4; j++) A[i][j] = thr_a_[i][j];
    }
    A[0][0] += 1e-6;
    A[1][1] += 40.0;  b[1] += 40.0 * cfg_.thrust_drag;
    A[2][2] += 0.5;
    A[3][3] += 0.5;
    thr_ok_ = false;
    if (!north_ || thr_n_ < cfg_.thrust_min_n || !solve4(A, b, x, &inv00)) return;
    // How sure: the misfit left over, through the fit's own spread of d.
    double fit = 0;
    for (int i = 0; i < 4; i++) fit += x[i] * thr_b_[i];
    const double var = std::max(0.5, (thr_yy_ - fit) / thr_n_);
    const double sd = std::sqrt(std::max(0.0, var * inv00)) / kDeg;
    if (sd > cfg_.thrust_max_sd_deg) return;
    thr_ok_ = true;
    // North walked towards it; the readings so far were against north as it was.
    const double turn = std::max(-0.35, std::min(x[0], 0.35)) * (1.0 - std::exp(-dt / cfg_.thrust_turn_s));
    c_ = qnorm(qmul(axis_angle(0, 0, 1, turn), c_));
    for (int i = 0; i < 4; i++) thr_b_[i] -= turn * thr_a_[i][0];
    if (course_ok_) north_turned_ += turn;
}

void PoseFilter::fc_attitude(double t_rx, double roll, double pitch, double heading) {
    const double t = t_rx - cfg_.fc_delay_s;
    {
        const double dt = t - fc_nose_t_;
        const double k = fc_nose_t_ < 0 || dt > 1.0 || cfg_.baro_pitch_tau_s <= 0 ? 1.0 : 1.0 - std::exp(-std::max(dt, 0.0) / cfg_.baro_pitch_tau_s);
        fc_nose_down_ += (-pitch - fc_nose_down_) * k;
        fc_nose_t_ = t;
    }
    const Quat wc = qmul(from_euler(roll, pitch, heading), mount_);
    if (!a_.empty() && t <= a_.back().t) return;
    a_.push_back({ t, wc });
    if (a_.size() > kKeepAtt) a_.erase(a_.begin());
    if (!gyro_live(t)) update_still(t);

    Quat qg;
    if (!gyro_at(t, &qg)) return;                     // no gyro: at() uses the FC alone
    if (gyro_rate_dps(t) > cfg_.max_rate_dps) return;  // turning: a late sample would be wrong

    double north_deg = heading;
    // The course gives north instead (course_north): always without a compass, and with one
    // while the flight controller's heading is far off the course flown - it is not the
    // compass's alone (the 19:06 flight: 180 degrees off on the ground at each take-off,
    // then swung onto the GPS course over 15 s of flight, at up to 60 degrees a second while
    // the gyro turned 15, and the gates' world with it).
    bool have_north = !course_mode() && !course_ok_ && !thr_ok_ && !ek_.ok && !travel_holds(t);
    if (std::fabs(pitch) > cfg_.heading_max_pitch) have_north = false;
    // Still, the gyro alone holds the heading: a flight controller with no compass only
    // guesses north on the ground, and its guess would turn the gates round.
    if (still_ && north_) have_north = false;
    if (!course_mode() && course_ok_ && level_) {
        // Distrusted: trusted again once it has agreed with north for course_agree_n samples.
        const double yaw = heading_of(qmul(qmul(c_, qg), qconj(mount_)));
        agree_n_ = std::fabs(angle_diff(heading, yaw)) < cfg_.course_agree_deg ? agree_n_ + 1 : 0;
        if (agree_n_ >= cfg_.course_agree_n) { course_ok_ = false; course_n_ = 0; }
    }

    if (!level_) {
        c_ = qnorm(qmul(qmul(from_euler(roll, pitch, north_deg), mount_), qconj(qg)));
        level_ = true;
        north_ = have_north;
        course_n_ = 0;
        last_corr_t_ = t;
        return;
    }
    const double dt = std::min(1.0, std::max(0.0, t - last_corr_t_));
    last_corr_t_ = t;

    // Level: what the FC says, at the heading the gyro has now.
    const double yaw_now = heading_of(qmul(qmul(c_, qg), qconj(mount_)));
    const Quat level_c = qmul(qmul(from_euler(roll, pitch, yaw_now), mount_), qconj(qg));
    if (ekf_draws()) {
        // To the filter: the turn about north and east that would make it so.
        double r[3];
        qlog(qmul(level_c, qconj(c_)), r);
        ekf_level(r[0], r[1], cfg_.ekf_level_deg);
    } else {
        c_ = qslerp(c_, level_c, 1.0 - std::exp(-dt / (still_ ? cfg_.tau_level_rest_s : cfg_.tau_level_s)));
    }

    // North: turned about the world's vertical.
    if (have_north) {
        const double yaw = heading_of(qmul(qmul(c_, qg), qconj(mount_)));
        const double g = north_ ? 1.0 - std::exp(-dt / cfg_.tau_north_s) : 1.0;
        c_ = qnorm(qmul(axis_angle(0, 0, 1, g * angle_diff(north_deg, yaw) * kDeg), c_));
        north_ = true;
    }
}

double PoseFilter::Glide::track(double at, double max_s, double* rate) const {
    const double d = std::max(-max_s, std::min(at - t, max_s));
    const double da = std::max(0.0, std::min(d, a_max_s));
    if (rate) *rate = v + a * da;
    return p + v * d + a * da * (d - 0.5 * da);
}

void PoseFilter::Glide::eval(double at, double tau, double max_s, double* pos, double* rate) const {
    *pos = track(at, max_s, rate);
    const double d = at - ts;
    if (tau <= 0 || d < 0 || d > 12 * tau) return;
    const double b = od + o / tau, e = std::exp(-d / tau);
    *pos += (o + b * d) * e;
    *rate += (b - (o + b * d) / tau) * e;
}

void PoseFilter::Glide::retarget(double np, double nv, double na, double nt, double now, double tau, double max_s, double max_jump) {
    double dp = 0, dv = 0, nr = 0;
    const bool carry = ok && tau > 0;
    if (carry) eval(now, tau, max_s, &dp, &dv);
    p = np; v = nv; a = na; t = nt; ts = now;
    o = carry ? dp - track(now, max_s, &nr) : 0;
    od = carry ? dv - nr : 0;
    if (std::fabs(o) > max_jump) o = od = 0;   // not a step to glide: there at once
    if (std::fabs(o) < 1e-6 && std::fabs(od) < 1e-6) o = od = 0;
    ok = true;
}

// When a fix (not a repeat) was taken, as its earliest arrival would have stamped it: the
// fix before's time and a whole number of periods - as many as it flew since by its own
// speed, when fast enough to tell (a period is a metre at 10 m/s, the fixes agree to
// centimetres), or as many as fit before its stamp. No fix comes before it is taken: one
// that seems to moves the whole chain back, and the chain creeps forward a little each
// fix, so it rests on the earliest arrivals whatever the two clocks' drift.
double PoseFilter::fix_time(double t_rx, const Vec3& z, const Vec3& v, double speed) {
    const double T = cfg_.gps_period_s;
    if (T <= 0) return t_rx;
    double ep = t_rx;
    if (ep_ok_ && t_rx > ep_rx_ && t_rx - ep_rx_ < 1.0) {
        double n = std::max(1.0, std::floor((t_rx - ep_ + 0.01) / T));
        const Vec3 m = (v + ep_v_) * 0.5;
        const double ms = std::hypot(m.x, m.y);
        if (ms > 3.0 && speed > 3.0) {
            const double flown = ((z.x - ep_z_.x) * m.x + (z.y - ep_z_.y) * m.y) / (ms * ms);
            const double nf = std::round(flown / T);
            if (nf >= 1 && std::fabs(flown - nf * T) < 0.3 * T && std::fabs(nf - n) <= 1) n = nf;
        }
        ep = std::min(ep_ + n * T + cfg_.gps_creep_s, t_rx);
        if (t_rx - ep > T + 0.05) ep = t_rx;   // lost: from this one
    }
    ep_ok_ = true;
    ep_ = ep;
    ep_rx_ = t_rx;
    ep_z_ = z;
    ep_v_ = v;
    return ep;
}

void PoseFilter::fix(double t_rx, const Vec3& ne, double speed, double course_deg) {
    if (t_rx - cfg_.gps_delay_s <= fix_seen_t_ && nf_) return;
    const Vec3 z{ ne.x, ne.y, 0 };
    // The flight controller asked again before the receiver had a new fix: the same one,
    // later. Taken as new it would put the aircraft back where it was (a metre at 10 m/s).
    const bool repeat = nf_ && z.x == raw_z_.x && z.y == raw_z_.y && speed == raw_speed_ && course_deg == raw_course_;
    fix_seen_t_ = std::max(fix_seen_t_, t_rx - cfg_.gps_delay_s);   // a repeat too says the receiver is there
    raw_z_ = z;
    raw_speed_ = speed;
    raw_course_ = course_deg;
    const Vec3 v{ speed * std::cos(course_deg * kDeg), speed * std::sin(course_deg * kDeg), 0 };
    double t = t_rx - cfg_.gps_delay_s;
    if (!repeat) t = fix_time(t_rx, z, v, speed) - cfg_.gps_delay_s;
    if (nf_ && t <= f_t_) t = f_t_ + 1e-3;
    fast_n_ = speed >= cfg_.still_speed ? std::min(fast_n_ + 1, 1000) : 0;
    // Farther from the held place than GPS wanders, fix after fix: it moved (carried, not
    // turning), whatever the gyro says.
    far_n_ = still_ && hold_n_ && std::hypot(z.x - hold_x_ / hold_n_, z.y - hold_y_ / hold_n_) > cfg_.still_jump_m
                 ? far_n_ + 1 : 0;
    const bool carried = far_n_ >= 5;
    if (repeat && !carried) return;   // (a repeat far away still counts towards carried)
    if (carried) {
        far_n_ = 0;
        still_ = false;
        quiet_since_ = -1;
        end_hold();
        last_hold_ok_ = false;   // carried away: not that place again
        fx_ok_ = false;
    }
    update_still(t);
    Vec3 fp = z, fvel = v;
    if (still_) {
        // Still: the fixes averaged for still_lock_s, then that place held.
        if (!hold_n_ && last_hold_ok_ &&
            std::hypot(z.x - last_hold_x_, z.y - last_hold_y_) < cfg_.still_resume_m) {
            // Where it was last held: that place, locked at once.
            hold_n_ = 1;
            hold_x_ = last_hold_x_;
            hold_y_ = last_hold_y_;
            hold_t0_ = t - cfg_.still_lock_s;
        }
        if (hold_t0_ < 0) hold_t0_ = t;
        if (!hold_n_ || t - hold_t0_ < cfg_.still_lock_s) {
            hold_n_++;
            hold_x_ += z.x;
            hold_y_ += z.y;
        } else {
            last_hold_ok_ = true;
            last_hold_x_ = hold_x_ / hold_n_;
            last_hold_y_ = hold_y_ / hold_n_;
        }
        fp = { hold_x_ / hold_n_, hold_y_ / hold_n_, 0 };
        fvel = {};
        fx_ = fp;
        fv_ = {};
        fa_ = {};
        fx_t_ = t;
        fx_ok_ = true;
    } else {
        // Moving: from where the last one and its velocity say it is now, pulled towards
        // the fix. A jump GPS noise cannot make starts over from the fix.
        const double dt = t - fx_t_;
        const Vec3 pred = fx_ + (fv_ + v) * (0.5 * dt);
        if (!fx_ok_ || dt > 1.0 || norm(z - pred) > 20.0) fx_ = z;
        else if (speed > 2.0) {
            const Vec3 r = z - pred, along = v * (1.0 / speed);
            const double ra = r.x * along.x + r.y * along.y;
            const Vec3 across = r - along * ra;
            fx_ = pred + across * cfg_.gps_alpha + along * (ra * cfg_.gps_alpha_along);
        } else fx_ = pred + (z - pred) * cfg_.gps_alpha;
        if (fx_ok_ && dt > 1e-3 && dt < 0.5) fa_ = fa_ + ((v - fv_) * (1.0 / dt) - fa_) * cfg_.accel_alpha;
        else fa_ = {};
        fv_ = v;
        fx_t_ = t;
        fx_ok_ = true;
        fp = fx_;
        travel_fix(t, v);
        if (travel_holds(t)) {
            thr_ok_ = false;   // the picture keeps north: neither the course nor the lean
        } else {
            if (!thr_ok_ && !ekf_north_sure()) course_north(t, v);   // (neither turns north once it is known)
            if (!ek_.ok) thrust_north(t, v);
            else thr_ok_ = false;
        }
    }
    f_t_ = t;
    if (nf_ < 2) nf_++;
    // What is drawn, from the newest picture on.
    if (ek_.ok && !still_) ekf_measure({ Meas::kFix, t, z.x, z.y, v.x, v.y });
    ek_fix_t_ = t;
    if (ekf_draws()) return;
    const double now = std::max(asked_t_, t);
    gx_.a_max_s = gy_.a_max_s = cfg_.accel_s;
    gx_.retarget(fp.x, fvel.x, fa_.x, t, now, cfg_.ease_s, cfg_.extrapolate_s, 5.0);
    gy_.retarget(fp.y, fvel.y, fa_.y, t, now, cfg_.ease_s, cfg_.extrapolate_s, 5.0);
}

void PoseFilter::height(double t_rx, double alt_m, double vario) {
    const double t = t_rx - cfg_.fc_delay_s;
    if (nh_ && t <= h_t_) return;
    // Disarmed, from the ground: the barometer's reading while sitting still is zero.
    if (armed_) ground_ok_ = false;
    else if (still_ || !ground_ok_) {
        ground_ = ground_ok_ ? ground_ + (alt_m - ground_) * 0.2 : alt_m;
        ground_ok_ = true;
    }
    double a = armed_ ? alt_m : alt_m - ground_;
    if (!armed_ && still_) a = 0;
    if (armed_ && cfg_.baro_pitch_m_per_deg > 0)
        a -= cfg_.baro_pitch_m_per_deg * std::max(0.0, fc_nose_down_ - cfg_.baro_pitch_deg);
    double h_alt = a, h_rate = vario;
    if (still_) {
        if (hold_ht0_ < 0) hold_ht0_ = t;
        if (!hold_hn_ || t - hold_ht0_ < cfg_.still_lock_s) {
            hold_hn_++;
            hold_alt_ += a;
        }
        h_alt = hold_alt_ / hold_hn_;
        h_rate = 0;
        alt_ = h_alt;
        alt_rate_ = alt_acc_ = 0;
    } else {
        const double dt = t - alt_t_;
        const bool fresh = !alt_ok_ || dt > 1.0 || dt <= 0;
        const double rate0 = alt_rate_;
        if (cfg_.alt_rate_alpha <= 0) alt_rate_ = vario;
        else if (fresh) alt_rate_ = vario;
        else alt_rate_ += ((a - alt_raw_) / dt - alt_rate_) * cfg_.alt_rate_alpha;
        if (fresh || cfg_.alt_rate_alpha <= 0) alt_acc_ = 0;
        else alt_acc_ += ((alt_rate_ - rate0) / dt - alt_acc_) * cfg_.alt_accel_alpha;
        const double pred = alt_ + alt_rate_ * (fresh ? 0 : dt);
        alt_ = fresh || std::fabs(a - pred) > 10.0 ? a : pred + (a - pred) * cfg_.alt_alpha;
        h_alt = alt_;
        h_rate = alt_rate_;
    }
    alt_raw_ = a;
    alt_t_ = t;
    alt_ok_ = true;
    h_t_ = t;
    if (nh_ < 2) nh_++;
    if (ek_.ok && !still_) ekf_measure({ Meas::kHeight, t, a, alt_rate_, 0, 0 });
    if (ekf_draws_height()) return;
    gz_.a_max_s = cfg_.accel_s;
    gz_.retarget(h_alt, h_rate, still_ ? 0 : alt_acc_, t, std::max(asked_t_, t), cfg_.ease_s, cfg_.extrapolate_s, 5.0);
}

Pose PoseFilter::at(double t) const {
    Pose out;
    Quat qg;
    if (level_ && gyro_at(t, &qg)) {
        out.q = qnorm(qmul(c_, qg));
        out.att = true;
        out.north = north_;
    } else if (!a_.empty() && !gyro_live(t)) {
        // The flight controller alone: between its samples, or held a little past the newest.
        auto hi = std::upper_bound(a_.begin(), a_.end(), t, [](double tt, const A& s) { return tt < s.t; });
        if (hi == a_.end()) {
            if (t - a_.back().t <= 0.5) { out.q = a_.back().q; out.att = true; }
        } else if (hi != a_.begin()) {
            auto lo = hi - 1;
            if (hi->t - lo->t <= 0.5) { out.q = qslerp(lo->q, hi->q, (t - lo->t) / (hi->t - lo->t)); out.att = true; }
        }
        out.north = out.att && !course_mode();
    }

    asked_t_ = std::max(asked_t_, t);
    if (gx_.ok && gz_.ok) {
        // Horizontal from the fixes, vertical from the heights: each carried on by its rate
        // a little past the newest, none older than stale_s.
        // (by the newest fix's and height's own times: the filter moves the track every picture)
        const double tf = std::max(nf_ ? f_t_ : gx_.t, fix_seen_t_), th = nh_ ? h_t_ : gz_.t;
        if (t - tf <= cfg_.stale_s && t - th <= cfg_.stale_s && gx_.t - t <= cfg_.extrapolate_s &&
            gz_.t - t <= cfg_.extrapolate_s) {
            double x, vx, y, vy, alt, vz;
            gx_.eval(t, cfg_.ease_s, cfg_.extrapolate_s, &x, &vx);
            gy_.eval(t, cfg_.ease_s, cfg_.extrapolate_s, &y, &vy);
            gz_.eval(t, cfg_.ease_s, cfg_.extrapolate_s, &alt, &vz);
            out.p = { x, y, -alt };
            out.v = { vx, vy, -vz };
            out.pos = true;
            out.still = still_;
        }
    }
    return out;
}

}  // namespace ar
