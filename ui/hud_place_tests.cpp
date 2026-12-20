// Where the HUD sits (ui/hud_place.hpp): the frame HUD Height and HUD Inset
// make, and the canopy's frame against it (ui/canopy.hpp), which both HUD
// engines lay their panels out in.
#include "ui/canopy.hpp"
#include "ui/hud_place.hpp"
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace {
void check(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
    std::printf("ok: %s\n", why.c_str());
}
bool near(float a, float b, float within = 0.01f) { return std::fabs(a - b) <= within; }
}  // namespace

int main() {
    try {
        using namespace hud_place;
        {   // The settings' ranges.
            check(valid_inset(0) && valid_inset(20) && !valid_inset(-2) && !valid_inset(22) && !valid_inset(3),
                  "Inset 0..20 in steps of 2");
            check(valid_height(-20) && valid_height(0) && valid_height(20) && !valid_height(22) && !valid_height(-1),
                  "Height -20..20 in steps of 2");
            check(Placement{}.none() && !Placement{2, 0}.none() && !Placement{0, -2}.none(), "None by default");
        }
        {   // The frame, in pixels.
            const Rect none = pixels(1920, 1080, {});
            check(none.x0 == 0 && none.y0 == 0 && none.x1 == 1920 && none.y1 == 1080, "None: the screen itself");
            const Rect in = pixels(1920, 1080, {10, 0});
            check(near(in.x0, 192) && near(in.x1, 1728) && near(in.y0, 108) && near(in.y1, 972),
                  "Inset 10%: a tenth of the width in from each side, of the height from top and bottom");
            const Rect up = pixels(1920, 1080, {0, 10});
            check(near(up.y1, 972) && up.y0 == 0 && up.x0 == 0 && up.x1 == 1920,
                  "Up 10%: the bottom rises a tenth of the height, the top stays on the screen");
            const Rect down = pixels(1280, 720, {0, -10});
            check(near(down.y0, 72) && down.y1 == 720, "Down 10% (720p): the top comes down, the bottom stays");
            const Rect both = pixels(1920, 1080, {10, 4});
            check(near(both.y0, 1080 * 0.06f) && near(both.y1, 1080 * 0.86f) && near(both.x0, 192),
                  "Inset 10%, up 4%: the top 6% down, the bottom 14% up");
            const Rect most = pixels(1920, 1080, {20, 20});
            check(most.y0 == 0 && near(most.y1, 1080 * 0.60f), "The most of both: top at the screen's, bottom 40% up");
            check(dy_bottom(1080, {0, 10}) == -108.0f && dy_top(1080, {10, 0}) == 108.0f &&
                  dx_left(1920, {10, 0}) == 192.0f && dx_right(1920, {10, 0}) == -192.0f, "What each edge moves by");
        }
        {   // The frame in the GLES OSD's frustum units: the same edges.
            const float fw = 2.35f, fh = 1.33f;
            const World none = world(fw, fh, {});
            check(none.left == -fw && none.right == fw && none.bottom == -fh && none.top == fh, "World, none: the frustum");
            const World w = world(fw, fh, {10, 4});
            check(near(w.left, -fw * 0.8f, 1e-5f) && near(w.right, fw * 0.8f, 1e-5f) && near(w.bottom, -fh * 0.72f, 1e-5f) &&
                      near(w.top, fh * 0.88f, 1e-5f),
                  "World, inset 10% up 4%: as the pixels'");
        }
        {   // The canopy's wings: moved whole on the screen, their corner on the HUD's edge and
            // bottom, their size the same (canopy::place_shift; the VRX Pro's frame_wings).
            const float depth = 3.2f, fh = std::tan(0.785f / 2) * depth, ov = 0.02f;
            for (const int h : {1080, 720}) {
                const int w = h * 16 / 9;
                const float fw = fh * w / h;
                for (const Placement p : {Placement{}, Placement{10, 0}, Placement{0, 8}, Placement{20, -6}, Placement{6, 20}}) {
                    const Edges e = edges(p);
                    const auto f = canopy::canopy_frame(fw, fh, ov, 1.0f, depth);
                    // The frame's corner, through the wing's yaw (no slant): on the HUD's edge, the
                    // margin (overscan) in from it.
                    const auto c = canopy::project_world(w, h, true, f.LX, f.BY, 1.0f, false, e);
                    const float ov_x = ov / (2 * fw) * w, ov_y = ov / (2 * fh) * h;
                    const std::string at = std::to_string(h) + "p inset " + std::to_string(p.inset) + " height " +
                                           std::to_string(p.height);
                    check(near(c.x, w * e.left + ov_x, 0.05f) && near(c.y, h * (1 - e.bottom) - ov_y, 0.05f),
                          at + ": the left panel's corner on the HUD's edge and bottom");
                    const auto r = canopy::project_world(w, h, false, f.RX, f.BY, 1.0f, false, e);
                    check(near(r.x, w * (1 - e.right) - ov_x, 0.05f) && near(r.y, c.y, 0.05f), at + ": the right one's too");
                    // A row's height at the edge, projected: the design's, wherever the edge is.
                    const auto none = canopy::canopy_frame(fw, fh, ov, 1.0f, depth);
                    const auto a = canopy::project_world(w, h, true, f.LX, f.MY(462), 1.0f, false, e);
                    const auto b = canopy::project_world(w, h, true, f.LX, f.MY(590), 1.0f, false, e);
                    const auto a0 = canopy::project_world(w, h, true, none.LX, none.MY(462), 1.0f, false);
                    const auto b0 = canopy::project_world(w, h, true, none.LX, none.MY(590), 1.0f, false);
                    check(near(b.y - a.y, b0.y - a0.y, 0.05f), at + ": the panel as tall at its edge as it always was");
                }
            }
            // project() (the AR9311s' path) against the frame: none is what it always was, and a
            // placement moves the panels by its edges.
            const auto p0 = canopy::project(1920, 1080, true, 56, 502, 1.0f);
            const auto p1 = canopy::project(1920, 1080, true, 56, 502, 1.0f, edges({}));
            check(p0.x == p1.x && p0.y == p1.y, "project(): none as before");
            const auto up = canopy::project(1920, 1080, true, 56, 502, 1.0f, edges({0, 10}));
            check(near(up.x, p0.x, 0.01f) && near(up.y, p0.y - 108, 0.01f), "project(): up 10% raises a wing 108 px at 1080p");
            const auto tip0 = canopy::project(1920, 1080, true, 300, 526, 1.0f);
            const auto tip = canopy::project(1920, 1080, true, 300, 526, 1.0f, edges({0, 10}));
            check(near(tip.y, tip0.y - 108, 0.01f), "...its tip as much as its edge: the same picture, moved");
            const auto in = canopy::project(1280, 720, false, 56, 502, 1.0f, edges({10, 0}));
            const auto in0 = canopy::project(1280, 720, false, 56, 502, 1.0f);
            check(near(in.x, in0.x - 128, 0.01f) && near(in.y, in0.y - 72, 0.01f),
                  "project(), 720p: inset 10% brings the right wing 128 px in and 72 px up");
        }
        std::puts("PASS: the HUD's place");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
