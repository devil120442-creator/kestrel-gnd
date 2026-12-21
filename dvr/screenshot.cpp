#include "dvr/screenshot.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <sched.h>
#ifdef __linux__
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#endif

#include "hal/picture.hpp"

// The JPEG writer, this file's own copy of it (static: dvr/thumbnails.cpp
// has the AR9311 build's other one).
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "third_party/stb/stb_image_write.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace shot {

// ---- pixels ----

namespace {

inline uint8_t clamp8(int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); }

// One pixel, limited range, the matrix's four factors (x256).
struct Matrix { int rv, gu, gv, bu; };
constexpr Matrix kBt709{459, -55, -136, 541};
constexpr Matrix kBt601{409, -100, -208, 516};

inline void put(uint8_t* out, int y, int u, int v, const Matrix& m) {
    const int l = 298 * (y - 16) + 128;
    out[0] = clamp8((l + m.rv * (v - 128)) >> 8);
    out[1] = clamp8((l + m.gu * (u - 128) + m.gv * (v - 128)) >> 8);
    out[2] = clamp8((l + m.bu * (u - 128)) >> 8);
}

}  // namespace

void i420_to_rgb(const uint8_t* y, int ys, const uint8_t* u, int us, const uint8_t* v, int vs,
                 int sw, int sh, uint8_t* rgb, int w, int h, bool bt601) {
    const Matrix& m = bt601 ? kBt601 : kBt709;
    for (int oy = 0; oy < h; oy++) {
        const int sy = int(int64_t(oy) * sh / h);
        const uint8_t* yr = y + size_t(sy) * ys;
        const uint8_t* ur = u + size_t(sy / 2) * us;
        const uint8_t* vr = v + size_t(sy / 2) * vs;
        uint8_t* out = rgb + size_t(oy) * w * 3;
        for (int ox = 0; ox < w; ox++, out += 3) {
            const int sx = w == sw ? ox : int(int64_t(ox) * sw / w);
            put(out, yr[sx], ur[sx / 2], vr[sx / 2], m);
        }
    }
}

void nv12_to_rgb(const uint8_t* y, int ys, const uint8_t* uv, int uvs,
                 int sw, int sh, uint8_t* rgb, int w, int h, bool bt601) {
    const Matrix& m = bt601 ? kBt601 : kBt709;
    for (int oy = 0; oy < h; oy++) {
        const int sy = int(int64_t(oy) * sh / h);
        const uint8_t* yr = y + size_t(sy) * ys;
        const uint8_t* cr = uv + size_t(sy / 2) * uvs;
        uint8_t* out = rgb + size_t(oy) * w * 3;
        for (int ox = 0; ox < w; ox++, out += 3) {
            const int sx = w == sw ? ox : int(int64_t(ox) * sw / w);
            put(out, yr[sx], cr[sx & ~1], cr[sx | 1], m);
        }
    }
}

void blend_argb(const uint32_t* argb, int sw, int sh, uint8_t* rgb, int w, int h) {
    for (int oy = 0; oy < h; oy++) {
        const uint32_t* row = argb + size_t(int64_t(oy) * sh / h) * sw;
        uint8_t* out = rgb + size_t(oy) * w * 3;
        for (int ox = 0; ox < w; ox++, out += 3) {
            const uint32_t p = row[w == sw ? ox : int(int64_t(ox) * sw / w)];
            const unsigned a = p >> 24;
            if (!a) continue;                       // most of a HUD
            const unsigned r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
            if (a == 255) { out[0] = uint8_t(r); out[1] = uint8_t(g); out[2] = uint8_t(b); continue; }
            const unsigned k = 255 - a;
            out[0] = uint8_t((r * a + out[0] * k + 127) / 255);
            out[1] = uint8_t((g * a + out[1] * k + 127) / 255);
            out[2] = uint8_t((b * a + out[2] * k + 127) / 255);
        }
    }
}

bool jpeg(const uint8_t* rgb, int w, int h, int quality, std::vector<uint8_t>& out) {
    out.clear();
    if (!rgb || w < 1 || h < 1) return false;
    out.reserve(size_t(w) * h / 4);
    const int ok = stbi_write_jpg_to_func(
        [](void* ctx, void* p, int n) {
            auto& b = *static_cast<std::vector<uint8_t>*>(ctx);
            auto* v = static_cast<const uint8_t*>(p);
            b.insert(b.end(), v, v + n);
        },
        &out, w, h, 3, rgb, std::clamp(quality, 1, 100));
    if (!ok) out.clear();
    return ok && !out.empty();
}

long mem_available_kb() {
    FILE* f = fopen("/proc/meminfo", "re");
    if (!f) return 0;
    char line[128];
    long kb = 0;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "MemAvailable: %ld kB", &kb) == 1) break;
    fclose(f);
    return kb > 0 ? kb : 0;
}

// ---- the one picture ----

Shots::Shots() : Shots(Options()) {}
Shots::Shots(Options o) : o_(std::move(o)) {
    worker_ = std::thread([this] { run(); });
}
Shots::~Shots() {
    {
        std::lock_guard<std::mutex> lk(m_);
        quit_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

uint64_t Shots::now() const {
    if (o_.now) return o_.now();
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000 + uint64_t(ts.tv_nsec) / 1000;
}

bool Shots::valid_id(const std::string& id) {
    if (id.empty() || id.size() > 32) return false;
    for (unsigned char c : id)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_'))
            return false;
    return true;
}

void Shots::drop_parts() {
    std::vector<uint32_t>().swap(hud_);
    std::vector<uint8_t>().swap(nv12_);
    frame_.reset();
    hud_at_ = 0;
}

bool Shots::expire(uint64_t t) {
    if ((state_ == asked || state_ == composing) && t - since_ > o_.make_us) {
        const bool waited = state_ == asked;
        state_ = broken;
        why_ = "the receiver did not make the picture in time";
        done_at_ = t;
        gen_++;                             // one being put together is not kept
        drop_parts();
        want_ = false;
        want_video_ = false;
        return waited;
    }
    if ((state_ == done || state_ == broken) && t - done_at_ > o_.keep_us) {
        state_ = idle;
        jpeg_.reset();
        id_.clear();
        why_.clear();
    }
    return false;
}

Reply Shots::ask(const std::string& id) {
    Reply r;
    bool unwant = false, want = false;
    {
        std::lock_guard<std::mutex> lk(m_);
        const uint64_t t = now();
        unwant = expire(t);
        if (!valid_id(id)) {
            r.why = "no such picture";
        } else if (id == id_ && state_ != idle) {
            if (state_ == done) { r.kind = Reply::ready; r.jpeg = jpeg_; }
            else if (state_ == broken) r.why = why_;
            else r.kind = Reply::making;
        } else if (state_ == asked || state_ == composing || (started_ && t - last_start_ < o_.gap_us)) {
            r.kind = Reply::busy;
        } else {
            // A new one: the last one goes.
            jpeg_.reset();
            why_.clear();
            drop_parts();
            id_ = id;
            state_ = asked;
            since_ = last_start_ = t;
            started_ = true;
            gen_++;
            want_ = true;
            want = true;
            r.kind = Reply::making;
        }
    }
    if (unwant && on_want_) on_want_(false);
    if (want) {
        if (on_want_) on_want_(true);
        cv_.notify_all();
    }
    return r;
}

void Shots::give_hud(const uint32_t* argb, int w, int h) {
    if (!wanted() || !argb || w < 2 || h < 2 || w > 4096 || h > 2160) return;
    // Short of memory: every other pixel, each way.
    const long kb = o_.mem_kb ? o_.mem_kb() : mem_available_kb();
    const int div = kb > 0 && kb < o_.low_kb ? 2 : 1;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (state_ != asked || !hud_.empty() || !nv12_.empty()) return;
        out_w_ = w / div;
        out_h_ = h / div;
        hud_w_ = out_w_;
        hud_h_ = out_h_;
        hud_.resize(size_t(hud_w_) * hud_h_);
        if (div == 1) std::memcpy(hud_.data(), argb, hud_.size() * 4);
        else for (int y = 0; y < hud_h_; y++) {
            const uint32_t* in = argb + size_t(y) * div * w;
            uint32_t* out = hud_.data() + size_t(y) * hud_w_;
            for (int x = 0; x < hud_w_; x++) out[x] = in[x * div];
        }
        hud_at_ = now();
        want_ = false;
        want_video_ = true;
    }
    cv_.notify_all();
}

void Shots::give_video(const std::shared_ptr<DecodedUnit>& frame) {
    if (!wants_video() || !frame || frame->early) return;
    {
        // The decoder's thread: never waits for the worker.
        std::unique_lock<std::mutex> lk(m_, std::try_to_lock);
        if (!lk || state_ != asked || hud_.empty() || frame_) return;
        frame_ = frame;
        want_video_ = false;
    }
    cv_.notify_all();
}

void Shots::give_nv12(const uint8_t* nv12, int stride, int w, int h, bool bt601) {
    if (!wanted() || !nv12 || w < 2 || h < 2 || w > 4096 || h > 2160 || stride < w) return;
    const long kb = o_.mem_kb ? o_.mem_kb() : mem_available_kb();
    const int div = kb > 0 && kb < o_.low_kb ? 2 : 1;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (state_ != asked || !nv12_.empty() || !hud_.empty()) return;
        // Tight rows: w bytes of each, the chroma's (h + 1) / 2 rows after.
        const int ch = (h + 1) / 2, cw = (w + 1) & ~1;
        nv12_.resize(size_t(w) * h + size_t(cw) * ch);
        for (int y = 0; y < h; y++) std::memcpy(nv12_.data() + size_t(y) * w, nv12 + size_t(y) * stride, size_t(w));
        const uint8_t* uv = nv12 + size_t(stride) * h;
        for (int y = 0; y < ch; y++)
            std::memcpy(nv12_.data() + size_t(w) * h + size_t(y) * cw, uv + size_t(y) * stride, size_t(std::min(cw, stride)));
        nv12_w_ = w;
        nv12_h_ = h;
        nv12_601_ = bt601;
        out_w_ = w / div;
        out_h_ = h / div;
        want_ = false;
    }
    cv_.notify_all();
}

void Shots::fail(const std::string& why) {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (state_ != asked) return;
        state_ = broken;
        why_ = why;
        done_at_ = now();
        drop_parts();
        want_ = false;
        want_video_ = false;
    }
    if (on_want_) on_want_(false);
}

bool Shots::parts_ready(uint64_t t) const {
    return !nv12_.empty() || (!hud_.empty() && (frame_ || t - hud_at_ >= o_.video_us));
}

namespace {

// A decoded picture's three planes into rgb, w x h. False for one this
// cannot read (the HUD then stands over black).
bool video_to_rgb(const DecodedUnit& f, uint8_t* rgb, int w, int h) {
    if (f.early || !f.width || !f.height || !f.data[0] || !f.data[1] || !f.data[2] ||
        f.linesize[0] < int(f.width) || f.linesize[1] < int((f.width + 1) / 2) || f.linesize[2] < int((f.width + 1) / 2))
        return false;
#ifdef __linux__
    dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
    if (f.has_prime_fd && ioctl(f.prime_fd, DMA_BUF_IOCTL_SYNC, &sync) < 0) return false;
#endif
    i420_to_rgb(f.data[0], f.linesize[0], f.data[1], f.linesize[1], f.data[2], f.linesize[2],
                int(f.width), int(f.height), rgb, w, h);
#ifdef __linux__
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
    if (f.has_prime_fd) ioctl(f.prime_fd, DMA_BUF_IOCTL_SYNC, &sync);
#endif
    return true;
}

}  // namespace

void Shots::run() {
#ifdef __linux__
    pthread_setname_np(pthread_self(), "screenshot");
#endif
    // Ordinary scheduling, whatever the thread that made this one runs at.
    sched_param p{};
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &p);
    std::unique_lock<std::mutex> lk(m_);
    for (;;) {
        if (quit_) return;
        const uint64_t t = now();
        bool unwant = expire(t);
        if (state_ == asked && parts_ready(t)) {
            state_ = composing;
            want_ = false;
            want_video_ = false;
            const uint64_t gen = gen_;
            std::vector<uint32_t> hud = std::move(hud_);
            std::vector<uint8_t> nv12 = std::move(nv12_);
            std::shared_ptr<DecodedUnit> frame = std::move(frame_);
            const int hw = hud_w_, hh = hud_h_, nw = nv12_w_, nh = nv12_h_, w = out_w_, h = out_h_;
            const bool bt601 = nv12_601_;
            drop_parts();
            lk.unlock();
            if (on_want_) on_want_(false);

            std::vector<uint8_t> out;
            std::string why;
            try {
                const auto t0 = std::chrono::steady_clock::now();
                std::vector<uint8_t> rgb(size_t(w) * h * 3);        // black
                bool video = false;
                if (!nv12.empty()) {
                    nv12_to_rgb(nv12.data(), nw, nv12.data() + size_t(nw) * nh, (nw + 1) & ~1, nw, nh, rgb.data(), w, h, bt601);
                    std::vector<uint8_t>().swap(nv12);
                    video = true;
                } else {
                    // The picture fills the UI's rectangle (Picture Size
                    // shrinks both alike). Its buffer goes back to the
                    // decoder before the slow part.
                    if (frame) video = video_to_rgb(*frame, rgb.data(), w, h);
                    frame.reset();
                    blend_argb(hud.data(), hw, hh, rgb.data(), w, h);
                    std::vector<uint32_t>().swap(hud);
                }
                if (!jpeg(rgb.data(), w, h, o_.quality, out)) why = "the picture could not be compressed";
                else printf("screenshot: %dx%d%s, %zu bytes, %lld ms\n", w, h, video ? "" : " (no video)", out.size(),
                            (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
            } catch (const std::exception& e) {
                why = std::string("not enough memory for the picture (") + e.what() + ")";
                out.clear();
            }
            frame.reset();

            lk.lock();
            if (gen == gen_ && state_ == composing) {
                if (why.empty()) { jpeg_ = std::make_shared<const std::vector<uint8_t>>(std::move(out)); state_ = done; }
                else { why_ = why; state_ = broken; fprintf(stderr, "screenshot: %s\n", why.c_str()); }
                done_at_ = now();
            }
            continue;
        }
        if (unwant) {
            lk.unlock();
            if (on_want_) on_want_(false);
            lk.lock();
            continue;
        }
        // Nothing asked or kept: until someone asks. Else a look every 50 ms
        // (a part given wakes it sooner): what is waited for, and what grows old.
        if (state_ == idle) cv_.wait(lk, [&] { return quit_ || state_ != idle; });
        else cv_.wait_for(lk, std::chrono::milliseconds(50));
    }
}

Shots& box() {
    static Shots shots;
    return shots;
}

}  // namespace shot
