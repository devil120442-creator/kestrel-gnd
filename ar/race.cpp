#include "ar/race.hpp"

#include <algorithm>
#include <cmath>

namespace ar {

namespace {
constexpr double kPathStepS = 0.1;   // the lap's path, for the ghost, every 100 ms
constexpr double kJumpM = 60.0;      // farther than this between two steps: a GPS jump, not a pass

// Where the step a->b crosses the gate's plane: the fraction along it; false if it does
// not, or outside the square plus margin.
bool crosses(const GateNed& g, const Vec3& a, const Vec3& b, double* frac) {
    const Vec3 n = g.normal();
    const double da = dot(a - g.c, n), db = dot(b - g.c, n);
    if ((da < 0) == (db < 0) || da == db) return false;
    const double f = da / (da - db);
    const Vec3 x = lerp(a, b, f);
    const double half = g.size / 2 + Race::kMarginM;
    if (std::fabs(dot(x - g.c, g.right())) > half) return false;
    if (std::fabs(x.z - g.c.z) > half) return false;
    *frac = f;
    return true;
}
}  // namespace

void Race::set_gates(const std::vector<GateNed>& gates) {
    gates_ = gates;
    best_s_ = last_s_ = 0;
    laps_ = 0;
    best_path_.clear();
    best_split_.clear();
    restart();
}

void Race::restart() {
    next_ = 0;
    in_lap_ = false;
    path_.clear();
    have_prev_ = false;
    have_delta_ = false;
}

void Race::step(double t, const Vec3& p, std::vector<RaceEvent>* ev) {
    if (have_prev_ && t <= prev_t_) return;
    if (gates_.empty() || !have_prev_ || norm(p - prev_) > kJumpM) {
        have_prev_ = true;
        prev_t_ = t;
        prev_ = p;
        return;
    }
    double f;
    if (crosses(gates_[next_], prev_, p, &f)) {
        const double tc = prev_t_ + (t - prev_t_) * f;
        const int n = (int)gates_.size();
        if (next_ == 0) {
            if (in_lap_) {
                RaceEvent e;
                e.kind = RaceEvent::kLap;
                e.t = tc;
                e.lap_s = tc - lap_t0_;
                e.best = best_s_ <= 0 || e.lap_s < best_s_;
                if (best_s_ > 0) { delta_ = e.lap_s - best_s_; have_delta_ = true; }
                if (e.best) best_split_ = split_;
                last_s_ = e.lap_s;
                laps_++;
                if (e.best) {
                    best_s_ = e.lap_s;
                    path_.push_back({ e.lap_s, lerp(prev_, p, f) });
                    best_path_ = path_;
                }
                ev->push_back(e);
            }
            RaceEvent s;
            s.kind = RaceEvent::kLapStart;
            s.t = tc;
            ev->push_back(s);
            in_lap_ = true;
            lap_t0_ = tc;
            path_.clear();
            split_.assign(n, -1.0);
            split_[0] = 0;
            path_.push_back({ 0, lerp(prev_, p, f) });
        } else {
            RaceEvent e;
            e.kind = RaceEvent::kPass;
            e.gate = next_;
            e.t = tc;
            ev->push_back(e);
            if (in_lap_ && next_ < (int)split_.size()) {
                split_[next_] = tc - lap_t0_;
                if (next_ < (int)best_split_.size() && best_split_[next_] >= 0) {
                    delta_ = split_[next_] - best_split_[next_];
                    have_delta_ = true;
                }
            }
        }
        next_ = (next_ + 1) % n;
    }
    if (in_lap_ && (path_.empty() || t - lap_t0_ - path_.back().t >= kPathStepS))
        path_.push_back({ t - lap_t0_, p });
    prev_t_ = t;
    prev_ = p;
}

bool Race::ghost_at(double t, Vec3* p) const {
    if (!in_lap_ || best_path_.size() < 2) return false;
    const double lt = t - lap_t0_;
    if (lt > best_path_.back().t) return false;
    auto hi = std::upper_bound(best_path_.begin(), best_path_.end(), lt,
                               [](double tt, const Sample& s) { return tt < s.t; });
    if (hi == best_path_.begin()) { *p = hi->p; return true; }
    if (hi == best_path_.end()) { *p = best_path_.back().p; return true; }
    auto lo = hi - 1;
    *p = lerp(lo->p, hi->p, (lt - lo->t) / (hi->t - lo->t));
    return true;
}

}  // namespace ar
