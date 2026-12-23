#include <atomic>
#include "hal/v4l2/vdec_v4l2.hpp"
#include "hal/analog_view.hpp"
#include "hal/side_bands.hpp"
#include "base/time_util.h"
#include "base/ltrace.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <stdexcept>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {
// A picture's compressed bytes, at most: the driver keeps a ring of four
// times this besides the buffers, all from the codec's pool (107 MB on the
// P1 ground units, where 4 MB here held 32 MB). A 1080p keyframe is a few
// hundred KB.
constexpr unsigned max_buffers = 32, packet_bytes = 1024 * 1024;
// Native SDIO delivers several complete pictures in a single read. Capacity is
// burst tolerance, not a playout delay: the decoder drains immediately.
// Picture count alone does not measure latency: narrow-band SDIO can deliver
// dozens of tiny pictures together. Age/bytes are the normal backlog limits;
// this count cap only bounds metadata for pathological tiny access units.
constexpr size_t pending_frames = 128, pending_bytes = 8 * 1024 * 1024;
constexpr uint64_t pending_age_us = 150000;
// A picture fed by reference is held in the radio's pool (base/video_pool)
// while this many buffers stay free for the radio and the DVR, else copied:
// the DVR's own rule (dvr/recording_target.hpp, kRecordingPoolReserve), so a
// burst here never leaves the radio without a buffer for the next picture.
constexpr int pool_reserve = 8;
constexpr auto output_type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
constexpr auto capture_type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
uint64_t now_us() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
}
int ioctl_retry(int fd, unsigned long op, void *p) {
    int r;
    do {
        r = ioctl(fd, op, p);
    } while (r < 0 && errno == EINTR);
    return r;
}
void checked(int fd, unsigned long op, void *p, const char *name) {
    if (ioctl_retry(fd, op, p) < 0)
        throw std::runtime_error(std::string(name) + ": " + strerror(errno));
}
struct Mapping {
    void *ptr = MAP_FAILED;
    size_t size = 0;
    int prime_fd = -1;
    ~Mapping() {
        if (prime_fd >= 0)
            close(prime_fd);
        if (ptr != MAP_FAILED)
            munmap(ptr, size);
    }
};
struct Device {
    int fd = -1;
    bool output_on = false, capture_on = false;
    ~Device() {
        // STREAMOFF precedes unmapping, including exceptions.
        auto t = output_type;
        if (output_on)
            ioctl_retry(fd, VIDIOC_STREAMOFF, &t);
        t = capture_type;
        if (capture_on)
            ioctl_retry(fd, VIDIOC_STREAMOFF, &t);
        if (fd >= 0)
            close(fd);
    }
};
unsigned allocate(int fd, v4l2_buf_type type, unsigned count,
                  std::array<std::shared_ptr<Mapping>, max_buffers> &maps) {
    v4l2_requestbuffers r{};
    r.type = type;
    r.memory = V4L2_MEMORY_MMAP;
    r.count = count;
    checked(fd, VIDIOC_REQBUFS, &r, "request buffers");
    if (!r.count || r.count > max_buffers)
        throw std::runtime_error("invalid V4L2 buffer count");
    for (unsigned i = 0; i < r.count; ++i) {
        v4l2_plane p{};
        v4l2_buffer b{};
        b.type = type;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        b.length = 1;
        b.m.planes = &p;
        checked(fd, VIDIOC_QUERYBUF, &b, "query buffer");
        maps[i] = std::make_shared<Mapping>();
        maps[i]->size = p.length;
        maps[i]->ptr = mmap(nullptr, p.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, p.m.mem_offset);
        if (maps[i]->ptr == MAP_FAILED)
            throw std::runtime_error("map V4L2 buffer");
        if (type == capture_type) {
            v4l2_exportbuffer exported{};
            exported.type = type;
            exported.index = i;
            exported.flags = O_CLOEXEC | O_RDWR;
            checked(fd, VIDIOC_EXPBUF, &exported, "export decoded DMA-BUF");
            maps[i]->prime_fd = exported.fd;
        }
    }
    return r.count;
}
void queue(int fd, v4l2_buf_type type, unsigned index, size_t size, size_t used, uint64_t pts = 0) {
    v4l2_plane p{};
    p.length = size;
    p.bytesused = used;
    v4l2_buffer b{};
    b.type = type;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = index;
    b.length = 1;
    b.m.planes = &p;
    b.timestamp.tv_sec = pts / 1000000;
    b.timestamp.tv_usec = pts % 1000000;
    checked(fd, VIDIOC_QBUF, &b, "queue buffer");
}
} // namespace
VdecV4l2::Place VdecV4l2::place(unsigned w, unsigned h, int pct) {
    if (pct >= 100 || pct < 50 || w < 64 || h < 64) return {0, 0, w, h};
    Place p;
    p.w = w * unsigned(pct) / 100 & ~15u;
    p.h = h * unsigned(pct) / 100 & ~1u;
    p.x = (w - p.w) / 2 & ~63u;
    p.y = (h - p.h) / 2 & ~1u;
    return p;
}
VdecV4l2::Place VdecV4l2::fit(unsigned w, unsigned h, unsigned screen_w, unsigned screen_h, int pct) {
    const Place whole{0, 0, w, h};
    if (!screen_w || !screen_h) screen_w = w, screen_h = h;
    const Place ui = place(screen_w, screen_h, pct);
    if (ui.w == screen_w && ui.h == screen_h) return whole;
    if (w == screen_w && h == screen_h) return ui;
    // v screen pixels in picture pixels, to the nearest multiple of step;
    // false when that lands more than 2 screen pixels from v.
    auto map = [](unsigned v, unsigned pic, unsigned scr, unsigned step, unsigned& out) {
        const uint64_t n = (uint64_t(v) * pic + scr / 2) / scr;
        out = unsigned((n + step / 2) / step * step);
        const int64_t err = int64_t(out) * scr - int64_t(v) * pic;
        return (err < 0 ? -err : err) <= int64_t(2) * pic;
    };
    Place p;
    if (!map(ui.x, w, screen_w, 64, p.x) || !map(ui.w, w, screen_w, 16, p.w) ||
        !map(ui.y, h, screen_h, 2, p.y) || !map(ui.h, h, screen_h, 2, p.h) ||
        p.w < 64 || p.h < 64 || p.x + p.w > w || p.y + p.h > h)
        return whole;
    return p;
}
VdecV4l2::Place VdecV4l2::fit_4x3(unsigned w, unsigned h, unsigned screen_w, unsigned screen_h, int pct) {
    const Place whole{0, 0, w, h};
    if (!w || !h || !screen_w || !screen_h || 3 * screen_w <= 4 * screen_h) return whole;
    const Place ui = place(screen_w, screen_h, pct);
    // Twice the UI's middle, and the 4:3 width as high as the UI, in the buffer's columns.
    const unsigned middle2 = unsigned(uint64_t(2 * ui.x + ui.w) * w / screen_w);
    const unsigned most = unsigned(uint64_t(ui.h) * 4 * w / (3 * uint64_t(screen_w)));
    for (unsigned x = 0; 2 * x < middle2; x += 64) {
        Place p;
        p.x = x;
        p.w = (middle2 - 2 * x + 8) & ~15u;
        if (p.w > most) continue;
        p.h = unsigned(uint64_t(p.w) * 3 * screen_w * h / (4 * uint64_t(w) * screen_h) + 1) & ~1u;
        p.y = unsigned((uint64_t(2 * ui.y + ui.h) * h / screen_h - p.h) / 2) & ~1u;
        if (p.w < 64 || p.h < 64 || p.x + p.w > w || p.y + p.h > h) break;
        return p;
    }
    return whole;
}
VdecV4l2::Shown VdecV4l2::shown(unsigned w, unsigned h, unsigned stride, unsigned screen_w, unsigned screen_h,
                                int pct, bool shrink, bool four_three) {
    // No wider than a row of the buffer: the screen refuses it (1152x864 on a
    // 1280x720 screen) - it stretches what there is instead.
    const unsigned most = shrink ? std::min(screen_w, stride) : w;
    hal::SideBands b;
    if (four_three && 9 * screen_w == 16 * screen_h && hal::SideBands::of(stride, most, &b)) {
        const unsigned rows = shrink ? screen_h : hal::SideBands::whole_rows(h);
        if (pct >= 100) return {b.canvas_w, rows, {b.x, 0, b.w, rows}};
        return {b.canvas_w, rows, fit_4x3(b.canvas_w, rows, screen_w, screen_h, pct)};
    }
    if (four_three) {
        const unsigned rows = shrink ? screen_h : h;
        return {most, rows, fit_4x3(most, rows, screen_w, screen_h, pct)};
    }
    if (shrink) return {most, screen_h, fit(most, screen_h, screen_w, screen_h, pct)};
    return {w, h, fit(w, h, screen_w, screen_h, pct)};
}
// The fpvOS wave5 controls (kernel patches 0037 and the scaler's).
constexpr uint32_t cid_offset_y = V4L2_CID_CODEC_BASE | 0x1f01, cid_offset_cb = V4L2_CID_CODEC_BASE | 0x1f02,
                   cid_offset_cr = V4L2_CID_CODEC_BASE | 0x1f03, cid_scale_w = V4L2_CID_CODEC_BASE | 0x1f04,
                   cid_scale_h = V4L2_CID_CODEC_BASE | 0x1f05;
VdecV4l2::VdecV4l2(VideoCodec codec, std::string device, std::shared_ptr<hal::FrameSink> sink,
                   std::atomic<bool> *stop, bool offline)
    : offline_(offline), codec_(codec), device_(std::move(device)), sink_(std::move(sink)), stop_(stop),
      wake_fd_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}
VdecV4l2::~VdecV4l2() {
    cleanup();
    if (wake_fd_ >= 0) close(wake_fd_);
}
void VdecV4l2::wake() {
    if (wake_fd_ < 0) return;
    const uint64_t one = 1;
    if (write(wake_fd_, &one, sizeof(one)) < 0 && errno != EAGAIN) { /* full counter: already woken */ }
}
void VdecV4l2::cleanup() { quit_ = true; }
void VdecV4l2::feed_packet_to_decoder(void *data, int len, int64_t pts, uint64_t recv, uint8_t nal,
                                      uint32_t enc, uint32_t proc, bool key) {
    enqueue(static_cast<const uint8_t *>(data), len, nullptr, pts, recv, nal, enc, proc, key);
}
void VdecV4l2::feed_picture(const bus::PictureRef &pic, int64_t pts, uint64_t recv, uint8_t nal,
                            uint32_t enc, uint32_t proc) {
    if (pic)
        enqueue(pic->data(), int(pic->len), &pic, pts, recv, nal, enc, proc, false);
}
void VdecV4l2::enqueue(const uint8_t *data, int len, const bus::PictureRef *pic, int64_t pts, uint64_t recv,
                       uint8_t nal, uint32_t enc, uint32_t proc, bool key) {
    if (len <= 0 || quit_ || failed_)
        return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (unsigned(len) > packet_bytes) {
        // Past the decoder's buffers: lost, and what comes after it with it.
        if (!oversized_in_++)
            fprintf(stderr, "v4l2: a %d-byte picture past the %u-byte buffers - waiting for a keyframe\n", len,
                    packet_bytes);
        ready_ = false;
        ++dropped_;
        return;
    }
    const bool hevc = codec_ == VideoCodec::H265;
    int parameter = hevc ? (nal >= 32 && nal <= 34 ? nal - 32 : -1) : (nal == 7 ? 0 : nal == 8 ? 1 : -1);
    if (parameter >= 0) {
        if (len <= 65536)
            parameters_[parameter].assign(data, data + len);
        return;
    }
    if (hevc ? nal > 31 : nal != 1 && nal != 5)
        return;
    key = key || keyframe_nal(codec_, nal);
    if (!ready_ && !key) {
        ++dropped_;
        return;
    }
    Packet p;
    if (key) {
        const unsigned count = hevc ? 3 : 2;
        for (unsigned i = 0; i < count; ++i)
            if (parameters_[i].empty()) {
                ready_ = false;
                return;
            }
        for (unsigned i = 0; i < count; ++i)
            p.bytes.insert(p.bytes.end(), parameters_[i].begin(), parameters_[i].end());
    }
    if (p.bytes.size() + size_t(len) > packet_bytes) {
        ready_ = false;
        ++dropped_;
        return;
    }
    // The picture's bytes are copied once, into the OUTPUT buffer, when the
    // pool can spare its buffer until then; else here, as any packet is.
    if (pic && (*pic)->pool && (*pic)->pool->free_count() >= pool_reserve)
        p.pic = *pic;
    else
        p.bytes.insert(p.bytes.end(), data, data + len);
    size_t bytes = p.size();
    for (const auto& queued : packets_) bytes += queued.size();
    const uint64_t age = packets_.empty() ? 0 : now_us() - packets_.front().timing.decode_start_us;
    if (packets_.size() >= pending_frames || bytes > pending_bytes || (!file_ && age > pending_age_us)) {
        const auto overflows = ++overflows_;
        if (overflows == 1 || overflows % 10 == 0)
            fprintf(stderr, "v4l2: queue overflow=%llu pending=%zu bytes=%zu oldest=%.1fms; waiting for keyframe\n",
                    (unsigned long long)overflows, packets_.size(), bytes, age / 1000.0);
        dropped_ += packets_.size();
        packets_.clear();
        ready_ = false;
        if (!key) { ++dropped_; return; }
    }
    p.pts = pts;
    p.timing = {recv, now_us(), enc, proc, key, next_slice_times_};
    if (p.pic) ++held_;
    else if (pic) ++copied_;
    packets_.push_back(std::move(p));
    if (packets_.size() > peak_pending_) peak_pending_ = packets_.size();
    ready_ = true;
    wake();
}
void VdecV4l2::pause_input(bool on) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (paused_ && !on) {
        const uint64_t now = now_us();
        for (auto& p : packets_) p.timing.decode_start_us = now;
    }
    paused_ = on;
}
void VdecV4l2::run_frame() {
    try {
        decode();
    } catch (const std::exception &e) {
        failed_ = true;
        ready_ = false;
        fprintf(stderr, "v4l2: %s\n", e.what());
    }
    sink_->request_flush();
    printf("v4l2: decoded=%llu dropped=%llu queue_overflows=%llu capture_errors=%llu\n",
           (unsigned long long)frames_.load(), (unsigned long long)dropped_.load(),
           (unsigned long long)overflows_.load(), (unsigned long long)capture_errors_.load());
}
void VdecV4l2::decode() {
    // Mappings outlive the device stream and any frames held by the presenter.
    std::array<std::shared_ptr<Mapping>, max_buffers> out{}, cap{};
    Device dev;
    dev.fd = open(device_.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (dev.fd < 0)
        throw std::runtime_error("cannot open decoder " + device_);
    v4l2_capability caps{};
    checked(dev.fd, VIDIOC_QUERYCAP, &caps, "decoder identity");
    printf("v4l2: driver=%s card=%s\n", caps.driver, caps.card);
    const auto flags = caps.capabilities & V4L2_CAP_DEVICE_CAPS ? caps.device_caps : caps.capabilities;
    if (!(flags & V4L2_CAP_VIDEO_M2M_MPLANE) || !(flags & V4L2_CAP_STREAMING))
        throw std::runtime_error("decoder requires streaming multiplanar M2M");
    v4l2_event_subscription sub{};
    sub.type = V4L2_EVENT_SOURCE_CHANGE;
    checked(dev.fd, VIDIOC_SUBSCRIBE_EVENT, &sub, "subscribe source change");
    v4l2_format fmt{};
    fmt.type = output_type;
    fmt.fmt.pix_mp.pixelformat = codec_ == VideoCodec::H265 ? V4L2_PIX_FMT_HEVC : V4L2_PIX_FMT_H264;
    fmt.fmt.pix_mp.width = 1920;
    fmt.fmt.pix_mp.height = 1080;
    fmt.fmt.pix_mp.plane_fmt[0].sizeimage = offline_ ? 2 * 1024 * 1024 : packet_bytes;
    checked(dev.fd, VIDIOC_S_FMT, &fmt, "compressed format");
    const unsigned nout = allocate(dev.fd, output_type, offline_ ? 1 : 4, out);
    std::array<bool, max_buffers> busy{}, held{};
    std::unordered_map<uint64_t, timing_stats> stamps;
    unsigned ncap = 0, stride = 0, coded_height = 0, width = 0, height = 0, left = 0, top = 0;
    unsigned shown_w = 0, shown_h = 0;   // what each picture is handed on as
    uint64_t last_progress = now_us(), last_report = last_progress, last_submit = 0;
    while (!*stop_ && !quit_) {
        // Only this thread dequeues and requeues buffers. frame_ref pins each
        // mmap until the presenter releases it; no ioctl runs from a deleter.
        if (dev.capture_on)
            for (unsigned i = 0; i < ncap; ++i)
                if (held[i] && cap[i].use_count() == 1) {
                    queue(dev.fd, capture_type, i, cap[i]->size, 0);
                    held[i] = false;
                }
        if (dev.output_on)
            for (;;) {
                v4l2_plane p{};
                v4l2_buffer b{};
                b.type = output_type;
                b.memory = V4L2_MEMORY_MMAP;
                b.length = 1;
                b.m.planes = &p;
                if (ioctl_retry(dev.fd, VIDIOC_DQBUF, &b) < 0) {
                    if (errno == EAGAIN)
                        break;
                    throw std::runtime_error("dequeue compressed buffer");
                }
                if (b.index >= nout)
                    throw std::runtime_error("invalid compressed buffer index");
                busy[b.index] = false;
            }
        for (unsigned i = 0; i < nout; ++i)
            if (!busy[i]) {
                Packet p;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (packets_.empty())
                        break;
                    // Too old by the time the decoder can take it (it was
                    // stalled, or nothing came after to push it out): the
                    // queue goes, as enqueue() does it, and decoding starts
                    // again at a keyframe - never a picture seconds late.
                    const uint64_t age = now_us() - packets_.front().timing.decode_start_us;
                    if (!offline_ && !file_ && !paused_ && age > pending_age_us) {
                        const auto overflows = ++overflows_;
                        if (overflows == 1 || overflows % 10 == 0)
                            fprintf(stderr, "v4l2: queue stale=%llu pending=%zu oldest=%.1fms; waiting for keyframe\n",
                                    (unsigned long long)overflows, packets_.size(), age / 1000.0);
                        if (age > peak_wait_us_) peak_wait_us_ = age;
                        dropped_ += packets_.size();
                        packets_.clear();
                        ready_ = false;
                        break;
                    }
                    p = std::move(packets_.front());
                    packets_.pop_front();
                }
                const auto wait = now_us() - p.timing.decode_start_us;
                if (wait > peak_wait_us_) peak_wait_us_ = wait;
                const size_t used = p.size();
                if (used > out[i]->size) {
                    // A picture the driver's buffer cannot take is dropped,
                    // not the decoder: the next keyframe starts it again.
                    std::lock_guard<std::mutex> lock(mutex_);
                    const auto oversized = ++oversized_;
                    if (oversized == 1 || oversized % 10 == 0)
                        fprintf(stderr, "v4l2: picture of %zu bytes over the %zu-byte buffer dropped (%llu); waiting for keyframe\n",
                                used, size_t(out[i]->size), (unsigned long long)oversized);
                    ++dropped_;
                    dropped_ += packets_.size();
                    packets_.clear();
                    ready_ = false;
                    break;
                }
                // Parameter sets first (a keyframe), then the picture: from the
                // pool where it was held, which this packet then lets go of.
                memcpy(out[i]->ptr, p.bytes.data(), p.bytes.size());
                if (p.pic)
                    memcpy(static_cast<uint8_t *>(out[i]->ptr) + p.bytes.size(), p.pic->data(), p.pic->len);
                p.pic.reset();
                // Monotonically unique timestamps associate output with input even
                // when radio PTS is zero; frame timing remains the original values.
                uint64_t stamp = uint64_t(p.pts) + 1;
                stamps[stamp] = p.timing;
                if (stamps.size() > 128)
                    stamps.clear();
                const auto submit = now_us();
                // Whole pictures: every slice of it goes in now (the stats'
                // Dec wait is the slice waiting for the rest of its picture).
                slices_to_decoder(p.timing.slices.get(), submit);
                // Input again after a gap (the link's outage): the decoder had
                // nothing to make progress with meanwhile, so its stall counts
                // from now - not a restart at the first picture after it.
                if (submit - last_submit > 1000000) last_progress = submit;
                last_submit = submit;
                queue(dev.fd, output_type, i, out[i]->size, used, stamp);
                if (ltrace::on()) ltrace::rec(ltrace::kDecPut, submit, uint32_t(p.pts), now_us());
                busy[i] = true;
                if (!dev.output_on) {
                    auto t = output_type;
                    checked(dev.fd, VIDIOC_STREAMON, &t, "start compressed stream");
                    dev.output_on = true;
                    last_progress = now_us();
                }
            }
        // The device's output, or a packet queued (wake_fd_): whichever first.
        pollfd poller[2] = {{dev.fd, short(POLLIN | POLLPRI), 0}, {wake_fd_, POLLIN, 0}};
        const int nfds = wake_fd_ >= 0 ? 2 : 1;
        if (!dev.output_on) {
            if (poll(poller + 1, wake_fd_ >= 0 ? 1 : 0, 2) < 0 && errno != EINTR)
                throw std::runtime_error("decoder poll");
            if (wake_fd_ >= 0) { uint64_t n; if (read(wake_fd_, &n, sizeof(n)) < 0) { /* not signalled */ } }
            continue;
        }
        if (poll(poller, nfds, 5) < 0 && errno != EINTR)
            throw std::runtime_error("decoder poll");
        if (nfds == 2 && (poller[1].revents & POLLIN)) { uint64_t n; if (read(wake_fd_, &n, sizeof(n)) < 0) { /* raced */ } }
        v4l2_event ev{};
        while (ioctl_retry(dev.fd, VIDIOC_DQEVENT, &ev) == 0)
            if (ev.type == V4L2_EVENT_SOURCE_CHANGE) {
                // Reconfiguration needs a completely new capture generation. Until
                // that is implemented, fail visibly instead of recycling old buffers.
                if (dev.capture_on)
                    throw std::runtime_error("decoder resolution changed; restart receiver");
                fmt = {};
                fmt.type = capture_type;
                checked(dev.fd, VIDIOC_G_FMT, &fmt, "decoded format");
                fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_YUV420;
                checked(dev.fd, VIDIOC_S_FMT, &fmt, "I420 format");
                v4l2_selection sel{};
                sel.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                sel.target = V4L2_SEL_TGT_COMPOSE_DEFAULT;
                checked(dev.fd, VIDIOC_G_SELECTION, &sel, "visible rectangle");
                stride = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;
                coded_height = fmt.fmt.pix_mp.height;
                width = sel.r.width;
                height = sel.r.height;
                left = sel.r.left;
                top = sel.r.top;
                if (fmt.fmt.pix_mp.pixelformat != V4L2_PIX_FMT_YUV420 || fmt.fmt.pix_mp.num_planes != 1 ||
                    !stride || stride > 8192 || !coded_height || coded_height > 4320 || !width || !height ||
                    ((stride | coded_height | width | height | left | top) & 1) ||
                    uint64_t(left) + width > stride || uint64_t(top) + height > coded_height)
                    throw std::runtime_error("unsupported I420 geometry");
                v4l2_control c{};
                c.id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE;
                checked(dev.fd, VIDIOC_G_CTRL, &c, "capture buffer minimum");
                if (c.value < 1 || c.value > int(max_buffers) - 3)
                    throw std::runtime_error("capture pool too large");
                // Picture Size: the decoder's scaler writes the picture
                // smaller, centred; the rest of each buffer stays black.
                const int pct = picture_scale_.load();
                const unsigned screen_w = screen_w_.load(), screen_h = screen_h_.load();
                // A screen that cannot shrink: the decoder writes the picture
                // at the screen's size, the rest of the buffer unseen.
                const bool shrink = must_shrink(width, height, screen_w, screen_h, screen_scales_down_.load());
                // An air unit's 4:3 picture: undistorted, black at its sides.
                const bool four_three = hal::picture_is_4x3(width, height) && 3 * screen_w > 4 * screen_h;
                const Shown cv = shown(width, height, stride, screen_w, screen_h, pct, shrink, four_three);
                const Place at = cv.at;
                bool scaled = (at.w != width || at.h != height) && !left && !top;
                if (shrink && !scaled)
                    printf("v4l2: a %ux%u picture (cropped) is larger than this %ux%u screen, which cannot shrink it - not shown\n",
                           width, height, screen_w, screen_h);
                else if (four_three && !scaled)
                    printf("v4l2: a 4:3 %ux%u picture%s cannot be placed on this screen - stretched over it\n",
                           width, height, left || top ? " (cropped)" : "");
                else if (pct < 100 && !scaled)
                    printf("v4l2: Picture Size %d%%: a %ux%u picture%s cannot sit where the UI is on this screen - full size\n",
                           pct, width, height, left || top ? " (cropped)" : "");
                if (scaled) {
                    const uint32_t chroma = stride * coded_height, row = (at.y / 2) * (stride / 2) + at.x / 2;
                    const std::pair<uint32_t, int32_t> set[] = {
                        {cid_scale_w, int32_t(at.w)}, {cid_scale_h, int32_t(at.h)},
                        {cid_offset_y, int32_t(at.y * stride + at.x)}, {cid_offset_cb, int32_t(chroma + row)},
                        {cid_offset_cr, int32_t(chroma * 5 / 4 + row)}};
                    bool ok = true;
                    for (const auto& s : set) {
                        v4l2_control k{};
                        k.id = s.first; k.value = s.second;
                        if (ioctl_retry(dev.fd, VIDIOC_S_CTRL, &k) < 0) { ok = false; break; }
                    }
                    if (!ok) {
                        // An older kernel: the picture at full size.
                        for (uint32_t id : {cid_scale_w, cid_scale_h, cid_offset_cb}) {
                            v4l2_control k{}; k.id = id; ioctl_retry(dev.fd, VIDIOC_S_CTRL, &k);
                        }
                        fprintf(stderr, "v4l2: no decoder scaler (%s); Picture Size and 4:3 need newer fpvOS\n", strerror(errno));
                        scaled = false;
                    } else
                        printf("v4l2: picture %ux%u at %u,%u (Picture Size %d%%%s)\n", at.w, at.h, at.x, at.y,
                               picture_scale_.load(), shrink ? ", shrunk for the screen" : "");
                }
                shown_w = scaled ? cv.w : width;
                shown_h = scaled ? cv.h : height;
                picture_state_ = pct >= 100 ? 0 : scaled ? 1 : 2;
                ncap = allocate(dev.fd, capture_type, c.value + (offline_ ? 1 : 3), cap);
                for (unsigned i = 0; i < ncap; ++i) {
                    if (cap[i]->size < size_t(stride) * coded_height * 3 / 2)
                        throw std::runtime_error("short capture allocation");
                    if (scaled) {
                        // Black (BT.601 video range), once: the decoder never writes the border.
                        auto* px = static_cast<uint8_t*>(cap[i]->ptr);
                        memset(px, 16, size_t(stride) * coded_height);
                        memset(px + size_t(stride) * coded_height, 128, size_t(stride) * coded_height / 2);
                    }
                    queue(dev.fd, capture_type, i, cap[i]->size, 0);
                }
                auto t = capture_type;
                checked(dev.fd, VIDIOC_STREAMON, &t, "start decoded stream");
                dev.capture_on = true;
                printf("v4l2: %ux%u stride=%u coded_height=%u buffers=%u\n", width, height, stride,
                       coded_height, ncap);
            }
        if (dev.capture_on)
            for (;;) {
                v4l2_plane p{};
                v4l2_buffer b{};
                b.type = capture_type;
                b.memory = V4L2_MEMORY_MMAP;
                b.length = 1;
                b.m.planes = &p;
                if (ioctl_retry(dev.fd, VIDIOC_DQBUF, &b) < 0) {
                    if (errno == EAGAIN)
                        break;
                    throw std::runtime_error("dequeue decoded frame");
                }
                if (b.index >= ncap || held[b.index])
                    throw std::runtime_error("invalid capture buffer index");
                held[b.index] = true;
                if (b.flags & V4L2_BUF_FLAG_ERROR) {
                    const auto errors = ++capture_errors_;
                    if (errors == 1 || errors % 10 == 0)
                        fprintf(stderr, "v4l2: capture errors=%llu sequence=%u; waiting for keyframe\n",
                                (unsigned long long)errors, b.sequence);
                    ++dropped_;
                    ready_ = false;
                    continue;
                }
                if (!p.bytesused)
                    continue;
                if (p.bytesused > cap[b.index]->size || p.data_offset > p.bytesused ||
                    p.bytesused - p.data_offset < size_t(stride) * coded_height * 3 / 2)
                    throw std::runtime_error("invalid decoded frame size");
                auto frame = std::make_shared<DecodedUnit>();
                const uint64_t stamp = uint64_t(b.timestamp.tv_sec) * 1000000 + b.timestamp.tv_usec;
                frame->pts = stamp ? stamp - 1 : 0;
                frame->width = shown_w;
                frame->height = shown_h;
                frame->frame_ref = cap[b.index];
                frame->has_prime_fd = true;
                frame->prime_fd = cap[b.index]->prime_fd;
                frame->drm_pixel_format = V4L2_PIX_FMT_YUV420; // same fourcc as DRM YU12
                frame->pitches[0] = stride;
                frame->pitches[1] = frame->pitches[2] = stride / 2;
                frame->offsets[0] = p.data_offset + top * stride + left;
                frame->offsets[1] =
                    p.data_offset + stride * coded_height + (top / 2) * (stride / 2) + left / 2;
                frame->offsets[2] =
                    p.data_offset + stride * coded_height * 5 / 4 + (top / 2) * (stride / 2) + left / 2;
                auto *pixels = static_cast<uint8_t *>(cap[b.index]->ptr) + p.data_offset;
                frame->data[0] = pixels + top * stride + left;
                frame->data[1] = pixels + stride * coded_height + (top / 2) * (stride / 2) + left / 2;
                frame->data[2] = pixels + stride * coded_height * 5 / 4 + (top / 2) * (stride / 2) + left / 2;
                frame->linesize[0] = stride;
                frame->linesize[1] = frame->linesize[2] = stride / 2;
                frame->dec_end_ts = now_us();
                frame->tx_processing_delay_us = kAirUnknown;
                auto at = stamps.find(stamp);
                if (at != stamps.end()) {
                    const auto &st = at->second;
                    frame->recv_ts = st.recv_start_us;
                    frame->dec_start_ts = st.decode_start_us;
                    frame->tx_encode_delay_us = st.tx_encode_delay_us;
                    frame->tx_processing_delay_us = st.tx_processing_delay_us;
                    frame->is_keyframe = st.is_keyframe;
                    frame->slices = st.slices;
                    slices_decoded(st.slices.get(), frame->dec_end_ts);
                    stamps.erase(at);
                }
                if (ltrace::on()) ltrace::rec(ltrace::kDecOut, frame->dec_end_ts, uint32_t(frame->pts), 0);
                last_frame_us_ = frame->dec_end_ts;
                sink_->queue_frame(frame);
                ++frames_;
                last_progress = now_us();
            }
        if (now_us() - last_report >= 5000000) {
            last_report = now_us();
            printf("v4l2: decoded=%llu dropped=%llu queue_overflows=%llu capture_errors=%llu peak_pending=%llu peak_wait=%.1fms held=%llu copied=%llu\n",
                   (unsigned long long)frames_.load(), (unsigned long long)dropped_.load(),
                   (unsigned long long)overflows_.load(), (unsigned long long)capture_errors_.load(),
                   (unsigned long long)peak_pending_.load(), peak_wait_us_.load() / 1000.0,
                   (unsigned long long)held_.load(), (unsigned long long)copied_.load());
        }
        // Silence on RF is normal; a decoder with outstanding work must make progress.
        if(paused_)last_progress=now_us();
        if (now_us() - last_progress > 10000000 &&
            std::any_of(busy.begin(), busy.begin() + nout, [](bool b) { return b; }))
            throw std::runtime_error("decoder stalled for ten seconds");
    }
    sink_->request_flush();
}
