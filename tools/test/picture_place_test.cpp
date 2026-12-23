// Picture Size on the AR9311: where the decoder puts a picture so that,
// scaled to the screen, it lands under the UI - or full size when it cannot.
#include "hal/analog_view.hpp"
#include "hal/side_bands.hpp"
#include "hal/v4l2/vdec_v4l2.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
namespace {
void check(bool v, const char* s) { if (!v) throw std::runtime_error(s); }
bool whole(const VdecV4l2::Place& p, unsigned w, unsigned h) { return !p.x && !p.y && p.w == w && p.h == h; }
// The picture's rectangle on the screen, within 2 pixels of the UI's.
bool under_ui(const VdecV4l2::Place& p, unsigned w, unsigned h, unsigned sw, unsigned sh, int pct) {
    const auto ui = VdecV4l2::place(sw, sh, pct);
    auto near = [](unsigned pic, unsigned from, unsigned to, unsigned want) {
        return std::llabs((long long)pic * to - (long long)want * from) <= 2LL * from;
    };
    return near(p.x, w, sw, ui.x) && near(p.w, w, sw, ui.w) && near(p.y, h, sh, ui.y) && near(p.h, h, sh, ui.h) &&
           p.x % 64 == 0 && p.w % 16 == 0 && p.y % 2 == 0 && p.h % 2 == 0 && p.x + p.w <= w && p.y + p.h <= h;
}
} // namespace
int main() {
    try {
        const auto ui = VdecV4l2::place(1920, 1080, 80);
        check(ui.x == 192 && ui.y == 108 && ui.w == 1536 && ui.h == 864, "80% on 1080p: 1536x864 at 192,108");
        const auto same = VdecV4l2::fit(1920, 1080, 1920, 1080, 80);
        check(same.x == ui.x && same.y == ui.y && same.w == ui.w && same.h == ui.h, "A picture the screen's size goes where the UI is");
        check(whole(VdecV4l2::fit(1920, 1080, 1920, 1080, 100), 1920, 1080), "100%: full size");
        check(whole(VdecV4l2::fit(1280, 720, 0, 0, 100), 1280, 720), "No screen size, 100%: full size");
        for (int pct = 60; pct < 100; pct += 5)
            for (auto [w, h, sw, sh] : {std::array<unsigned, 4>{1920, 1080, 1920, 1080}, {1280, 720, 1920, 1080},
                                        {1536, 864, 1920, 1080}, {1920, 1080, 1280, 720}, {1280, 720, 1280, 720},
                                        {1536, 864, 1280, 720}}) {
                const auto p = VdecV4l2::fit(w, h, sw, sh, pct);
                check(whole(p, w, h) || under_ui(p, w, h, sw, sh, pct), "Scaled only where it lands under the UI");
            }
        check(!whole(VdecV4l2::fit(1280, 720, 1920, 1080, 80), 1280, 720), "720p on a 1080p screen at 80%: scaled");
        check(!whole(VdecV4l2::fit(1920, 1080, 1280, 720, 60), 1920, 1080), "1080p on a 720p screen at 60%: scaled");
        check(whole(VdecV4l2::fit(1280, 720, 1920, 1080, 65), 1280, 720), "720p on a 1080p screen at 65%: no exact place, full size");
        // A screen that cannot shrink (720p100/120): larger pictures are
        // written at its size, Picture Size's place within it.
        check(VdecV4l2::must_shrink(1920, 1080, 1280, 720, false), "1080p on a 720p screen that cannot shrink: the decoder shrinks");
        check(!VdecV4l2::must_shrink(1920, 1080, 1280, 720, true), "1080p on a 720p screen that can: the screen shrinks");
        check(!VdecV4l2::must_shrink(1280, 720, 1280, 720, false), "720p on a 720p screen: as it is");
        check(!VdecV4l2::must_shrink(960, 720, 1280, 720, false), "A smaller picture: as it is (the screen enlarges)");
        check(!VdecV4l2::must_shrink(1920, 1080, 0, 0, false), "No screen size: as it is");
        const auto in = VdecV4l2::place(1280, 720, 80);
        check(in.x % 64 == 0 && in.w % 16 == 0 && in.x + in.w <= 1280 && in.y + in.h <= 720,
              "Picture Size 80% on 720p: a place the decoder can write");
        // An air unit's 4:3 pictures, each size: 4:3 on the screen and centred
        // under the UI, whatever the screen, its size and Picture Size.
        for (auto [vw, vh] : {std::array<unsigned, 2>{1408, 1056}, {1152, 864}, {960, 720}})
        for (int pct = 60; pct <= 100; pct += 5)
            for (auto [sw, sh, down] : {std::array<unsigned, 3>{1920, 1080, 1}, {1280, 720, 1}, {1280, 720, 0}}) {
                const bool shrink = VdecV4l2::must_shrink(vw, vh, sw, sh, down);
                check(shrink == (!down && vh > sh), "4:3: shrunk by the decoder only where the screen cannot");
                const auto cv = VdecV4l2::shown(vw, vh, vw, sw, sh, pct, shrink, true);
                const unsigned w = cv.w, h = cv.h;
                check(w <= vw && h <= vh && (!shrink || (w <= sw && h <= sh)), "4:3: shown from inside the decoder's buffer");
                check(!hal::picture_is_4x3(w, h), "4:3 with its black sides: a recording of it is not 4:3 again");
                check(hal::has_black_sides(w, h), "4:3: a recording of it is known to be 16:9");
                const auto p = cv.at;
                const auto u = VdecV4l2::place(sw, sh, pct);
                const double x = double(p.x) * sw / w, y = double(p.y) * sh / h, pw = double(p.w) * sw / w, ph = double(p.h) * sh / h;
                check(p.x % 64 == 0 && p.w % 16 == 0 && p.y % 2 == 0 && p.h % 2 == 0 && p.x + p.w <= w && p.y + p.h <= h,
                      "4:3: a place the decoder can write");
                check(std::abs(pw * 3 / (ph * 4) - 1) < (pct == 100 ? 0.031 : 0.006), "4:3 on the screen");
                // The driver's own check (wave5_prepare_fb): whole rows from the
                // picture's first column, each plane, inside the buffer's vh rows.
                check((p.y + p.h) * vw + p.x <= vw * vh, "4:3: inside the decoder's buffer, as its driver counts");
                check((p.y + p.h) / 2 * (vw / 2) + p.x / 2 <= vw / 2 * (vh / 2), "4:3: its colour planes too");
                if (pct == 100) check(p.y == 0 && p.h == h && 2 * p.x + p.w == w, "4:3 at 100%: the screen's full height, the same black at both sides");
                check(std::abs(x + pw / 2 - (u.x + u.w / 2.0)) <= 12 && std::abs(y + ph / 2 - (u.y + u.h / 2.0)) <= 3,
                      "4:3: centred on the UI");
                check(ph <= u.h + 2 && ph >= (pct == 100 ? 1 : 0.73) * u.h, "4:3: within the UI's height, and most of it");
                printf("4:3 %ux%u on %ux%u %s at %d%%: %ux%u at %u,%u of %ux%u, %.0f%% of the UI's height\n", vw, vh, sw, sh,
                       shrink ? "(cannot shrink)" : "", pct, p.w, p.h, p.x, p.y, w, h, 100 * ph / u.h);
            }
        // Pictures not 4:3: shown as before, but never wider than their rows
        // (a recording of 1152x864 between black sides, on a 720p120 screen).
        for (auto [w, h, st, shr, cw, ch] : {std::array<unsigned, 6>{1920, 1080, 1920, 1, 1280, 720}, {1536, 864, 1536, 1, 1280, 720},
                                            {1024, 864, 1024, 1, 1024, 720}, {1920, 1080, 1920, 0, 1920, 1080}, {1280, 720, 1280, 0, 1280, 720}}) {
            const auto cv = VdecV4l2::shown(w, h, st, 1280, 720, 100, shr, false);
            check(cv.w == cw && cv.h == ch, "The part of the buffer that is shown");
            if (shr) {
                const auto at = VdecV4l2::fit(cv.w, cv.h, 1280, 720, 100);
                check(whole(at, cw, ch), "Shrunk: all of it filled at 100%");
                const auto p80 = VdecV4l2::fit(cv.w, cv.h, 1280, 720, 80);
                check(p80.x + p80.w <= cv.w && p80.y + p80.h <= cv.h, "Shrunk at 80%: inside the buffer's rows");
                if (cw == 1280) { const auto u = VdecV4l2::place(1280, 720, 80); check(p80.x == u.x && p80.w == u.w && p80.h == u.h, "... at the UI's place, as before"); }
            }
        }
        check(whole(VdecV4l2::fit_4x3(1408, 1056, 0, 0, 100), 1408, 1056), "4:3, no screen size: as it is");
        check(whole(VdecV4l2::fit_4x3(1408, 1056, 1024, 768, 100), 1408, 1056), "4:3 on a 4:3 screen: as it is");
        puts("PASS: picture place");
        return 0;
    } catch (const std::exception& e) {
        fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
