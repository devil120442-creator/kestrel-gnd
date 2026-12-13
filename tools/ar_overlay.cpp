// The AR gates drawn onto a recorded DVR video, as the goggles would have drawn them, with
// two references that show how right they are: a virtual horizon, which should lie on the
// real one, and a marker on the ground where the first GPS fix was (the take-off), which
// should sit on that spot whenever it is in view.
//
// Raw RGB frames in and out, so ffmpeg decodes and encodes:
//
//   ffmpeg -i dvr.mp4 -vf scale=960:540 -f rawvideo -pix_fmt rgb24 - |
//     ar_overlay --kar flight.kar --t0 34.306 --size 960x540 [--fov 134] [--tilt 23] |
//     ffmpeg -f rawvideo -pix_fmt rgb24 -s 960x540 -r 60 -i - -c:v libx264 out.mp4
//
//   --t0     the air time (the .kar's clock) of the video's first frame: from the picture's
//            pan against the gyro (a camera recording lines up to a few ms)
//   --fps    the video's frame rate (60)
//   --fov    the lens's horizontal field of view, degrees (the goggles' ar_fov_deg)
//   --tilt   the camera's uptilt, degrees (imu_cam_tilt_deg)
//   --sign   1 for a .kar recorded before Betaflight's pitch sign was turned (9ab3fe29)
//   --log f  a line per frame: time, pose flags, the camera's heading and pitch
//   --north-tau s  without a compass, how long north's readings are remembered (PoseConfig)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ar/session.hpp"

using namespace ar;

namespace {

struct Frame {
    int w, h;
    std::vector<uint8_t> px;
    void blend(int x, int y, float r, float g, float b, float a) {   // straight alpha over
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        uint8_t* p = &px[((size_t)y * w + x) * 3];
        p[0] = (uint8_t)std::lround(p[0] + (r * 255 - p[0]) * a);
        p[1] = (uint8_t)std::lround(p[1] + (g * 255 - p[1]) * a);
        p[2] = (uint8_t)std::lround(p[2] + (b * 255 - p[2]) * a);
    }
    void dot(float cx, float cy, float rad, float r, float g, float b, float a) {
        const int x0 = (int)std::floor(cx - rad), x1 = (int)std::ceil(cx + rad);
        const int y0 = (int)std::floor(cy - rad), y1 = (int)std::ceil(cy + rad);
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= rad * rad) blend(x, y, r, g, b, a);
    }
    void line(float x0, float y0, float x1, float y1, float width, float r, float g, float b, float a) {
        const float len = std::hypot(x1 - x0, y1 - y0);
        const int n = std::max(1, (int)(len / std::max(0.5f, width * 0.5f)));
        for (int i = 0; i <= n; i++) dot(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, width * 0.5f, r, g, b, a);
    }
    // One triangle of the goggles' mesh: premultiplied colour, alpha 0 adds light.
    void tri(const float* A, const float* B, const float* C) {
        const int x0 = std::max(0, (int)std::floor(std::min({ A[0], B[0], C[0] })));
        const int x1 = std::min(w - 1, (int)std::ceil(std::max({ A[0], B[0], C[0] })));
        const int y0 = std::max(0, (int)std::floor(std::min({ A[1], B[1], C[1] })));
        const int y1 = std::min(h - 1, (int)std::ceil(std::max({ A[1], B[1], C[1] })));
        const float d = (B[1] - C[1]) * (A[0] - C[0]) + (C[0] - B[0]) * (A[1] - C[1]);
        if (std::fabs(d) < 1e-9f) return;
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                const float px_ = x + 0.5f, py = y + 0.5f;
                const float l0 = ((B[1] - C[1]) * (px_ - C[0]) + (C[0] - B[0]) * (py - C[1])) / d;
                const float l1 = ((C[1] - A[1]) * (px_ - C[0]) + (A[0] - C[0]) * (py - C[1])) / d;
                const float l2 = 1 - l0 - l1;
                if (l0 < 0 || l1 < 0 || l2 < 0) continue;
                uint8_t* p = &px[((size_t)y * w + x) * 3];
                const float al = l0 * A[5] + l1 * B[5] + l2 * C[5];
                for (int i = 0; i < 3; i++) {
                    const float v = (l0 * A[2 + i] + l1 * B[2 + i] + l2 * C[2 + i]) + p[i] / 255.0f * (1 - al);
                    p[i] = (uint8_t)std::lround(std::min(1.0f, std::max(0.0f, v)) * 255);
                }
            }
    }
};

// A world polyline through the lens into the frame (s: the frame's pixels per lens pixel).
void world_line(Frame& f, const Lens& lens, const Pose& pose, const std::vector<Vec3>& pts, bool directions,
                float s, float width, float r, float g, float b, float a) {
    bool have = false;
    double pu = 0, pv = 0;
    for (const Vec3& w : pts) {
        const Vec3 c = rotate(motion::qconj(pose.q), directions ? w : w - pose.p);
        double u, v;
        if (norm(c) < 0.3 || !lens.project(c, &u, &v)) { have = false; continue; }
        if (have && std::hypot(u - pu, v - pv) < lens.w * 0.5)
            f.line((float)pu * s, (float)pv * s, (float)u * s, (float)v * s, width, r, g, b, a);
        pu = u; pv = v; have = true;
    }
}

double line_time(const char* l) {   // a .kar line's time; -1 for a course line (no time)
    double t;
    if (l[0] == 'K' && l[1] == ' ') return -1;
    const char* p = l;
    while (*p && *p != ' ') p++;
    return std::sscanf(p, "%lf", &t) == 1 ? t : -1;
}

int usage() {
    std::fprintf(stderr, "usage: ar_overlay --kar f.kar --t0 SECONDS --size WxH [--fps 60] [--fov 126] [--tilt 25] [--sign 0|1] [--log file]\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    std::string kar, log;
    double t0 = -1, fps = 60, fov = 126, tilt = 25;
    int W = 0, H = 0;
    bool flip_pitch = false;
    double north_tau = -1;
    for (int i = 1; i < argc; i++) {   // each option takes a value: i moves past it at the end
        const std::string a = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
        if (!v) return usage();
        if (a == "--kar") kar = v;
        else if (a == "--t0") t0 = std::atof(v);
        else if (a == "--fps") fps = std::atof(v);
        else if (a == "--fov") fov = std::atof(v);
        else if (a == "--tilt") tilt = std::atof(v);
        else if (a == "--sign") flip_pitch = std::atoi(v) != 0;
        else if (a == "--north-tau") north_tau = std::atof(v);
        else if (a == "--log") log = v;
        else if (a == "--size") { if (std::sscanf(v, "%dx%d", &W, &H) != 2) return usage(); }
        else return usage();
        i++;
    }
    if (kar.empty() || t0 < 0 || W <= 0 || H <= 0) return usage();
    FILE* in = std::fopen(kar.c_str(), "r");
    if (!in) { std::perror(kar.c_str()); return 1; }
    FILE* lf = log.empty() ? nullptr : std::fopen(log.c_str(), "w");

    SessionConfig sc;
    sc.lens = Lens::fisheye_hfov(1920, 1080, fov);   // the goggles' scene is in the picture's pixels
    sc.pose.tilt_deg = tilt;
    if (north_tau > 0) sc.pose.tau_course_s = north_tau;
    Session s;
    s.configure(sc);
    const float scale = (float)W / 1920.0f;

    // The horizon all round, the take-off marker: a ring on the ground and a 3 m post.
    std::vector<Vec3> horizon, ring, post;
    for (int k = 0; k <= 360; k += 2) horizon.push_back({ std::cos(k * kDeg), std::sin(k * kDeg), 0 });
    for (int k = 0; k <= 36; k++) ring.push_back({ 1.5 * std::cos(k * 10 * kDeg), 1.5 * std::sin(k * 10 * kDeg), 0 });
    for (int k = 0; k <= 6; k++) post.push_back({ 0, 0, -0.5 * k });

    Frame f{ W, H, std::vector<uint8_t>((size_t)W * H * 3) };
    char line[512];
    bool pending = false;
    int n = 0;
    Scene scene;
    while (std::fread(f.px.data(), 1, f.px.size(), stdin) == f.px.size()) {
        const double t = t0 + n / fps;
        // The recording up to this picture.
        for (;;) {
            if (!pending) {
                if (!std::fgets(line, sizeof(line), in)) break;
                if (flip_pitch && line[0] == 'A') {   // an older recording: Betaflight's pitch as sent
                    double tt, r, p, hd;
                    if (std::sscanf(line + 1, "%lf %lf %lf %lf", &tt, &r, &p, &hd) == 4)
                        std::snprintf(line, sizeof(line), "A %.4f %.1f %.1f %.1f\n", tt, r, -p, hd);
                }
                pending = true;
            }
            const double lt = line_time(line);
            if (lt > t) break;
            pending = false;
            double ft = -1;
            s.play(line, &ft);   // its own frame lines are not drawn: this video's are
        }
        s.frame(t, &scene);
        const Pose p = s.pose(t);
        // The goggles' gates (their mesh, scaled into this frame).
        for (size_t i = 0; i + 18 <= scene.mesh.v.size(); i += 18) {
            float tri[18];
            for (int k = 0; k < 3; k++) {
                const float* v = &scene.mesh.v[i + k * 6];
                tri[k * 6] = v[0] * scale; tri[k * 6 + 1] = v[1] * scale;
                for (int c = 2; c < 6; c++) tri[k * 6 + c] = v[c];
            }
            f.tri(tri, tri + 6, tri + 12);
        }
        if (p.att) world_line(f, sc.lens, p, horizon, true, scale, 2.0f, 1.0f, 0.9f, 0.1f, 0.85f);
        if (p.att && p.pos && p.north) {
            world_line(f, sc.lens, p, ring, false, scale, 3.0f, 1.0f, 0.2f, 1.0f, 0.95f);
            world_line(f, sc.lens, p, post, false, scale, 3.0f, 1.0f, 0.2f, 1.0f, 0.95f);
        }
        if (lf && p.att) {
            const Vec3 fw = p.forward();
            std::fprintf(lf, "%d %.4f att %d north %d pos %d still %d heading %.1f pitch %.1f at %.1f %.1f %.1f\n", n, t, p.att, p.north,
                         p.pos, p.still, std::fmod(std::atan2(fw.y, fw.x) / kDeg + 360, 360),
                         std::asin(std::max(-1.0, std::min(1.0, -fw.z))) / kDeg, p.p.x, p.p.y, -p.p.z);
        }
        std::fwrite(f.px.data(), 1, f.px.size(), stdout);
        n++;
    }
    if (lf) std::fclose(lf);
    std::fprintf(stderr, "ar_overlay: %d frames, air %.2f to %.2f s\n", n, t0, t0 + n / fps);
    return 0;
}
