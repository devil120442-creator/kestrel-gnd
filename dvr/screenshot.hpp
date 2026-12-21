#ifndef DVR_SCREENSHOT_HPP
#define DVR_SCREENSHOT_HPP

// A picture of the screen, the video with the HUD and the menus over it, made
// when the fpvOS Companion asks for one (httpd/server.hpp, GET
// /api/screenshot?t=<id>) for a bug report. One at a time, a JPEG kept in
// memory until it is fetched or grows old: nothing is written to the card,
// and nothing to /tmp (RAM on these boxes, 137 MB of it on a SteadyDigital).
//
// The web server asks (ask()), the box gives the pixels, a worker thread of
// this module's own puts them together and compresses them:
//
//   an AR9311 (app/ascent_main.cpp): the UI's frame as it was just drawn
//     (give_hud(), a copy, on the UI's thread), then the next decoded picture
//     (give_video(), held until it is read, on the decoder's). No picture
//     within Options::video_us (no video flowing): the HUD over black.
//   the VRX Pro (dvr/dvr.cpp): the screen as its recorder's compositor
//     rebuilds it for a screen recording or the phone view, NV12
//     (give_nv12(), a copy, on the recorder's sampler thread). on_want() has
//     that compositor run while a picture is waited for.
//
// The picture is the screen's size, or half of it each way when the box is
// short of memory (Options::low_kb): making one takes the frame's copy and
// its RGB, about 15 MB at 1080p, for under a second.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct DecodedUnit;

namespace shot {

// ---- pixels (tools/test/screenshot_test.cpp) ----

// Limited-range Y'CbCr 4:2:0, sw x sh, to 8-bit RGB (3 bytes a pixel), w x h
// (the nearest sample: the sizes are the same but for a half-size picture).
// bt601: BT.601's matrix, else BT.709's.
void i420_to_rgb(const uint8_t* y, int y_stride, const uint8_t* u, int u_stride, const uint8_t* v, int v_stride,
                 int sw, int sh, uint8_t* rgb, int w, int h, bool bt601 = false);
void nv12_to_rgb(const uint8_t* y, int y_stride, const uint8_t* uv, int uv_stride,
                 int sw, int sh, uint8_t* rgb, int w, int h, bool bt601 = false);
// Straight-alpha ARGB (0xAARRGGBB, as LVGL draws the UI), sw x sh, over rgb,
// w x h.
void blend_argb(const uint32_t* argb, int sw, int sh, uint8_t* rgb, int w, int h);
// rgb as a JPEG (quality 1..100; above 90 the colour is not subsampled).
bool jpeg(const uint8_t* rgb, int w, int h, int quality, std::vector<uint8_t>& out);
// /proc/meminfo's MemAvailable, kB (0: not known).
long mem_available_kb();

// ---- the one picture ----

struct Reply {
    enum Kind {
        making,     // asked, on its way: ask again
        ready,      // jpeg
        busy,       // another one is being made, or one was just asked: ask again later
        failed,     // why
    };
    Kind kind = failed;
    std::shared_ptr<const std::vector<uint8_t>> jpeg;
    std::string why;
};

class Shots {
    public:
        struct Options {
            uint64_t make_us = 5000000;     // a picture not made by then has failed
            uint64_t keep_us = 30000000;    // a made one is kept this long, then let go
            uint64_t gap_us = 1000000;      // between one asked and the next
            uint64_t video_us = 300000;     // an AR9311's wait for a decoded picture
            int quality = 92;
            long low_kb = 48 * 1024;        // less memory available than this: half size
            std::function<uint64_t()> now;  // microseconds (unset: CLOCK_MONOTONIC)
            std::function<long()> mem_kb;   // (unset: mem_available_kb)
        };
        Shots();
        explicit Shots(Options o);
        ~Shots();
        Shots(const Shots&) = delete;
        Shots& operator=(const Shots&) = delete;

        // Told true when a picture is asked, false when its pixels are no
        // longer waited for (given, or given up on). From the asking thread
        // or the worker; it must not wait. Set before the first ask().
        void on_want(std::function<void(bool)> f) { on_want_ = std::move(f); }

        // An id a page makes up: 1 to 32 of A-Z a-z 0-9 - _.
        static bool valid_id(const std::string& id);
        // The web server's: the picture `id`, asked for if it is a new one.
        Reply ask(const std::string& id);

        // The box's. Each returns at once unless a picture is waited for.
        bool wanted() const { return want_.load(std::memory_order_relaxed); }
        void give_hud(const uint32_t* argb, int w, int h);
        bool wants_video() const { return want_video_.load(std::memory_order_relaxed); }
        void give_video(const std::shared_ptr<DecodedUnit>& frame);
        void give_nv12(const uint8_t* nv12, int stride, int w, int h, bool bt601);
        void fail(const std::string& why);

    private:
        enum State { idle, asked, composing, done, broken };
        void run();
        uint64_t now() const;
        // Under m_. What grew old goes; true when the box is to be told it
        // is no longer asked.
        bool expire(uint64_t now);
        void drop_parts();
        bool parts_ready(uint64_t now) const;

        Options o_;
        std::function<void(bool)> on_want_;
        std::atomic<bool> want_{false}, want_video_{false};
        mutable std::mutex m_;
        std::condition_variable cv_;
        bool quit_ = false;
        State state_ = idle;
        std::string id_, why_;
        uint64_t gen_ = 0;                  // which picture: a late result is not another's
        uint64_t since_ = 0, done_at_ = 0, last_start_ = 0;
        bool started_ = false;
        std::shared_ptr<const std::vector<uint8_t>> jpeg_;
        // The parts given so far.
        std::vector<uint32_t> hud_;
        int hud_w_ = 0, hud_h_ = 0, out_w_ = 0, out_h_ = 0;
        uint64_t hud_at_ = 0;
        std::shared_ptr<DecodedUnit> frame_;
        std::vector<uint8_t> nv12_;
        int nv12_w_ = 0, nv12_h_ = 0;
        bool nv12_601_ = false;
        std::thread worker_;
};

// The box's own (one screen, one picture of it at a time).
Shots& box();

}  // namespace shot

#endif
