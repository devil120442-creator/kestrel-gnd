#pragma once
// An air unit's 4:3 picture on a screen whose video layer always covers all of
// it (the AR9311's): the picture goes narrower into a buffer that fills the
// 16:9 screen, black at its sides, and the screen stretches the whole buffer.
// The decoder writes it so (its scaler, in width only: strips keep their rows,
// so they still join), at columns that are a multiple of 64.
#include <algorithm>
#include <cstdint>

#include "hal/analog_view.hpp"

namespace hal {
struct SideBands {
    uint32_t x = 0, y = 0, w = 0;       // the picture in the buffer: w columns, all its own rows
    uint32_t canvas_w = 0, canvas_h = 0;  // the buffer's shown part, 16:9 on the screen

    // For a w x h picture; false where it is not 4:3 or cannot be placed within
    // a percent of its shape. The buffer keeps the picture's row length, and has
    // a few black rows more than it: 1408x1056 is 1024 wide in 1408x1080,
    // 1152x864 is 768 in 1152x972, 960x720 is 704 in 960x736.
    static bool of(uint32_t w, uint32_t h, SideBands* out) {
        constexpr uint32_t kMostRows = 1080;   // the video layer takes no more
        if (!w || !h || w % 64 || (h & 1) || !picture_is_4x3(w, h)) return false;
        for (uint32_t x = 64; 2 * x + 64 <= w; x += 64) {
            const uint32_t pw = w - 2 * x;
            if (4 * pw > 3 * w || pw % 16) continue;
            SideBands b;
            b.x = x;
            b.w = pw;
            b.canvas_w = w;
            b.canvas_h = std::min(kMostRows, (3 * w * h / (4 * pw) + 1) & ~1u);
            if (b.canvas_h < h) return false;
            b.y = (b.canvas_h - h) / 2 & ~1u;
            // Its shape on the screen against 4:3: (pw / w * 16) / (h / canvas_h * 9) * 3 / 4.
            const uint64_t is = uint64_t(pw) * 4 * b.canvas_h, want = uint64_t(w) * 3 * h;
            if ((is > want ? is - want : want - is) * 100 > want) return false;
            *out = b;
            return true;
        }
        return false;
    }
    // Whether a w x h picture is such a buffer (a recording of one): to be shown 16:9.
    static bool is_canvas(uint32_t w, uint32_t h) {
        for (uint32_t ph = h & ~1u; ph >= 64 && ph * 8 >= h * 7; ph -= 2) {
            SideBands b;
            if (ph * 4 == w * 3 && of(w, ph, &b) && b.canvas_h == h) return true;
        }
        return false;
    }
};
}  // namespace hal
