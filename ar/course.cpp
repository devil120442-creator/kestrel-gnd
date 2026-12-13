#include "ar/course.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace ar {

bool load_course(const std::string& path, std::vector<Gate>* gates) {
    gates->clear();
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return false;
    char line[256];
    while (std::fgets(line, sizeof(line), f) && (int)gates->size() < kMaxGates) {
        if (char* hash = std::strchr(line, '#')) *hash = 0;
        Gate g;
        const int n = std::sscanf(line, "%lf %lf %lf %lf %lf", &g.lat, &g.lon, &g.height, &g.heading, &g.size);
        if (n < 4) continue;
        if (n < 5 || g.size <= 0) g.size = 6;
        if (g.lat < -90 || g.lat > 90 || g.lon < -180 || g.lon > 180) continue;
        gates->push_back(g);
    }
    std::fclose(f);
    return true;
}

bool save_course(const std::string& path, const std::vector<Gate>& gates, const std::string& header) {
    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return false;
    std::fputs(header.c_str(), f);
    std::fprintf(f, "# lat lon height heading size (degrees, metres)\n");
    for (const Gate& g : gates)
        std::fprintf(f, "%.8f %.8f %.1f %.1f %.1f\n", g.lat, g.lon, g.height, g.heading, g.size);
    const bool ok = std::fflush(f) == 0 && fsync(fileno(f)) == 0;
    std::fclose(f);
    if (!ok) { std::remove(tmp.c_str()); return false; }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

GateNed to_ned(const Geo& geo, const Gate& g) {
    GateNed n;
    n.c = geo.to_ned(g.lat, g.lon, std::max(g.height, min_gate_centre(g.size)));
    n.heading = g.heading;
    n.size = g.size;
    return n;
}

Gate to_gate(const Geo& geo, const GateNed& n) {
    Gate g;
    geo.to_latlon(n.c, &g.lat, &g.lon);
    g.height = -n.c.z;
    g.heading = n.heading;
    g.size = n.size;
    return g;
}

bool drop_gate(const Pose& pose, double dist_m, double size_m, int n_gates, GateNed* out, const char** why) {
    if (n_gates >= kMaxGates) { *why = "course full"; return false; }
    if (!pose.pos) { *why = "no GPS"; return false; }
    // Here (0 m) needs no heading: the gate faces the way the aircraft is going (the course
    // turns it along itself when finished). Ahead needs north to know where ahead is.
    Vec3 dir{ 1, 0, 0 };
    if (pose.att && pose.north) {
        const Vec3 fw = pose.forward();
        const double h = std::hypot(fw.x, fw.y);
        if (h < 0.3) { *why = "camera straight up or down"; return false; }
        dir = { fw.x / h, fw.y / h, 0 };
    } else if (dist_m > 0) {
        *why = "no heading";
        return false;
    } else if (std::hypot(pose.v.x, pose.v.y) > 1.0) {
        const double h = std::hypot(pose.v.x, pose.v.y);
        dir = { pose.v.x / h, pose.v.y / h, 0 };
    }
    const double height = std::max(-pose.p.z, min_gate_centre(size_m));
    if (height + size_m / 2 > kMaxGateTopM) { *why = "above 120 m"; return false; }
    double hd = std::atan2(dir.y, dir.x) / kDeg;
    if (hd < 0) hd += 360;
    out->c = { pose.p.x + dir.x * dist_m, pose.p.y + dir.y * dist_m, -height };
    out->heading = hd;
    out->size = size_m;
    return true;
}

}  // namespace ar
