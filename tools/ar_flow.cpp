// The direction of travel from a recorded video, picture pair by picture pair (ar/flow), as
// .kar lines the pose can be replayed with:
//
//   ffmpeg -i screen.mp4 -vf scale=960:540:flags=area -f rawvideo -pix_fmt rgb24 - |
//     ar_flow --kar flight.kar --t0 30.31 --size 960x540 [--fps 60] [--step 1] [--fov 134] [--hud] > travel.txt
//
//   --t0    the air time (the .kar's clock) of the video's first frame
//   --step  pictures between the two of a pair
//   --hud   a goggles' screen recording: the HUD's panels, the goggles' edges, the aircraft's
//           arm and anything drawn in the AR's colours are not the world, and are masked
//
// Each line is a .kar's D line (ar/session.hpp): the direction in the first picture's camera
// axes, the points agreeing, how far they moved (degrees). The turn between the two
// pictures starts from the .kar's gyro.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ar/flow.hpp"

using namespace ar;

int main(int argc, char** argv) {
    std::string kar;
    double t0 = 0, fps = 60, fov = 134;
    int w = 960, h = 540, step = 1;
    bool hud = false, points = false;
    FlowConfig fc;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : "";
        if (a == "--kar") { kar = v; i++; }
        else if (a == "--t0") { t0 = atof(v); i++; }
        else if (a == "--fps") { fps = atof(v); i++; }
        else if (a == "--fov") { fov = atof(v); i++; }
        else if (a == "--step") { step = atoi(v); i++; }
        else if (a == "--corners") { fc.max_corners = atoi(v); i++; }
        else if (a == "--win") { fc.win = atoi(v); i++; }
        else if (a == "--levels") { fc.levels = atoi(v); i++; }
        else if (a == "--iters") { fc.iters = atoi(v); i++; }
        else if (a == "--back") { fc.back_px = atof(v); i++; }
        else if (a == "--mindist") { fc.min_dist = atoi(v); i++; }
        else if (a == "--size") { std::sscanf(v, "%dx%d", &w, &h); i++; }
        else if (a == "--hud") hud = true;
        else if (a == "--points") points = true;
    }
    // The gyro, from the recording.
    struct G { double t; Quat q; };
    std::vector<G> g;
    if (FILE* f = std::fopen(kar.c_str(), "r")) {
        char l[512];
        double t, a, b, c, d;
        while (std::fgets(l, sizeof l, f))
            if (l[0] == 'G' && std::sscanf(l + 1, "%lf %lf %lf %lf %lf", &t, &a, &b, &c, &d) == 5) {
                if (!g.empty() && t <= g.back().t) { if (t < g.back().t - 1) g.clear(); else continue; }
                g.push_back({ t, Quat{ a, b, c, d } });
            }
        std::fclose(f);
    }
    auto gyro = [&](double t, Quat* q) {
        if (g.size() < 2 || t < g.front().t || t > g.back().t) return false;
        size_t lo = 0, hi = g.size() - 1;
        while (hi - lo > 1) { const size_t m = (lo + hi) / 2; (g[m].t <= t ? lo : hi) = m; }
        if (g[hi].t - g[lo].t > 0.25) return false;
        *q = motion::qslerp(g[lo].q, g[hi].q, (t - g[lo].t) / (g[hi].t - g[lo].t));
        return true;
    };
    const Lens lens = Lens::fisheye_hfov(w, h, fov);
    const double sx = w / 960.0;
    std::vector<uint8_t> stat((size_t)w * h, 1);
    if (hud) {
        auto rect = [&](int y0, int y1, int x0, int x1) {
            for (int y = std::max(0, (int)(y0 * sx)); y < std::min(h, (int)(y1 * sx)); y++)
                for (int x = std::max(0, (int)(x0 * sx)); x < std::min(w, (int)(x1 * sx)); x++) stat[(size_t)y * w + x] = 0;
        };
        rect(372, 540, 0, 245);  rect(372, 540, 715, 960);     // the HUD's panels
        rect(55, 108, 362, 598); rect(55, 108, 805, 942);      // the lap boxes
        rect(0, 540, 0, 28);     rect(0, 540, 932, 960);       // the goggles' edges
        rect(0, 6, 0, 960);      rect(534, 540, 0, 960);
        rect(300, 540, 800, 960);                              // the aircraft's arm
    }
    std::vector<uint8_t> rgb((size_t)w * h * 3), grey((size_t)w * h), mask((size_t)w * h), ov((size_t)w * h);
    std::vector<std::vector<uint8_t>> greys, masks;   // the last `step` pictures
    FlowTracker tr;
    tr.configure(fc);
    const int rad = std::max(1, (int)std::lround(7 * sx));
    std::vector<TrackedPoint> pairs;
    for (long k = 0; std::fread(rgb.data(), 1, rgb.size(), stdin) == rgb.size(); k++) {
        for (size_t i = 0; i < grey.size(); i++) {
            const int r = rgb[i * 3], gg = rgb[i * 3 + 1], b = rgb[i * 3 + 2];
            grey[i] = (uint8_t)((r * 77 + gg * 150 + b * 29) >> 8);
            ov[i] = hud && ((gg - b > 70 && gg > 120) || (std::min(gg, b) - r > 60 && gg > 110) || (r - std::max(gg, b) > 80));
        }
        mask = stat;
        if (hud) {
            // the AR's colours, and rad pixels round them (rows then columns)
            std::vector<uint8_t> t1((size_t)w * h, 0);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    if (ov[(size_t)y * w + x])
                        for (int i = std::max(0, x - rad); i <= std::min(w - 1, x + rad); i++) t1[(size_t)y * w + i] = 1;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    if (t1[(size_t)y * w + x])
                        for (int j = std::max(0, y - rad); j <= std::min(h - 1, y + rad); j++) mask[(size_t)j * w + x] = 0;
        }
        greys.push_back(grey);
        masks.push_back(mask);
        if ((int)greys.size() <= step) continue;
        // the pair (k - step, k)
        const double ta = t0 + (k - step) / fps, tb = t0 + k / fps;
        Quat qa, qb;
        const bool have = gyro(ta, &qa) && gyro(tb, &qb);
        const Quat turn0 = have ? motion::qmul(motion::qconj(qa), qb) : Quat();
        tr.reset();
        tr.step(greys.front().data(), masks.front().data(), w, h, &pairs);
        const bool ok = tr.step(grey.data(), mask.data(), w, h, &pairs, [&](float x, float y, float* gx, float* gy) {
            return have && turned_pixel(lens, turn0, x, y, gx, gy);
        });
        greys.erase(greys.begin());
        masks.erase(masks.begin());
        if (!ok || !have) continue;
        TravelFit fit;
        if (!fit_travel(lens, pairs, turn0, &fit)) continue;
        std::printf("D %.4f %.4f %.5f %.5f %.5f %d %.3f %zu %.3f %.2f\n", ta, tb, fit.dir.x, fit.dir.y, fit.dir.z, fit.used,
                    fit.parallax90_px / lens.f / kDeg, pairs.size(), fit.rms_px, fit.sd_deg);
        if (points) {   // the turn as fitted, and each point (pixels of the two pictures)
            std::printf("T %.4f %.6f %.6f %.6f %.6f\n", ta, fit.turn.w, fit.turn.x, fit.turn.y, fit.turn.z);
            for (const TrackedPoint& p : pairs) std::printf("p %.2f %.2f %.2f %.2f\n", p.x0, p.y0, p.x1, p.y1);
        }
    }
    return 0;
}
