// Where each strip's decoder writes its rows of the whole picture
// (hal/artosyn/wave5_strips: hal::StripLayout), checked without the hardware:
// 2, 3 and 4 strips of a 1080p picture as kestrel-air cuts it (16 rows past
// each join, each strip's coded height rounded up to 8 rows) - the shown rows
// stack to 1080, each strip's first shown row lands where the strip above
// stops showing, every plane offset is 32-byte aligned (the decoder's rule),
// the planes are tall enough for every coded row, and layouts the decoders
// could not share are refused.
#include "hal/artosyn/wave5_strips.hpp"
#include "hal/side_bands.hpp"
#include <cmath>
#include <cstdio>
#include <vector>
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main() {
    const uint32_t W = 1920, H = 1080;
    const int ov = 16;
    for (int n = 2; n <= 4; n++) {
        uint32_t visible[4], coded[4];
        for (int k = 0; k < n; k++) {
            visible[k] = H / n + (k ? ov : 0) + (k < n - 1 ? ov : 0);
            coded[k] = (visible[k] + 7) / 8 * 8;
        }
        hal::StripLayout l;
        CHECK(hal::StripLayout::make(n, ov, W, visible, coded, &l));
        CHECK(l.w == W && l.h == H && l.n == n);
        uint32_t y = 0;
        for (int k = 0; k < n; k++) {
            const uint32_t top = k ? ov : 0;
            CHECK(l.origin[k] + top == y);                 // its first shown row where the one above stops
            CHECK(l.origin[k] + coded[k] <= l.hp);         // every coded row inside the planes
            CHECK(l.off[k][0] == l.origin[k] * W);
            CHECK(l.off[k][1] == W * l.hp + l.origin[k] / 2 * (W / 2));
            CHECK(l.off[k][2] == W * l.hp * 5 / 4 + l.origin[k] / 2 * (W / 2));
            for (int i = 0; i < 3; i++) CHECK(!(l.off[k][i] & 31));
            y += H / n;
        }
        CHECK(y == H);
        CHECK(l.plane[0] == 0 && l.plane[1] == W * l.hp && l.plane[2] == W * l.hp * 5 / 4);
        CHECK(l.hp % 2 == 0 && l.hp >= H && l.hp < H + 16);
        CHECK(l.bytes() == (size_t)W * l.hp * 3 / 2);
    }
    // 864p (1536 wide, 2 strips) lays out too.
    {
        const uint32_t v[2] = {448, 448}, c[2] = {448, 448};
        hal::StripLayout l;
        CHECK(hal::StripLayout::make(2, 16, 1536, v, c, &l) && l.h == 864 && l.origin[1] == 416);
    }
    // 4:3 pictures: narrower in a buffer that fills the 16:9 screen, black at
    // both sides alike. Each strip written as its decoder does (its coded rows,
    // the later strip over the one above), then every pixel looked at.
    const struct { uint32_t w, h, pw, ch; } p43[] = {{1408, 1056, 1024, 1080}, {1152, 864, 768, 972}, {960, 720, 704, 736}};
    for (const auto& p : p43)
        for (int n = 2; n <= 4; n++) {
            // As kestrel-air cuts them: rows of 64 shared out, the top ones more.
            uint32_t visible[4], coded[4], top = 0;
            const uint32_t rows = (p.h + 63) / 64;
            for (int k = 0; k < n; k++) {
                const uint32_t r = rows / n + (uint32_t(k) < rows % n), end = k == n - 1 ? p.h : top + r * 64;
                visible[k] = end + (k < n - 1 ? ov : 0) - (k ? top - ov : 0);
                coded[k] = (visible[k] + 7) / 8 * 8;
                top += r * 64;
            }
            hal::StripLayout l;
            CHECK(hal::StripLayout::make(n, ov, p.w, visible, coded, &l));
            CHECK(l.pic_w == 0 && l.h == p.h);
            CHECK(l.add_side_bands());
            CHECK(!l.add_side_bands());   // once
            CHECK(l.w == p.w && l.h == p.ch && l.pic_w == p.pw && l.pic_h == p.h);
            CHECK(l.h <= 1080 && l.pic_x * 2 + l.pic_w == l.w && std::abs(int(l.pic_y * 2 + l.pic_h) - int(l.h)) <= 2);
            const double shape = (double(l.pic_w) / l.w * 16) / (double(l.pic_h) / l.h * 9);
            CHECK(std::fabs(shape / (4 / 3.0) - 1) < 0.01);
            CHECK(l.hp % 16 == 0 && l.hp >= ((l.h + 15) & ~15u));   // what the recording's encoder reads
            CHECK(l.plane[1] % 64 == 0 && l.plane[2] % 64 == 0);    // the screen's planes
            std::vector<uint8_t> buf(l.bytes(), 0xff);
            for (int k = 0; k < n; k++)
                for (int i = 0; i < 3; i++) {
                    const uint32_t pitch = i ? l.w / 2 : l.w, w = i ? l.pic_w / 2 : l.pic_w, r = i ? coded[k] / 2 : coded[k];
                    CHECK(!(l.off[k][i] & 31));
                    // The driver's own check: whole rows from the first byte.
                    CHECK(size_t(l.off[k][i]) + size_t(pitch) * r <= l.bytes());
                    for (uint32_t y = 0; y < r; y++)
                        for (uint32_t x = 0; x < w; x++) buf[l.off[k][i] + size_t(y) * pitch + x] = uint8_t(k);
                }
            bool black = true, whole = true;
            for (int i = 0; i < 3; i++) {
                const uint32_t d = i ? 2 : 1, pitch = l.w / d;
                for (uint32_t y = 0; y < l.h / d; y++)
                    for (uint32_t x = 0; x < pitch; x++) {
                        const uint8_t v = buf[l.plane[i] + size_t(y) * pitch + x];
                        const bool in = x >= l.pic_x / d && x < (l.pic_x + l.pic_w) / d;
                        if (!in && v != 0xff) black = false;
                        if (in && y * d >= l.pic_y && y * d < l.pic_y + l.pic_h && v == 0xff) whole = false;
                        if (in && y * d < l.pic_y && v != 0xff) black = false;
                    }
            }
            CHECK(black);
            CHECK(whole);
            CHECK(l.pic_row(l.pic_y) == 0 && l.pic_row(l.origin[1] + ov) == visible[0] - ov);
            CHECK(hal::SideBands::is_canvas(l.w, l.h));
        }
    // 16:9 pictures stay as they are, and are not taken for such a buffer.
    for (auto [w, h] : {std::pair<uint32_t, uint32_t>{1920, 1080}, {1536, 864}, {1280, 720}, {1408, 1056}, {960, 720}, {640, 480}}) {
        hal::SideBands b;
        CHECK(!hal::SideBands::is_canvas(w, h));
        if (w * 9 == h * 16) CHECK(!hal::SideBands::of(w, h, &b));
    }
    // Refused: one strip, odd rows, an odd overlap, a width whose chroma rows
    // break the alignment, a strip that is all overlap, fewer coded rows
    // than shown.
    const uint32_t v[2] = {556, 556}, c[2] = {560, 560};
    hal::StripLayout l;
    CHECK(!hal::StripLayout::make(1, 16, W, v, c, &l));
    const uint32_t odd[2] = {555, 556};
    CHECK(!hal::StripLayout::make(2, 16, W, odd, c, &l));
    CHECK(!hal::StripLayout::make(2, 15, W, v, c, &l));
    CHECK(!hal::StripLayout::make(2, 16, 1952, v, c, &l));
    const uint32_t thin[2] = {16, 556};
    CHECK(!hal::StripLayout::make(2, 16, W, thin, c, &l));
    const uint32_t short_coded[2] = {552, 560};
    CHECK(!hal::StripLayout::make(2, 16, W, v, short_coded, &l));
    // Strips the decoder has no memory for (hal::StripFit): the same count
    // failing to start kTries set-ups in a row is given up on; a picture
    // joined in between, or another count, starts the count again.
    {
        hal::StripFit f;
        CHECK(hal::StripFit::kTries == 3);
        CHECK(!f.never_started(4) && !f.never_started(4) && f.never_started(4));   // the third in a row
        f.ran();
        CHECK(!f.never_started(4) && !f.never_started(4));
        f.ran();                                             // a picture came: it was not memory
        CHECK(!f.never_started(4) && !f.never_started(4) && f.never_started(4));
        f.ran();
        CHECK(!f.never_started(4) && !f.never_started(4));
        CHECK(!f.never_started(3) && !f.never_started(3));   // one fewer asked for: counted from one
        CHECK(f.never_started(3));
    }
    if (fails) return 1;
    std::puts("wave5 strips: 2/3/4 strips stack to 1080 rows in one buffer, every plane aligned, 4:3 between black sides, bad layouts refused; "
              "a count that never starts is given up on at its third set-up");
    return 0;
}
