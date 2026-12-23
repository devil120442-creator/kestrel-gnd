#pragma once
// An air unit's 4:3 picture on a screen whose video layer always covers all of
// it (the AR9311's): the decoder writes the picture narrower (its scaler, in
// width: strips keep their rows, so they still join) into a buffer with black at
// its sides, and the screen stretches the buffer over all of its 16:9.
//
// The full height of the screen, always, and the same black at both sides. The
// decoder's columns start at multiples of 64, so the shape gives a little:
//   1408x1056   1024 of 1408 columns   3% narrower than 4:3
//   960x720     704 of 960             2% narrower
//   1152x864    768 of 1024            4:3 (the buffer's other 128 not shown)
#include <cstdint>

#include "hal/analog_view.hpp"

namespace hal {
struct SideBands {
    uint32_t x = 0, w = 0;     // the picture's columns in the buffer
    uint32_t canvas_w = 0;     // the buffer's columns shown, from its first

    // For a 4:3 picture in rows of row_w pixels, of which the screen takes at
    // most most_w. false: no place for it.
    static bool of(uint32_t row_w, uint32_t most_w, SideBands* out) {
        const uint32_t most = (row_w < most_w ? row_w : most_w) & ~15u;
        uint64_t best_off = 0, best_of = 0;   // the shape's error: off / of
        SideBands best;
        for (uint32_t c = most; c >= 64 && c * 5 >= most * 4; c -= 16)
            for (uint32_t x = 64; 2 * x + 64 <= c; x += 64) {
                // On a 16:9 screen the picture is to be 3/4 of the width.
                const uint32_t w = c - 2 * x, is = 4 * w, want = 3 * c;
                const uint64_t off = is > want ? is - want : want - is;
                if (off * 25 > want) continue;   // 4% at most
                if (best.w && off * best_of >= best_off * want) continue;
                best.x = x;
                best.w = w;
                best.canvas_w = c;
                best_off = off;
                best_of = want;
            }
        if (!best.w) return false;
        *out = best;
        return true;
    }
    // Rows left out at the top and the bottom each, of strips: their rows are not
    // scaled, and a buffer as long and as high as the picture would be taken for
    // the picture itself once recorded (has_black_sides).
    static uint32_t strip_cut(uint32_t w, uint32_t canvas_w) { return canvas_w == w ? 4 : 0; }
    // The rows a whole picture of h is written in, for the same reason; and as
    // the decoder's driver counts whole rows from the picture's first column,
    // the last of a buffer of h rows would end past it (it refuses that).
    static uint32_t whole_rows(uint32_t h) { return h - 16; }
};
}  // namespace hal
