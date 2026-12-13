#include "hud/ar_vision.hpp"

#include <sys/mman.h>
#include <sys/resource.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#include <cstring>
#include <cstdio>

#include "base/time_util.h"
#include "hal/picture.hpp"

namespace {
constexpr int kTargetW = 480;        // the luma is shrunk to about this wide
constexpr double kMaxGapS = 0.25;    // two pictures farther apart are not a pair
}  // namespace

ArVision::~ArVision() { stop(); }

void ArVision::stop() {
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!started_) return;
        quit_ = true;
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    std::lock_guard<std::mutex> l(mu_);
    started_ = false;
    quit_ = false;
}

bool ArVision::idle() const {
    std::lock_guard<std::mutex> l(mu_);
    return !busy_ && !have_job_ && !off_;
}

bool ArVision::submit(const std::shared_ptr<DecodedUnit>& pic, std::shared_ptr<void> keep, double t, const ar::Quat& q,
                      double hfov_deg) {
    {
        std::lock_guard<std::mutex> l(mu_);
        if (off_ || busy_ || have_job_) return false;
        if (!started_) {
            started_ = true;
            th_ = std::thread([this] { run(); });
        }
        job_.pic = pic;
        job_.keep = std::move(keep);
        job_.t = t;
        job_.q = q;
        job_.hfov = hfov_deg;
        have_job_ = true;
    }
    cv_.notify_one();
    return true;
}

void ArVision::drain(std::vector<Reading>* out) {
    std::lock_guard<std::mutex> l(mu_);
    out->swap(out_);
    out_.clear();
}

// The picture's luma (NV12's first plane, through its dma-buf), each output pixel the mean
// of the middle 2x2 of its block: a quarter of the reads of a full mean, and smooth enough
// to follow.
bool ArVision::shrink(const Job& j, std::vector<uint8_t>* grey, int* w, int* h) {
    const DecodedUnit& p = *j.pic;
    if (!p.has_prime_fd || p.prime_fd < 0 || !p.pitches[0] || !p.width || !p.height) return false;
    constexpr uint32_t kNv12 = 'N' | 'V' << 8 | '1' << 16 | (uint32_t)'2' << 24;   // DRM_FORMAT_NV12
    if (p.drm_pixel_format && p.drm_pixel_format != kNv12) return false;
    const int f = std::max(1, (int)p.width / kTargetW);
    *w = (int)p.width / f;
    *h = (int)p.height / f;
    if (*w < 160 || *h < 90) return false;
    const size_t len = (size_t)p.offsets[0] + (size_t)p.pitches[0] * p.height;
    const uint8_t* m = mapped(p.prime_fd, p.buf_epoch, len);
    if (!m) {
        if (++map_fails_ == 3) {
            perror("ar vision: the picture cannot be read (mmap)");
            std::lock_guard<std::mutex> l(mu_);
            off_ = true;
        }
        return false;
    }
    map_fails_ = 0;
    const uint8_t* y = m + p.offsets[0];
    grey->resize((size_t)*w * *h);
    // The decoder's buffer is slow to read byte by byte (82 ms a picture, read in place):
    // the two rows each output row needs are copied out whole first, then read from here.
    const int o = f >= 2 ? f / 2 - 1 : 0, step = f >= 2 ? 1 : 0;
    const size_t row_len = (size_t)*w * f;
    rows_.resize(row_len * 2);
    for (int r = 0; r < *h; r++) {
        const uint8_t* src = y + (size_t)(r * f + o) * p.pitches[0];
        std::memcpy(rows_.data(), src, row_len);
        if (step) std::memcpy(rows_.data() + row_len, src + p.pitches[0], row_len);
        const uint8_t* a = rows_.data() + o;
        const uint8_t* b = step ? a + row_len : a;
        uint8_t* d = &(*grey)[(size_t)r * *w];
        for (int c = 0; c < *w; c++, a += f, b += f) d[c] = (uint8_t)((a[0] + a[step] + b[0] + b[step] + 2) >> 2);
    }
    return true;
}

const uint8_t* ArVision::mapped(int fd, uint32_t epoch, size_t len) {
    if (epoch != maps_epoch_ || maps_.size() > 32) {   // other buffers now: the numbers mean other memory
        unmap_all();
        maps_epoch_ = epoch;
    }
    for (const Map& m : maps_)
        if (m.fd == fd && m.len == len) return m.p;
    void* p = mmap(nullptr, len, PROT_READ, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) return nullptr;
    maps_.push_back({ fd, len, (const uint8_t*)p });
    return (const uint8_t*)p;
}

void ArVision::unmap_all() {
    for (const Map& m : maps_) munmap((void*)m.p, m.len);
    maps_.clear();
}

void ArVision::run() {
    pthread_setname_np(pthread_self(), "ar-vision");
    // Started by the HUD's thread, whose real-time scheduling (SCHED_FIFO 30) and processor
    // (the first) it would inherit: it then ran ahead of nothing but beside the HUD, which
    // got a turn only when this paused - 6 pictures a second drawn. Ordinary scheduling,
    // below everything the picture needs, and on the processors neither the HUD (the
    // first) nor the renderer and the decoder (the last) are kept on.
    {
        struct sched_param sp = {};
        pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
        const long n = sysconf(_SC_NPROCESSORS_ONLN);
        cpu_set_t set;
        CPU_ZERO(&set);
        if (n >= 4) for (long c = 1; c < n - 1; c++) CPU_SET((int)c, &set);
        else for (long c = 0; c < std::max(1L, n); c++) CPU_SET((int)c, &set);
        pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
        setpriority(PRIO_PROCESS, 0, 10);
    }
    ar::FlowConfig fc;
    fc.max_corners = 120;
    fc.levels = 3;    // the search starts from the gyro's turn: three levels reach far enough
    fc.iters = 10;
    tracker_.configure(fc);
    std::vector<uint8_t> grey;
    std::vector<ar::TrackedPoint> pairs;
    uint64_t log_us = get_time_us(), work_us = 0, read_us = 0;
    int n_pairs = 0, n_read = 0, sum_used = 0;
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait(l, [&] { return quit_ || have_job_; });
            if (quit_) { unmap_all(); return; }
            j = std::move(job_);
            job_ = Job();
            have_job_ = false;
            busy_ = true;
        }
        const uint64_t t0 = get_time_us();
        int w = 0, h = 0;
        const bool ok = shrink(j, &grey, &w, &h);
        read_us += get_time_us() - t0;
        j.keep.reset();   // the buffer is free again
        j.pic.reset();
        if (ok) {
            const ar::Lens lens = ar::Lens::fisheye_hfov(w, h, j.hfov);
            const bool pair = have_prev_ && j.t > prev_t_ && j.t - prev_t_ < kMaxGapS;
            const ar::Quat turn0 = motion::qmul(motion::qconj(prev_q_), j.q);   // first-from-second camera
            if (!pair) tracker_.reset();
            const bool tracked = tracker_.step(grey.data(), nullptr, w, h, &pairs, [&](float x, float y, float* gx, float* gy) {
                return pair && ar::turned_pixel(lens, turn0, x, y, gx, gy);
            });
            ar::TravelFit fit;
            if (pair && tracked && ar::fit_travel(lens, pairs, turn0, &fit)) {
                std::lock_guard<std::mutex> l(mu_);
                if (out_.size() < 64)
                    out_.push_back({ prev_t_, j.t, fit.dir, fit.used, fit.parallax90_px / lens.f / ar::kDeg });
                n_read++;
                sum_used += fit.used;
            }
            if (pair) n_pairs++;
            have_prev_ = true;
            prev_t_ = j.t;
            prev_q_ = j.q;
        }
        const uint64_t t1 = get_time_us();
        work_us += t1 - t0;
        if (t1 - log_us > 10000000) {   // every 10 s: what it costs and what it reads
            if (n_pairs)
                printf("ar vision: %.1f pairs/s, %.1f ms each (%.1f reading the picture), %d of %d read, %d points agreeing\n",
                       n_pairs / ((t1 - log_us) * 1e-6), work_us * 1e-3 / n_pairs, read_us * 1e-3 / n_pairs, n_read, n_pairs,
                       n_read ? sum_used / n_read : 0);
            log_us = t1;
            work_us = read_us = 0;
            n_pairs = n_read = sum_used = 0;
        }
        std::lock_guard<std::mutex> l(mu_);
        busy_ = false;
    }
}
