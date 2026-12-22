#include "hal/artosyn/wave5_rec_encoder.hpp"
#include "hal/video_counts.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "base/time_util.h"

namespace hal {
namespace {
constexpr auto kSrc = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
constexpr auto kDst = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
// A coded picture at most: a keyframe at 20 Mbit/s is ~0.3 MB. The codec's
// allocator rounds each buffer up to a power of two, out of the memory the
// strips' decoders and buffers share.
constexpr uint32_t kCodedBytes = 1024 * 1024;
// What the recording appends to a coded picture: the air unit's IMU SEI
// (~17 gyro samples at 60 fps) and its capture stamps, well under this.
constexpr size_t kSeiRoom = 4096;
// Pictures in a row it may fail before it counts as failed: each costs up to
// 200 ms and an open, and a recording of none of them says nothing. The stream
// is then recorded as it comes; the next recording tries the encoder again.
constexpr int kMaxFailures = 5;

int xioctl(int fd, unsigned long op, void* arg) {
    int r;
    do r = ioctl(fd, op, arg); while (r < 0 && errno == EINTR);
    return r;
}
int set_ctrl(int fd, uint32_t id, int v) {
    v4l2_control c{};
    c.id = id;
    c.value = v;
    return xioctl(fd, VIDIOC_S_CTRL, &c);
}
}  // namespace

std::string Wave5RecEncoder::find_device() {
    DIR* d = opendir("/sys/class/video4linux");
    if (!d) return {};
    std::string found;
    while (dirent* e = readdir(d)) {
        if (strncmp(e->d_name, "video", 5)) continue;
        char path[300], name[128] = {};
        snprintf(path, sizeof(path), "/sys/class/video4linux/%s/name", e->d_name);
        FILE* f = fopen(path, "r");
        if (!f) continue;
        const bool got = fgets(name, sizeof(name), f) != nullptr;
        fclose(f);
        if (got && strstr(name, "Wave5") && strstr(name, "encoder")) {
            found = std::string("/dev/") + e->d_name;
            break;
        }
    }
    closedir(d);
    return found;
}

Wave5RecEncoder::Wave5RecEncoder(std::string device, Output out, int kbps)
    : device_(std::move(device)), out_(std::move(out)), kbps_(std::clamp(kbps, 1000, 40000)) {
    if (device_.empty()) device_ = find_device();
    if (device_.empty()) {
        fprintf(stderr, "rec encoder: no Wave5 encoder - recordings are of the stream as it comes\n");
        failed_ = no_device_ = true;
        return;
    }
    thread_ = std::thread([this] { run(); });
}

Wave5RecEncoder::~Wave5RecEncoder() {
    {
        std::lock_guard<std::mutex> lk(m_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool Wave5RecEncoder::offer(const std::shared_ptr<DecodedUnit>& du, uint64_t us, int fps) {
    if (failed_.load() || !du || !du->has_prime_fd || du->prime_fd < 0) return false;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (busy_ || quit_) return false;
        wanted_ = true;
        if (ready_) {
            busy_ = true;
            next_ = du;
            next_us_ = us;
        } else if (!open_req_) {
            // The recording starts with the first picture it can take, not
            // with one held (a buffer the live picture needs) until it can.
            open_req_ = true;
            open_for_ = Layout(*du, fps);
        }
        if (!busy_) { cv_.notify_all(); return false; }
    }
    cv_.notify_all();
    return true;
}

void Wave5RecEncoder::prepare(const DecodedUnit& du, int fps) {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (no_device_ || ready_ || open_req_ || quit_) return;
        open_req_ = true;
        open_for_ = Layout(du, fps);
    }
    cv_.notify_all();
}

void Wave5RecEncoder::new_stream() {
    {
        std::lock_guard<std::mutex> lk(m_);
        close_req_ = true;
        ready_ = open_req_ = wanted_ = false;
        // A picture not started yet is the stream's that ends here: encoding
        // it would open the encoder again after the last recording.
        drop_next();
    }
    // The next recording tries again where opening failed (codec memory may
    // be free by then), recording the stream as it comes only if it fails
    // again.
    if (!no_device_) failed_ = false;
    cv_.notify_all();
}

// m_ held. The picture offered and not started yet let go, the encoder idle
// again: its thread has nothing to wake for and would never say so itself
// (every later picture was then refused as busy).
void Wave5RecEncoder::drop_next() {
    if (!next_) return;
    next_.reset();
    busy_ = false;
    cv_.notify_all();
}

void Wave5RecEncoder::release() {
    std::unique_lock<std::mutex> lk(m_);
    drop_next();
    // The picture being encoded: its buffer read until the encoder is done.
    // And one being closed: its memory may be what the decoder needs next.
    // (Not one being opened: it holds no picture.)
    cv_.wait_for(lk, std::chrono::milliseconds(200), [this] {
        return (!busy_ && !closing_ && (!close_req_ || opening_)) || quit_;
    });
}

void Wave5RecEncoder::run() {
    pthread_setname_np(pthread_self(), "rec-encoder");
    // Behind the UI and the decoder when the CPU is short: a busy encoder
    // only leaves a picture out of the recording (StripsRecording::offer).
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
    std::unique_lock<std::mutex> lk(m_);
    for (;;) {
        cv_.wait(lk, [this] { return quit_ || close_req_ || open_req_ || next_; });
        if (quit_) break;
        if (close_req_) {   // (no picture waits: new_stream let it go, and none is taken until it is open)
            close_req_ = false;
            closing_ = true;
            lk.unlock();
            close_dev();
            failures_ = 0;
            lk.lock();
            closing_ = false;
            cv_.notify_all();
            continue;
        }
        if (open_req_) {
            const Layout l = open_for_;
            const bool ahead = !wanted_;
            opening_ = true;
            lk.unlock();
            const bool ok = open_dev(l, ahead);
            lk.lock();
            opening_ = false;
            if (close_req_) continue;   // ended meanwhile: closed, and any later wish seen to after it
            open_req_ = false;
            ready_ = ok;
            if (!ok && wanted_) failed_ = true;
            continue;
        }
        std::shared_ptr<DecodedUnit> du = std::move(next_);
        next_.reset();
        const uint64_t us = next_us_;
        const int fps = fps_;
        lk.unlock();
        bool ok = true;
        if (du->width != w_ || du->height != h_ || du->pitches[0] != pitch_[0] ||
            du->pitches[1] != pitch_[1] || du->pitches[2] != pitch_[2]) {
            close_dev();   // another layout: a new stream, on a keyframe
            ok = open_dev(Layout(*du, fps), false);
            if (!ok) failed_ = true;
        }
        if (ok) {
            if (encode(du, us)) failures_ = 0;
            else {
                ok = false;
                errors_++;
                close_dev();   // opened again at the next picture
                if (++failures_ >= kMaxFailures && !failed_.exchange(true))
                    fprintf(stderr, "rec encoder: %d pictures failed in a row - the stream recorded as it comes again\n",
                            failures_);
            }
        }
        du.reset();
        log_stats(get_time_us());
        lk.lock();
        if (!ok) ready_ = false;
        busy_ = false;
        cv_.notify_all();
    }
    lk.unlock();
    close_dev();
}

// The callers say what a failure means (one ahead of a recording: nothing).
bool Wave5RecEncoder::open_dev(const Layout& l, bool ahead) {
    const int fps = fps_ = l.fps;
    const uint64_t t0 = get_time_us();
    fd_ = open(device_.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) {
        perror("rec encoder: open");
        return false;
    }
    w_ = l.w;
    h_ = l.h;
    for (int j = 0; j < 3; j++) pitch_[j] = l.pitch[j];
    auto fail = [&](const char* what) {
        fprintf(stderr, "rec encoder: %s: %s - %s\n", what, strerror(errno),
                ahead ? "not opened ahead, REC tries again" : "the stream recorded as it comes again");
        close_dev();
        return false;
    };
    // The picture: three planes, I420, at its buffer's offsets.
    v4l2_format f{};
    f.type = kSrc;
    f.fmt.pix_mp.width = w_;
    f.fmt.pix_mp.height = h_;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_YUV420M;
    f.fmt.pix_mp.num_planes = 3;
    f.fmt.pix_mp.field = V4L2_FIELD_NONE;
    f.fmt.pix_mp.plane_fmt[0].bytesperline = l.pitch[0];
    f.fmt.pix_mp.plane_fmt[1].bytesperline = l.pitch[1];
    f.fmt.pix_mp.plane_fmt[2].bytesperline = l.pitch[2];
    if (xioctl(fd_, VIDIOC_S_FMT, &f)) return fail("source format");
    // Its rows rounded up to 16 (1080 -> 1088: read past the picture's last
    // row, inside the joiner's taller planes; the stream is cropped back to
    // h_ by the coded format below, as the air unit's own encoder does).
    if (f.fmt.pix_mp.width != w_ || f.fmt.pix_mp.height < h_ || f.fmt.pix_mp.height > ((h_ + 15) & ~15u) ||
        f.fmt.pix_mp.num_planes != 3 ||
        f.fmt.pix_mp.plane_fmt[0].bytesperline != l.pitch[0] ||
        f.fmt.pix_mp.plane_fmt[1].bytesperline != l.pitch[1]) {
        fprintf(stderr, "rec encoder: source %ux%u bpl %u/%u/%u asked, %ux%u bpl %u/%u given\n", w_, h_,
                l.pitch[0], l.pitch[1], l.pitch[2], f.fmt.pix_mp.width, f.fmt.pix_mp.height,
                f.fmt.pix_mp.plane_fmt[0].bytesperline, f.fmt.pix_mp.plane_fmt[1].bytesperline);
        errno = EINVAL;
        return fail("source format substituted");
    }
    for (int j = 0; j < 3; j++) sizeimage_[j] = f.fmt.pix_mp.plane_fmt[j].sizeimage;
    v4l2_format c{};
    c.type = kDst;
    c.fmt.pix_mp.width = w_;
    c.fmt.pix_mp.height = h_;
    c.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_HEVC;
    c.fmt.pix_mp.num_planes = 1;
    c.fmt.pix_mp.field = V4L2_FIELD_NONE;
    c.fmt.pix_mp.plane_fmt[0].sizeimage = kCodedBytes;
    if (xioctl(fd_, VIDIOC_S_FMT, &c) || c.fmt.pix_mp.pixelformat != V4L2_PIX_FMT_HEVC) return fail("HEVC format");
    if (c.fmt.pix_mp.width != w_ || c.fmt.pix_mp.height != h_) {
        fprintf(stderr, "rec encoder: HEVC %ux%u asked, %ux%u given\n", w_, h_, c.fmt.pix_mp.width, c.fmt.pix_mp.height);
        errno = EINVAL;
        return fail("HEVC format substituted");
    }
    v4l2_streamparm sp{};
    sp.type = kSrc;
    sp.parm.output.timeperframe = {1, (uint32_t)fps};
    if (xioctl(fd_, VIDIOC_S_PARM, &sp)) return fail("frame rate");
    // HEVC Main 4.1 (20 Mbit/s at most), a keyframe every second with its
    // parameter sets, rate control by pictures.
    if (set_ctrl(fd_, V4L2_CID_MPEG_VIDEO_HEVC_LEVEL, V4L2_MPEG_VIDEO_HEVC_LEVEL_4_1) ||
        set_ctrl(fd_, V4L2_CID_MPEG_VIDEO_BITRATE, kbps_ * 1000) ||
        set_ctrl(fd_, V4L2_CID_MPEG_VIDEO_GOP_SIZE, fps) ||
        set_ctrl(fd_, V4L2_CID_MPEG_VIDEO_FRAME_RC_ENABLE, 1) ||
        set_ctrl(fd_, V4L2_CID_MPEG_VIDEO_PREPEND_SPSPPS_TO_IDR, 1))
        return fail("encoder controls");
    set_ctrl(fd_, V4L2_CID_MPEG_VIDEO_AU_DELIMITER, 0);
    v4l2_requestbuffers r{};
    r.type = kSrc;
    r.memory = V4L2_MEMORY_DMABUF;
    r.count = 1;
    if (xioctl(fd_, VIDIOC_REQBUFS, &r) || r.count < 1) return fail("source buffers");
    r = {};
    r.type = kDst;
    r.memory = V4L2_MEMORY_MMAP;
    r.count = kCoded;
    // Cached where the driver has it (fpvOS kernel patch 0050): the copy out
    // of uncached memory was over half of this thread's CPU. A driver without
    // it clears the flag, or refuses the memory: uncached, as before.
    r.flags = V4L2_MEMORY_FLAG_NON_COHERENT;
    int rq = xioctl(fd_, VIDIOC_REQBUFS, &r);
    if (rq || r.count < (unsigned)kCoded) {
        r = {};
        r.type = kDst;
        r.memory = V4L2_MEMORY_MMAP;
        r.count = kCoded;
        rq = xioctl(fd_, VIDIOC_REQBUFS, &r);
    }
    if (rq || r.count < (unsigned)kCoded) return fail("coded buffers");
    cached_ = (r.capabilities & V4L2_BUF_CAP_SUPPORTS_MMAP_CACHE_HINTS) && (r.flags & V4L2_MEMORY_FLAG_NON_COHERENT);
    for (int i = 0; i < kCoded; i++) {
        v4l2_plane p{};
        v4l2_buffer b{};
        b.type = kDst;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        b.length = 1;
        b.m.planes = &p;
        if (xioctl(fd_, VIDIOC_QUERYBUF, &b)) return fail("coded QUERYBUF");
        void* m = mmap(nullptr, p.length, PROT_READ, MAP_SHARED, fd_, p.m.mem_offset);
        if (m == MAP_FAILED) return fail("coded mmap");
        coded_[i] = {m, p.length};
        if (xioctl(fd_, VIDIOC_QBUF, &b)) return fail("coded QBUF");
    }
    v4l2_buf_type t = kSrc;
    if (xioctl(fd_, VIDIOC_STREAMON, &t)) return fail("source STREAMON");
    t = kDst;
    if (xioctl(fd_, VIDIOC_STREAMON, &t)) return fail("coded STREAMON");
    printf("rec encoder: %ux%u HEVC at %d/s, %d kbit/s, a keyframe a second - the decoded pictures recorded "
               "(%s output, %s %.1f ms)\n",
           w_, h_, fps, kbps_, cached_ ? "cached" : "uncached", ahead ? "ready ahead of REC, after" : "opened in",
           (get_time_us() - t0) / 1000.0);
    ahead_ = ahead;
    log_us_ = get_time_us();
    return true;
}

void Wave5RecEncoder::close_dev() {
    if (fd_ < 0) return;
    v4l2_buf_type t = kSrc;
    xioctl(fd_, VIDIOC_STREAMOFF, &t);
    t = kDst;
    xioctl(fd_, VIDIOC_STREAMOFF, &t);
    for (CodedBuf& c : coded_) {
        if (c.map) munmap(c.map, c.size);
        c = {};
    }
    close(fd_);
    fd_ = -1;
    if (encoded_) log_stats(0);
    printf("rec encoder: closed\n");
}

bool Wave5RecEncoder::encode(const std::shared_ptr<DecodedUnit>& du, uint64_t us) {
    const uint64_t t0 = get_time_us();
    if (ahead_) {
        ahead_ = false;
        printf("rec encoder: REC takes the one opened in advance\n");   // (tools/bench/flight_replay.sh waits for "opened in")
        log_us_ = t0;
    }
    v4l2_plane p[3]{};
    v4l2_buffer b{};
    b.type = kSrc;
    b.memory = V4L2_MEMORY_DMABUF;
    b.index = 0;
    b.length = 3;
    b.m.planes = p;
    b.timestamp.tv_sec = (long)(du->pts / 1000000);
    b.timestamp.tv_usec = (long)(du->pts % 1000000);
    // The DMA-BUF's size: V4L2 checks each plane's bytesused against the
    // length given here (0 is refused, not filled in).
    const off_t size = lseek(du->prime_fd, 0, SEEK_END);
    if (size <= 0) {
        perror("rec encoder: the picture's size");
        return false;
    }
    for (int j = 0; j < 3; j++) {
        p[j].m.fd = du->prime_fd;
        p[j].length = (uint32_t)size;
        p[j].data_offset = du->offsets[j];
        p[j].bytesused = du->offsets[j] + sizeimage_[j];
    }
    if (xioctl(fd_, VIDIOC_QBUF, &b)) {
        // Refused (its planes past the buffer's end): never to be had.
        if (errno == EINVAL) {
            fprintf(stderr, "rec encoder: the picture's buffer refused (%s) - the stream recorded as it "
                            "comes again\n", strerror(errno));
            failed_ = true;
        } else {
            perror("rec encoder: source QBUF");
        }
        return false;
    }
    // Its coded picture, then its source back (the buffer is the joiner's
    // again once the encoder has let go of it).
    bool coded = false, back = false;
    PictureEncoder::Coded out;
    while (!coded || !back) {
        pollfd pf{fd_, POLLIN | POLLOUT, 0};
        int pr;
        do pr = poll(&pf, 1, 200); while (pr < 0 && errno == EINTR);
        if (pr <= 0) {
            fprintf(stderr, "rec encoder: no picture out in 200 ms\n");
            return false;
        }
        if (pf.revents & POLLERR) {
            fprintf(stderr, "rec encoder: the encoder failed\n");
            return false;
        }
        if (!coded) {
            v4l2_plane cp{};
            v4l2_buffer cb{};
            cb.type = kDst;
            cb.memory = V4L2_MEMORY_MMAP;
            cb.length = 1;
            cb.m.planes = &cp;
            if (xioctl(fd_, VIDIOC_DQBUF, &cb) == 0) {
                if (cb.index >= (unsigned)kCoded || (cb.flags & V4L2_BUF_FLAG_ERROR)) {
                    fprintf(stderr, "rec encoder: coded buffer error\n");
                    return false;
                }
                const uint8_t* m = static_cast<const uint8_t*>(coded_[cb.index].map);
                const size_t n = std::min<size_t>(cp.bytesused - cp.data_offset, coded_[cb.index].size);
                // Room for the SEI the recording appends (StripsRecording::coded):
                // without it, appending reallocated and copied the picture again.
                out.au = std::make_shared<std::vector<uint8_t>>();
                out.au->reserve(n + kSeiRoom);
                out.au->assign(m + cp.data_offset, m + cp.data_offset + n);
                out.key = (cb.flags & V4L2_BUF_FLAG_KEYFRAME) != 0;
                // Never written here (mapped read-only): nothing to clean out
                // of the cache, which would go over the whole buffer.
                cb.flags = cached_ ? V4L2_BUF_FLAG_NO_CACHE_CLEAN : 0;
                if (xioctl(fd_, VIDIOC_QBUF, &cb)) {
                    perror("rec encoder: coded QBUF");
                    return false;
                }
                coded = true;
            } else if (errno != EAGAIN) {
                perror("rec encoder: coded DQBUF");
                return false;
            }
        }
        if (!back) {
            v4l2_plane sp[3]{};
            v4l2_buffer sb{};
            sb.type = kSrc;
            sb.memory = V4L2_MEMORY_DMABUF;
            sb.length = 3;
            sb.m.planes = sp;
            if (xioctl(fd_, VIDIOC_DQBUF, &sb) == 0) back = true;
            else if (errno != EAGAIN) {
                perror("rec encoder: source DQBUF");
                return false;
            }
        }
    }
    const uint64_t took = get_time_us() - t0;
    encoded_++;
    video_counts::add(video_counts::encoded);   // SYSTEM > Debug's figures (read only there)
    enc_us_ += took;
    enc_max_us_ = std::max(enc_max_us_, took);
    bytes_ += out.au ? out.au->size() : 0;
    if (out.key) keys_++;
    out.us = us;
    out.pic = (int64_t)du->pts;
    if (out_ && out.au && !out.au->empty()) out_(std::move(out));
    return true;
}

void Wave5RecEncoder::log_stats(uint64_t now) {
    if (now && now - log_us_ < 5000000) return;
    const double s = now ? (now - log_us_) / 1e6 : 0;
    if (encoded_)
        printf("rec encoder: %lu pictures (%lu keyframes)%s%.0f/s, %.2f ms each on average, %.2f at most, "
               "%.1f Mbit/s, %lu errors\n",
               encoded_, keys_, s > 0 ? " in 5 s, " : ", ", s > 0 ? encoded_ / s : 0.0, enc_us_ / 1000.0 / encoded_,
               enc_max_us_ / 1000.0, s > 0 ? bytes_ * 8 / s / 1e6 : 0.0, errors_);
    encoded_ = keys_ = errors_ = 0;
    enc_us_ = enc_max_us_ = bytes_ = 0;
    log_us_ = now ? now : get_time_us();
}

}  // namespace hal
