// Plays an AR gates recording (ar/session.hpp's .kar) on a PC: the race as it went, and
// pictures of what the goggles drew.
//
//   ar_replay flight.kar                      the laps and passes, and a status line a second
//   ar_replay flight.kar --shot 30,61.5       also the pictures at 30 s and 61.5 s (PPM, over grey)
//   ar_replay --synth flight.kar              writes a made-up flight (tools/test/ar_synth.hpp) to play
//
//   --hfov 150      the lens's horizontal field of view (fisheye), degrees
//   --tilt 25       the camera's uptilt, degrees
//   --course        north from the GPS course instead of the flight controller's heading
//   --out dir       where the pictures go (default .)
//
// The plates and the race's text are listed, not drawn; the picture is a stand-in sky
// and grass.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ar/session.hpp"
#include "tools/test/ar_synth.hpp"

using namespace ar;

namespace {

struct Image {
    int w, h;
    std::vector<float> rgb;   // 0..1
    Image(int w_, int h_) : w(w_), h(h_), rgb((size_t)w_ * h_ * 3) {
        // a stand-in for the picture: sky over grass
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                float* p = &rgb[((size_t)y * w + x) * 3];
                const bool sky = y < h * 0.45;
                p[0] = sky ? 0.62f : 0.22f; p[1] = sky ? 0.74f : 0.36f; p[2] = sky ? 0.88f : 0.14f;
            }
    }
    // One triangle of the AR mesh: colours premultiplied, over what is there (alpha 0 adds),
    // as the HUD's canvas blends them.
    void tri(const float* a, const float* b, const float* c) {
        const int x0 = std::max(0, (int)std::floor(std::min({ a[0], b[0], c[0] })));
        const int x1 = std::min(w - 1, (int)std::ceil(std::max({ a[0], b[0], c[0] })));
        const int y0 = std::max(0, (int)std::floor(std::min({ a[1], b[1], c[1] })));
        const int y1 = std::min(h - 1, (int)std::ceil(std::max({ a[1], b[1], c[1] })));
        const float d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
        if (std::fabs(d) < 1e-9f) return;
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                const float px = x + 0.5f, py = y + 0.5f;
                const float l0 = ((b[1] - c[1]) * (px - c[0]) + (c[0] - b[0]) * (py - c[1])) / d;
                const float l1 = ((c[1] - a[1]) * (px - c[0]) + (a[0] - c[0]) * (py - c[1])) / d;
                const float l2 = 1 - l0 - l1;
                if (l0 < 0 || l1 < 0 || l2 < 0) continue;
                float* p = &rgb[((size_t)y * w + x) * 3];
                const float al = l0 * a[5] + l1 * b[5] + l2 * c[5];
                for (int i = 0; i < 3; i++) p[i] = std::min(1.0f, l0 * a[2 + i] + l1 * b[2 + i] + l2 * c[2 + i] + p[i] * (1 - al));
            }
    }
    void mesh(const Mesh2D& m) {
        for (size_t i = 0; i + 18 <= m.v.size(); i += 18) tri(&m.v[i], &m.v[i + 6], &m.v[i + 12]);
    }
    bool save(const std::string& path) const {
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) return false;
        std::fprintf(f, "P6\n%d %d\n255\n", w, h);
        for (float v : rgb) std::fputc((int)std::lround(std::min(1.0f, std::max(0.0f, v)) * 255), f);
        return std::fclose(f) == 0;
    }
};

// Writes the synthetic flight as a recording, through a Session that records it.
struct Writer {
    Session& s;
    void gates(const std::vector<GateNed>& g) { s.set_gates(g, 0); }
    void gyro(double t, const Quat& q) { s.gyro(t, q); }
    void fc(double t, double r, double p, double h) { s.fc_attitude(t, r, p, h); }
    void fix(double t, const Vec3& ne, double sp, double c) { s.gps_ned(t, ne, 2, 12, sp, c); }
    void height(double t, double a, double v) { s.height(t, a, v); }
    void frame(double t) { s.frame(t, nullptr); }
};

int usage() {
    std::fprintf(stderr, "usage: ar_replay <flight.kar> [--shot t,t...] [--out dir] [--hfov deg] [--tilt deg] [--course]\n"
                         "       ar_replay --synth <flight.kar>\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    std::string in, out_dir = ".";
    std::vector<double> shots;
    double hfov = 150, tilt = 25;
    bool course = false;
    std::string synth;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        if (a == "--shot") {
            const char* v = next();
            if (!v) return usage();
            for (const char* p = v; *p;) {
                char* e;
                shots.push_back(std::strtod(p, &e));
                if (e == p) return usage();
                p = *e == ',' ? e + 1 : e;
            }
        } else if (a == "--out") { const char* v = next(); if (!v) return usage(); out_dir = v; }
        else if (a == "--hfov") { const char* v = next(); if (!v) return usage(); hfov = std::atof(v); }
        else if (a == "--tilt") { const char* v = next(); if (!v) return usage(); tilt = std::atof(v); }
        else if (a == "--course") course = true;
        else if (a == "--synth") { const char* v = next(); if (!v) return usage(); synth = v; }
        else if (a[0] == '-') return usage();
        else in = a;
    }

    SessionConfig sc;
    sc.lens = Lens::fisheye_hfov(1920, 1080, hfov);
    sc.pose.tilt_deg = tilt;
    sc.pose.heading_from_course = course;

    if (!synth.empty()) {
        FILE* f = std::fopen(synth.c_str(), "w");
        if (!f) { std::perror(synth.c_str()); return 1; }
        ar_synth::Flight fl;
        sc.pose.tilt_deg = fl.tilt;
        Session s;
        s.configure(sc);
        s.record(f);
        Writer w{ s };
        fl.run(w);
        std::fclose(f);
        std::printf("%s: %.0f s, %zu gates, %d laps\n", synth.c_str(), fl.wait_s + fl.fly_s, s.gates().size(), s.race().laps());
        return 0;
    }
    if (in.empty()) return usage();

    FILE* f = std::fopen(in.c_str(), "r");
    if (!f) { std::perror(in.c_str()); return 1; }
    Session s;
    s.configure(sc);
    char line[512];
    size_t shot = 0, frames = 0, bad = 0;
    double next_status = 0, ft;
    std::sort(shots.begin(), shots.end());
    while (std::fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        ft = -1;
        if (!s.play(line, &ft)) { bad++; continue; }
        if (ft < 0) continue;
        frames++;
        const bool want = shot < shots.size() && ft >= shots[shot];
        Scene scene;
        s.frame(ft, want ? &scene : nullptr);
        for (const RaceEvent& e : s.events()) {
            if (e.kind == RaceEvent::kLapStart) std::printf("%8.2f  lap start\n", e.t);
            else if (e.kind == RaceEvent::kPass) std::printf("%8.2f  gate %d\n", e.t, e.gate + 1);
            else std::printf("%8.2f  lap %s%s\n", e.t, format_time(e.lap_s).c_str(), e.best ? "  best" : "");
        }
        if (ft >= next_status) {
            const Pose p = s.pose(ft);
            const Vec3 fw = p.forward();
            const double look = std::fmod(std::atan2(fw.y, fw.x) / kDeg + 360, 360);
            std::printf("%8.2f  %s%s%s  looking %3.0f  at %.1f %.1f up %.1f\n", ft, p.att ? "att" : "---",
                        p.north ? "+north" : "", p.pos ? " pos" : " ---", p.att ? look : 0.0,
                        p.p.x, p.p.y, -p.p.z);
            next_status = std::floor(ft) + 1;
        }
        if (want) {
            Image img(sc.lens.w, sc.lens.h);
            img.mesh(scene.mesh);
            char name[64];
            std::snprintf(name, sizeof(name), "/ar_%07.2f.ppm", ft);
            const std::string path = out_dir + name;
            std::printf("%8.2f  picture %s: %d vertices", ft, path.c_str(), scene.mesh.vertices());
            for (const Plate& p : scene.plates) std::printf("  [gate %d at %.0f,%.0f]", p.number, p.x, p.y);
            const RaceText& r = scene.race;
            if (r.show)
                std::printf("  [%s | best %s | gate %d/%d %.0f m%s%s]", r.in_lap ? format_time(r.lap_s).c_str() : "gate 1 to start",
                            r.best_s > 0 ? format_time(r.best_s).c_str() : "-", r.gate, r.gates, r.dist_m,
                            r.flash.empty() ? "" : " | ", r.flash.c_str());
            std::printf("\n");
            if (!img.save(path)) std::perror(path.c_str());
            while (shot < shots.size() && shots[shot] <= ft) shot++;
        }
    }
    std::fclose(f);
    std::printf("%zu pictures, %d laps, best %s%s\n", frames, s.race().laps(),
                s.race().has_best() ? format_time(s.race().best()).c_str() : "-",
                bad ? (", " + std::to_string(bad) + " lines not read").c_str() : "");
    return 0;
}
