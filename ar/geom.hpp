#pragma once
// The AR gates' geometry: vectors in the world's axes (NED: x north, y east, z down,
// metres from the first GPS fix), rotations, and latitude/longitude to metres.
#include <cmath>

#include "motion/quat.hpp"

namespace ar {

using motion::Quat;

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

struct Vec3 {
    double x = 0, y = 0, z = 0;
};
inline Vec3 operator+(const Vec3& a, const Vec3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec3 operator*(const Vec3& a, double k) { return { a.x * k, a.y * k, a.z * k }; }
inline double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double norm(const Vec3& a) { return std::sqrt(dot(a, a)); }
inline Vec3 lerp(const Vec3& a, const Vec3& b, double f) { return a + (b - a) * f; }

// v turned by q (q * v * q^-1).
inline Vec3 rotate(const Quat& q, const Vec3& v) {
    double m[9];
    motion::qmat(q, m);
    return { m[0] * v.x + m[1] * v.y + m[2] * v.z,
             m[3] * v.x + m[4] * v.y + m[5] * v.z,
             m[6] * v.x + m[7] * v.y + m[8] * v.z };
}

// A rotation of `a` radians about the unit axis (x, y, z).
inline Quat axis_angle(double x, double y, double z, double a) {
    const double s = std::sin(a * 0.5);
    return { std::cos(a * 0.5), x * s, y * s, z * s };
}

// The rotation of a row-major 3x3 matrix.
inline Quat from_matrix(const double m[9]) {
    Quat q;
    const double tr = m[0] + m[4] + m[8];
    if (tr > 0) {
        const double s = std::sqrt(tr + 1.0) * 2;
        q = { 0.25 * s, (m[7] - m[5]) / s, (m[2] - m[6]) / s, (m[3] - m[1]) / s };
    } else if (m[0] > m[4] && m[0] > m[8]) {
        const double s = std::sqrt(1.0 + m[0] - m[4] - m[8]) * 2;
        q = { (m[7] - m[5]) / s, 0.25 * s, (m[1] + m[3]) / s, (m[2] + m[6]) / s };
    } else if (m[4] > m[8]) {
        const double s = std::sqrt(1.0 + m[4] - m[0] - m[8]) * 2;
        q = { (m[2] - m[6]) / s, (m[1] + m[3]) / s, 0.25 * s, (m[5] + m[7]) / s };
    } else {
        const double s = std::sqrt(1.0 + m[8] - m[0] - m[4]) * 2;
        q = { (m[3] - m[1]) / s, (m[2] + m[6]) / s, (m[5] + m[7]) / s, 0.25 * s };
    }
    return motion::qnorm(q);
}

// The aircraft in the world, from its attitude (degrees, Betaflight's and the aerospace
// convention: roll right side down, pitch nose up, heading clockwise from north): the
// rotation world-from-body, body axes x forward, y right, z down.
inline Quat from_euler(double roll_deg, double pitch_deg, double heading_deg) {
    using motion::qmul;
    return qmul(axis_angle(0, 0, 1, heading_deg * kDeg),
                qmul(axis_angle(0, 1, 0, pitch_deg * kDeg), axis_angle(1, 0, 0, roll_deg * kDeg)));
}

// The heading (degrees, 0-360) of the x axis of a world-from-body rotation: where its nose
// points, seen from above.
inline double heading_of(const Quat& q) {
    double m[9];
    motion::qmat(q, m);
    const double h = std::atan2(m[3], m[0]) / kDeg;
    return h < 0 ? h + 360.0 : h;
}

// The camera on the airframe: body-from-camera, the camera's axes as the picture's
// (x right, y down, z out of the lens), tilted up by tilt_deg.
inline Quat camera_mount(double tilt_deg) {
    const double a = tilt_deg * kDeg, c = std::cos(a), s = std::sin(a);
    // columns: the camera's x, y and z in the body's axes
    const double m[9] = { 0, s,  c,
                          1, 0,  0,
                          0, c, -s };
    return from_matrix(m);
}

// a - b, degrees, wrapped to -180..180.
inline double angle_diff(double a, double b) {
    double d = std::fmod(a - b, 360.0);
    if (d > 180) d -= 360;
    if (d < -180) d += 360;
    return d;
}

// Latitude and longitude (degrees) to metres north and east of an origin and back: flat
// over the few kilometres a course spans (under a centimetre in a kilometre).
class Geo {
public:
    void set_origin(double lat, double lon) {
        lat0_ = lat;
        lon0_ = lon;
        k_lon_ = kEarth * kDeg * std::cos(lat * kDeg);
        set_ = true;
    }
    bool has_origin() const { return set_; }
    Vec3 to_ned(double lat, double lon, double height_m) const {
        return { (lat - lat0_) * kEarth * kDeg, (lon - lon0_) * k_lon_, -height_m };
    }
    void to_latlon(const Vec3& p, double* lat, double* lon) const {
        *lat = lat0_ + p.x / (kEarth * kDeg);
        *lon = lon0_ + p.y / k_lon_;
    }

private:
    static constexpr double kEarth = 6371000.0;
    double lat0_ = 0, lon0_ = 0, k_lon_ = 1;
    bool set_ = false;
};

}  // namespace ar
