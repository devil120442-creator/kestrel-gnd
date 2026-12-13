#pragma once
// A made-up flight for the AR gates (ar/), with the truth beside it: five gates on a
// 40 m ring, 10 m up; the aircraft sits before gate 1 for a few seconds, then flies the
// ring at 10 m/s, banked into the turn, its nose and camera wobbling.
//
// What the goggles would receive, as they would receive it: the camera's gyro at 200 a
// second (from an arbitrary start, and drifting 0.06 degrees a second, as a real one did), the flight
// controller's attitude 5 a second (60 ms late, heading in whole degrees), GPS 10 a
// second (150 ms late, 30 cm of noise), height 6 a second, a picture 60 a second.
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "ar/course.hpp"
#include "ar/pose.hpp"

namespace ar_synth {

using namespace ar;

// The tests' own random numbers: the same on every machine (std::rand is not: glibc's and
// macOS's differ, and a check near its limit passed on one and not the other).
inline uint32_t& rnd_state() { static uint32_t s = 1; return s; }
inline void rnd_seed(unsigned s) { rnd_state() = s ? s : 1; }
inline int rnd() {
    uint32_t& x = rnd_state();
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return (int)(x >> 1);
}
constexpr int kRndMax = 0x7fffffff;

struct Flight {
    double radius = 40, speed = 10, alt = 10, tilt = 25;
    double start_deg = -30;          // where it waits, on the ring (gate 1 is at 0)
    double wait_s = 4, fly_s = 80;
    double fc_heading_error = 0;     // added to the FC's heading (a compass that is off)
    int n_gates = 5;
    double gate_size = 6;
    unsigned seed = 1;

    double omega() const { return speed / radius; }
    double phi(double t) const {     // angle on the ring, radians (increasing: clockwise from above)
        return start_deg * kDeg + (t > wait_s ? omega() * (t - wait_s) : 0);
    }
    bool flying(double t) const { return t > wait_s; }

    std::vector<GateNed> gates() const {
        std::vector<GateNed> g;
        for (int i = 0; i < n_gates; i++) {
            const double a = 2 * kPi * i / n_gates;
            GateNed x;
            x.c = { radius * std::cos(a), radius * std::sin(a), -alt };
            x.heading = std::fmod(a / kDeg + 90 + 360, 360);
            x.size = gate_size;
            g.push_back(x);
        }
        return g;
    }

    void attitude(double t, double* roll, double* pitch, double* heading) const {
        const double hd = phi(t) / kDeg + 90;
        const double bank = std::atan(speed * speed / (radius * 9.81)) / kDeg;
        const bool f = flying(t);
        *roll = f ? bank + 4 * std::sin(1.7 * t) : 0;
        *pitch = f ? -15 + 5 * std::sin(3.1 * t) : 0;
        *heading = std::fmod(hd + (f ? 8 * std::sin(2.3 * t) : 0) + 720, 360);
    }

    Pose truth(double t) const {
        Pose p;
        double r, pi, h;
        attitude(t, &r, &pi, &h);
        p.q = motion::qmul(from_euler(r, pi, h), camera_mount(tilt));
        const double a = phi(t);
        p.p = { radius * std::cos(a), radius * std::sin(a), -alt };
        const double v = flying(t) ? speed : 0;
        p.v = { -v * std::sin(a), v * std::cos(a), 0 };
        p.att = p.pos = p.north = true;
        return p;
    }

    // Feeds sink in time order: gates(list), gyro(t,q), fc(t,r,p,h), fix(t,ne,speed,course),
    // height(t,alt,vario), frame(t).
    template <class Sink>
    void run(Sink& s) const {
        rnd_seed(seed);
        auto noise = [](double a) { return a * (2.0 * rnd() / kRndMax - 1.0); };
        s.gates(gates());
        // The gyro's start: an arbitrary turn away from the world.
        const Quat c0 = motion::qnorm(Quat{ 0.6, 0.3, -0.5, 0.55 });
        // rad/s, camera axes: about what the first real flight's gyro drifted (its bias learned
        // at rest: under 1 degree a flight in level), with some to spare
        const double drift[3] = { 0.06 * kDeg, -0.04 * kDeg, 0.05 * kDeg };
        const double end = wait_s + fly_s;
        const double dt = 0.005;
        int k = 0;
        Quat qg = motion::qmul(motion::qconj(c0), truth(0).q), prev = truth(0).q;
        for (double t = 0; t <= end + 1e-9; t = ++k * dt) {
            const Pose tr = truth(t);
            // Integrated as the gyro does: each step's turn, in the camera's axes, plus the bias.
            double w[3];
            motion::qlog(motion::qmul(motion::qconj(prev), tr.q), w);
            for (int i = 0; i < 3; i++) w[i] += drift[i] * (k ? dt : 0);
            qg = motion::qnorm(motion::qmul(qg, motion::qexp(w)));
            prev = tr.q;
            s.gyro(t, qg);
            if (k % 40 == 0) {                         // 5 a second
                double r, p, h;
                attitude(t, &r, &p, &h);
                s.fc(t + 0.03, std::round(r * 10) / 10, std::round(p * 10) / 10,
                     std::fmod(std::round(h + fc_heading_error) + 360, 360));
            }
            if (k % 20 == 7) {                         // 10 a second
                const double sp = norm(tr.v);
                double course = std::atan2(tr.v.y, tr.v.x) / kDeg;
                if (course < 0) course += 360;
                s.fix(t + 0.15, Vec3{ tr.p.x + noise(0.3), tr.p.y + noise(0.3), 0 }, sp, sp > 0.1 ? course : 0);
            }
            if (k % 33 == 3) s.height(t + 0.06, alt + noise(0.1), 0);
            if (k % 3 == 1 && t > 0.1) s.frame(t);   // ~67 a second, at its capture time
        }
    }
};

}  // namespace ar_synth
