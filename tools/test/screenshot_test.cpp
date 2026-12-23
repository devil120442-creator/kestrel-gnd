// dvr/screenshot.hpp: the pixels (Y'CbCr to RGB, the HUD over it, the JPEG)
// and the one picture's states, on a clock of the test's own.
#include "dvr/screenshot.hpp"
#include "hal/picture.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STB_IMAGE_IMPLEMENTATION
#include "third_party/stb/stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) { fprintf(stderr, "FAIL: %s\n", what); failures++; }
}
static bool near(int a, int b, int by) { return a - b <= by && b - a <= by; }

struct Image { int w = 0, h = 0; std::vector<uint8_t> rgb; };
static Image decode(const std::vector<uint8_t>& jpeg) {
    Image im;
    int c = 0;
    unsigned char* p = stbi_load_from_memory(jpeg.data(), int(jpeg.size()), &im.w, &im.h, &c, 3);
    if (!p) return {};
    im.rgb.assign(p, p + size_t(im.w) * im.h * 3);
    stbi_image_free(p);
    return im;
}
static const uint8_t* at(const Image& im, int x, int y) { return im.rgb.data() + (size_t(y) * im.w + x) * 3; }

// A clock the test moves, and the box's memory as the test says.
static std::atomic<uint64_t> clock_us{1000000};
static std::atomic<long> memory_kb{512 * 1024};

static shot::Shots::Options options() {
    shot::Shots::Options o;
    o.now = [] { return clock_us.load(); };
    o.mem_kb = [] { return memory_kb.load(); };
    return o;
}

// Asks until the picture is made or failed (the worker's thread composes).
static shot::Reply wait_for(shot::Shots& s, const std::string& id) {
    for (int i = 0; i < 400; i++) {
        shot::Reply r = s.ask(id);
        if (r.kind != shot::Reply::making) return r;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return s.ask(id);
}

// A decoded picture: I420, w x h, one colour (limited range).
struct Picture {
    std::vector<uint8_t> y, u, v;
    std::shared_ptr<DecodedUnit> unit;
    Picture(int w, int h, uint8_t Y, uint8_t U, uint8_t V) : y(size_t(w) * h, Y), u(size_t(w / 2) * (h / 2), U), v(size_t(w / 2) * (h / 2), V) {
        unit = std::make_shared<DecodedUnit>();
        unit->width = uint32_t(w); unit->height = uint32_t(h);
        unit->has_prime_fd = false; unit->prime_fd = -1;
        unit->data[0] = y.data(); unit->data[1] = u.data(); unit->data[2] = v.data();
        unit->linesize[0] = w; unit->linesize[1] = unit->linesize[2] = w / 2;
    }
};

// The decoder's pictures, one after another until one is taken: give_video()
// passes one over rather than wait for the worker, and the next one does. One
// alone was now and then never taken, the test's clock standing still.
static void play(shot::Shots& s, const Picture& p) {
    for (int i = 0; i < 2000 && s.wants_video(); i++) {
        s.give_video(p.unit);
        if (s.wants_video()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(!s.wants_video(), "a decoded picture is taken");
}

int main() {
    try {
        // ---- the pixels ----
        {
            // Limited-range grey, white and black; BT.709 red.
            uint8_t rgb[3];
            const uint8_t Y = 126, C = 128;
            shot::i420_to_rgb(&Y, 1, &C, 1, &C, 1, 1, 1, rgb, 1, 1);
            check(rgb[0] == rgb[1] && rgb[1] == rgb[2] && near(rgb[0], 128, 1), "grey stays grey");
            const uint8_t W = 235, B = 16;
            shot::i420_to_rgb(&W, 1, &C, 1, &C, 1, 1, 1, rgb, 1, 1);
            check(rgb[0] == 255 && rgb[1] == 255 && rgb[2] == 255, "limited-range white is white");
            shot::i420_to_rgb(&B, 1, &C, 1, &C, 1, 1, 1, rgb, 1, 1);
            check(rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 0, "limited-range black is black");
            const uint8_t RY = 63, RU = 102, RV = 240;   // BT.709 red
            shot::i420_to_rgb(&RY, 1, &RU, 1, &RV, 1, 1, 1, rgb, 1, 1);
            check(rgb[0] > 240 && rgb[1] < 20 && rgb[2] < 20, "BT.709 red");
            const uint8_t SY = 81, SU = 90, SV = 240;    // BT.601 red
            const uint8_t uv[2] = {SU, SV};
            shot::nv12_to_rgb(&SY, 1, uv, 2, 1, 1, rgb, 1, 1, true);
            check(rgb[0] > 240 && rgb[1] < 20 && rgb[2] < 20, "BT.601 red, NV12");
        }
        {
            // The HUD over the picture: clear, opaque, half.
            uint8_t rgb[9] = {10, 20, 30, 10, 20, 30, 0, 0, 0};
            const uint32_t hud[3] = {0x00ffffffu, 0xff112233u, 0x80ff0000u};
            shot::blend_argb(hud, 3, 1, rgb, 3, 1);
            check(rgb[0] == 10 && rgb[1] == 20 && rgb[2] == 30, "a clear HUD pixel leaves the picture");
            check(rgb[3] == 0x11 && rgb[4] == 0x22 && rgb[5] == 0x33, "an opaque HUD pixel replaces it");
            check(near(rgb[6], 128, 1) && rgb[7] == 0 && rgb[8] == 0, "half alpha is half");
        }
        {
            // A JPEG that reads back, its size, its colour.
            std::vector<uint8_t> rgb(64 * 36 * 3);
            for (size_t i = 0; i < rgb.size(); i += 3) { rgb[i] = 200; rgb[i + 1] = 40; rgb[i + 2] = 90; }
            std::vector<uint8_t> out;
            check(shot::jpeg(rgb.data(), 64, 36, 92, out), "a JPEG is made");
            check(out.size() > 4 && out[0] == 0xff && out[1] == 0xd8, "it starts as a JPEG");
            const Image im = decode(out);
            check(im.w == 64 && im.h == 36 && near(at(im, 10, 10)[0], 200, 4) && near(at(im, 10, 10)[1], 40, 4) && near(at(im, 10, 10)[2], 90, 4),
                  "it reads back the size and the colour");
            check(!shot::jpeg(nullptr, 64, 36, 92, out) && !shot::jpeg(rgb.data(), 0, 36, 92, out), "no pixels, no JPEG");
        }
        check(shot::Shots::valid_id("a") && shot::Shots::valid_id("k3j-4_Z") && shot::Shots::valid_id(std::string(32, 'x')),
              "ids a page makes up");
        check(!shot::Shots::valid_id("") && !shot::Shots::valid_id(std::string(33, 'x')) && !shot::Shots::valid_id("../x") &&
              !shot::Shots::valid_id("a b") && !shot::Shots::valid_id("a%2F"), "other ids refused");

        // ---- an AR9311: the HUD, then the video under it ----
        {
            shot::Shots s(options());
            std::vector<int> told;
            std::mutex tm;
            s.on_want([&](bool on) { std::lock_guard<std::mutex> lk(tm); told.push_back(on); });
            check(!s.wanted(), "nothing asked: nothing wanted");
            check(s.ask("../x").kind == shot::Reply::failed, "a bad id is refused");
            shot::Reply r = s.ask("one");
            check(r.kind == shot::Reply::making && s.wanted() && !s.wants_video(), "asked: the HUD is wanted");
            check(s.ask("one").kind == shot::Reply::making, "asked again: still on its way");
            check(s.ask("two").kind == shot::Reply::busy, "another one meanwhile: busy");
            // A picture given before the HUD is not taken.
            Picture grey(64, 48, 126, 128, 128);
            s.give_video(grey.unit);
            // The HUD: an opaque white box in the top-left corner, half-red at
            // the bottom right, clear elsewhere.
            std::vector<uint32_t> hud(64 * 48, 0);
            for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) hud[y * 64 + x] = 0xffffffffu;
            for (int y = 40; y < 48; y++) for (int x = 56; x < 64; x++) hud[y * 64 + x] = 0x80ff0000u;
            s.give_hud(hud.data(), 64, 48);
            check(!s.wanted() && s.wants_video(), "the HUD given: the video is wanted");
            play(s, grey);
            r = wait_for(s, "one");
            check(r.kind == shot::Reply::ready && r.jpeg, "the picture is made");
            if (!r.jpeg) throw std::runtime_error("no picture to look at");
            const Image im = decode(*r.jpeg);
            check(im.w == 64 && im.h == 48, "the screen's size");
            check(near(at(im, 2, 2)[0], 255, 6) && near(at(im, 2, 2)[1], 255, 6) && near(at(im, 2, 2)[2], 255, 6), "the HUD is on it");
            check(near(at(im, 30, 24)[0], 128, 6) && near(at(im, 30, 24)[1], 128, 6) && near(at(im, 30, 24)[2], 128, 6), "the video is under it");
            check(near(at(im, 61, 45)[0], 191, 10) && near(at(im, 61, 45)[1], 64, 10), "the HUD's half alpha over the video");
            check(grey.unit.use_count() == 1, "the decoded picture is let go");
            {
                std::lock_guard<std::mutex> lk(tm);
                check(told.size() == 2 && told[0] == 1 && told[1] == 0, "the box told: wanted, then no longer");
            }
            // Kept: the same one again, without making another.
            shot::Reply again = s.ask("one");
            check(again.kind == shot::Reply::ready && again.jpeg == r.jpeg, "asked again: the same picture");
            // The next one: not within a second of the last.
            check(s.ask("two").kind == shot::Reply::busy, "within a second: busy");
            clock_us += 1100000;
            check(s.ask("two").kind == shot::Reply::making, "a second later: a new one");
            check(s.ask("one").kind == shot::Reply::busy, "the last one went");
            // No video: the HUD over black, after a moment.
            s.give_hud(hud.data(), 64, 48);
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            check(s.ask("two").kind == shot::Reply::making, "no video yet: waits for it");
            clock_us += 400000;
            r = wait_for(s, "two");
            check(r.kind == shot::Reply::ready, "no video: made all the same");
            if (r.kind == shot::Reply::ready) {
                const Image dark = decode(*r.jpeg);
                check(near(at(dark, 30, 24)[0], 0, 6) && near(at(dark, 2, 2)[0], 255, 6), "the HUD over black");
            }
            // Kept 30 s, then let go: the same id asks for a new one.
            clock_us += 31000000;
            check(s.ask("two").kind == shot::Reply::making, "kept 30 s, then a new one");
            // Never given: failed after 5 s, and the box told.
            clock_us += 5100000;
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            r = s.ask("two");
            check(r.kind == shot::Reply::failed && r.why.find("in time") != std::string::npos, "not made in time: failed, and why");
            check(!s.wanted() && !s.wants_video(), "a failed one is not waited for");
            {
                std::lock_guard<std::mutex> lk(tm);
                check(!told.empty() && told.back() == 0, "the box told it is no longer wanted");
            }
            // The box says why it cannot.
            clock_us += 2000000;
            check(s.ask("three").kind == shot::Reply::making, "asked once more");
            s.fail("no screen encoder");
            r = s.ask("three");
            check(r.kind == shot::Reply::failed && r.why == "no screen encoder", "the box's reason");
        }
        // ---- short of memory: half the size each way ----
        {
            shot::Shots s(options());
            memory_kb = 20 * 1024;
            check(s.ask("small").kind == shot::Reply::making, "asked, short of memory");
            std::vector<uint32_t> hud(64 * 48, 0xff00ff00u);
            s.give_hud(hud.data(), 64, 48);
            Picture grey(64, 48, 126, 128, 128);
            play(s, grey);
            shot::Reply r = wait_for(s, "small");
            const Image im = r.kind == shot::Reply::ready ? decode(*r.jpeg) : Image{};
            check(im.w == 32 && im.h == 24 && near(at(im, 5, 5)[1], 255, 6), "half size, short of memory");
            memory_kb = 512 * 1024;
        }
        // ---- the VRX Pro: the composite, NV12 with padded rows ----
        {
            shot::Shots s(options());
            check(s.ask("vrx").kind == shot::Reply::making, "asked on a VRX Pro");
            const int w = 48, h = 32, stride = 64;
            std::vector<uint8_t> nv12(size_t(stride) * h * 3 / 2, 0);
            for (int y = 0; y < h; y++) std::memset(nv12.data() + size_t(y) * stride, y < h / 2 ? 235 : 16, w);
            for (int y = 0; y < h / 2; y++) for (int x = 0; x < w; x += 2) {
                nv12[size_t(stride) * h + size_t(y) * stride + x] = 128;
                nv12[size_t(stride) * h + size_t(y) * stride + x + 1] = 128;
            }
            s.give_nv12(nv12.data(), stride, w, h, true);
            check(!s.wanted(), "the composite given: nothing more wanted");
            shot::Reply r = wait_for(s, "vrx");
            const Image im = r.kind == shot::Reply::ready ? decode(*r.jpeg) : Image{};
            check(im.w == w && im.h == h && near(at(im, 10, 4)[0], 255, 6) && near(at(im, 10, 28)[0], 0, 6),
                  "the composite, row by row, its padding left out");
        }
    } catch (const std::exception& e) {
        fprintf(stderr, "FAIL: %s\n", e.what());
        failures++;
    }
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    puts("screenshot_test: ok");
    return 0;
}
