// hal/artosyn/wave5_rec_encoder against a driver of this test's own: ioctl()
// is defined here, the node is a plain file (which poll() always finds ready).
//   - a flush right after a picture was offered does not leave it busy;
//   - a recording's end closes it, whatever was still waiting;
//   - an encoder that fails every picture counts as failed, a hiccup does not,
//     and the next recording tries again;
//   - its output buffers cached where the driver has it, else as before.
#include "hal/artosyn/wave5_rec_encoder.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <linux/videodev2.h>
#include <mutex>
#include <string>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}

struct Driver {
    std::mutex m;
    bool hints = true, no_cached_memory = false;   // the kernel's side
    int fail = 0;                                  // the next pictures that fail
    int slow_ms = 0;                               // how long its memory takes to be had
    bool refuse = false;                           // no memory at all
    int opens = 0, closes = 0, encodes = 0;
    int cleaned = 0, not_cleaned = 0;              // coded buffers given back
    bool cached = false, coded = false, back = false;
    int index = 0;
} drv;

int driver(unsigned long op, void* arg) {
    if (op == VIDIOC_REQBUFS) {
        int ms;
        { std::lock_guard<std::mutex> lk(drv.m); ms = drv.slow_ms; }
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
    std::lock_guard<std::mutex> lk(drv.m);
    auto err = [](int e) { errno = e; return -1; };
    switch (op) {
    case VIDIOC_S_FMT: {
        auto& f = *static_cast<v4l2_format*>(arg);
        if (f.type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE)
            for (int j = 0; j < 3; j++)
                f.fmt.pix_mp.plane_fmt[j].sizeimage = f.fmt.pix_mp.plane_fmt[j].bytesperline * f.fmt.pix_mp.height / (j ? 2 : 1);
        return 0;
    }
    case VIDIOC_REQBUFS: {
        auto& r = *static_cast<v4l2_requestbuffers*>(arg);
        if (r.type != V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) return 0;
        if (drv.refuse) return err(ENOMEM);
        const bool ask = r.flags & V4L2_MEMORY_FLAG_NON_COHERENT;
        if (ask && drv.hints && drv.no_cached_memory) return err(ENOMEM);
        r.capabilities = drv.hints ? V4L2_BUF_CAP_SUPPORTS_MMAP_CACHE_HINTS : 0;
        if (!drv.hints) r.flags = 0;
        drv.cached = ask && drv.hints;
        return 0;
    }
    case VIDIOC_QUERYBUF: {
        auto& b = *static_cast<v4l2_buffer*>(arg);
        b.m.planes[0].length = 4096;
        b.m.planes[0].m.mem_offset = 0;
        return 0;
    }
    case VIDIOC_STREAMON:
        if (*static_cast<int*>(arg) == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) drv.opens++;
        return 0;
    case VIDIOC_STREAMOFF:
        if (*static_cast<int*>(arg) == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) drv.closes++;
        return 0;
    case VIDIOC_QBUF: {
        auto& b = *static_cast<v4l2_buffer*>(arg);
        if (b.type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) { drv.coded = drv.back = true; drv.encodes++; }
        else (b.flags & V4L2_BUF_FLAG_NO_CACHE_CLEAN ? drv.not_cleaned : drv.cleaned)++;
        return 0;
    }
    case VIDIOC_DQBUF: {
        auto& b = *static_cast<v4l2_buffer*>(arg);
        if (b.type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) {
            if (!drv.back) return err(EAGAIN);
            drv.back = false;
            return 0;
        }
        if (drv.fail > 0) { drv.fail--; return err(EIO); }
        if (!drv.coded) return err(EAGAIN);
        drv.coded = false;
        b.index = 0;
        b.flags = V4L2_BUF_FLAG_KEYFRAME;
        b.m.planes[0].bytesused = 100;
        return 0;
    }
    default: return 0;   // S_CTRL, S_PARM
    }
}
}  // namespace

extern "C" int ioctl(int, unsigned long op, ...) noexcept {
    va_list ap;
    va_start(ap, op);
    void* arg = va_arg(ap, void*);
    va_end(ap);
    return driver(op, arg);
}

int main() {
    char node[] = "/tmp/rec-encoder-node-XXXXXX";
    const int fd = mkstemp(node);
    if (fd < 0 || ftruncate(fd, 1 << 20)) { perror("mkstemp"); return 1; }

    std::atomic<int> out{0};
    int64_t pic = 0;
    auto picture = [&] {
        auto du = std::make_shared<DecodedUnit>();
        du->pts = (uint64_t)pic++;
        du->width = 64;
        du->height = 64;
        du->pitches[0] = 64;
        du->pitches[1] = du->pitches[2] = 32;
        du->has_prime_fd = true;
        du->prime_fd = fd;
        return du;
    };
    auto wait = [](auto&& ok) {
        // (ok() once it is true, not again: it may be an offer)
        for (int i = 0; i < 2000; i++) {
            if (ok()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    auto get = [](int& v) { std::lock_guard<std::mutex> lk(drv.m); return v; };
    auto open_now = [&] { std::lock_guard<std::mutex> lk(drv.m); return drv.opens > drv.closes; };
    {
        hal::Wave5RecEncoder enc(node, [&](hal::PictureEncoder::Coded&& c) { if (c.key && c.au->size() == 100) out++; });
        // Offered as soon as it takes one.
        auto offer = [&] { return wait([&] { return enc.offer(picture(), 1, 60); }); };

        check(offer() && wait([&] { return out == 1; }), "a picture coded");
        check(drv.cached && drv.cleaned == 2 && drv.not_cleaned == 1,
              "cached output: each buffer cleaned as it is made, not again");

        // Slow to open: no picture held meanwhile, the first recorded is the
        // first it took; opened ahead, the very first is.
        {
            auto slow = [&](int ms) { std::lock_guard<std::mutex> lk(drv.m); drv.slow_ms = ms; };
            enc.new_stream();
            wait([&] { return !open_now(); });
            slow(100);
            auto du = picture();
            std::weak_ptr<DecodedUnit> held = du;
            const bool took = enc.offer(du, 1, 60);
            du.reset();
            check(!took && held.expired(), "REC while it is closed: the picture not held while it opens");
            out = 0;
            check(offer() && wait([&] { return out == 1; }), "and the first one after that recorded");
            enc.new_stream();
            wait([&] { return !open_now(); });
            enc.prepare(*picture(), 60);
            const auto t = std::chrono::steady_clock::now();
            enc.release();
            check(std::chrono::steady_clock::now() - t < std::chrono::milliseconds(50), "a flush does not wait for one opening");
            wait([&] { return open_now(); });
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            check(enc.offer(picture(), 1, 60) && wait([&] { return out == 2; }), "opened ahead: REC's very first picture recorded");
            // Ended while it opens: closed after all.
            enc.new_stream();
            wait([&] { return !open_now(); });
            enc.prepare(*picture(), 60);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            enc.new_stream();
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            check(!open_now(), "given back while it was opening: closed");
            slow(0);
            // No memory ahead of REC says nothing about REC itself.
            { std::lock_guard<std::mutex> lk(drv.m); drv.refuse = true; }
            enc.prepare(*picture(), 60);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            check(!enc.failed(), "could not be opened ahead: not failed");
            enc.offer(picture(), 1, 60);
            check(wait([&] { return enc.failed(); }), "could not be opened for REC: failed");
            { std::lock_guard<std::mutex> lk(drv.m); drv.refuse = false; }
            enc.new_stream();
        }

        // A flush right behind an offer, before the thread has woken for it.
        int stuck = 0;
        uint64_t longest = 0;
        for (int i = 0; i < 200; i++) {
            if (!offer()) stuck++;
            const auto t = std::chrono::steady_clock::now();
            enc.release();
            longest = std::max<uint64_t>(longest, (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                                                      std::chrono::steady_clock::now() - t).count());
            // Let go of: the encoder is idle, and takes the next at once.
            if (!enc.offer(picture(), 1, 60)) stuck++;
        }
        check(!stuck, "a flush right after an offer: the next picture is taken, 200 times");
        check(longest < 150, "and the flush does not wait for an encoder with nothing to do");

        // The recording's end right behind an offer: closed, and stays so.
        int left_open = 0;
        for (int i = 0; i < 100; i++) {
            if (!offer()) left_open++;
            enc.new_stream();
            if (!wait([&] { return !open_now(); })) left_open++;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        check(!left_open && !open_now(), "a recording's end right after an offer: closed, 100 times");

        // A hiccup: opened again, not given up.
        { std::lock_guard<std::mutex> lk(drv.m); drv.fail = 2; }
        out = 0;
        for (int i = 0; i < 3; i++) offer();
        check(wait([&] { return out == 1; }) && !enc.failed(), "two pictures failed, the next coded: goes on");
        // Every picture: failed, and no more tried.
        { std::lock_guard<std::mutex> lk(drv.m); drv.fail = 1000; }
        for (int i = 0; i < 20 && !enc.failed(); i++) wait([&] { return enc.failed() || enc.offer(picture(), 1, 60); });
        check(wait([&] { return enc.failed(); }), "every picture failing: the encoder counts as failed");
        const int tried = get(drv.encodes);
        check(!enc.offer(picture(), 1, 60) && get(drv.encodes) == tried, "and takes no more");
        // The next recording: once more from the start.
        { std::lock_guard<std::mutex> lk(drv.m); drv.fail = 0; }
        out = 0;
        enc.new_stream();
        check(!enc.failed() && offer() && wait([&] { return out == 1; }), "the next recording tries it again");

        // A driver without cached buffers, and one with no memory for them.
        for (bool hints : {false, true}) {
            enc.new_stream();
            wait([&] { return !open_now(); });
            { std::lock_guard<std::mutex> lk(drv.m); drv.hints = hints; drv.no_cached_memory = true; drv.not_cleaned = 0; }
            out = 0;
            check(offer() && wait([&] { return out == 1; }) && !drv.cached && !drv.not_cleaned,
                  hints ? "no cached memory to be had: uncached" : "a driver without cached buffers: uncached, as before");
        }
    }
    check(!open_now(), "closed with it");
    close(fd);
    unlink(node);
    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
