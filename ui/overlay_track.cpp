#include "ui/overlay_track.hpp"
#include <algorithm>
#include <cstring>
#include <ctime>
#include <numeric>
#include <stdexcept>
#include <zlib.h>
#ifdef __linux__
#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace overlay {
namespace {
uint64_t thread_cpu_us() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return uint64_t(ts.tv_sec) * 1000000 + uint64_t(ts.tv_nsec) / 1000;
}
void put16(std::vector<uint8_t>& out, uint16_t v) { out.push_back(uint8_t(v)); out.push_back(uint8_t(v >> 8)); }
void put32(std::vector<uint8_t>& out, uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i))); }
uint16_t clamp16(int v) { return uint16_t(std::clamp(v, 0, 65535)); }
} // namespace

uint32_t over(uint32_t f, uint32_t b) {
    // LVGL 9.2's straight-alpha blend with its thresholds (LV_OPA_MIN 2,
    // LV_OPA_MAX 253) and integer rounding, as ui_lvgl/argb_blend.c has it.
    const unsigned a = f >> 24, ba = b >> 24;
    if (a >= 253 || ba <= 2) return f;
    if (a <= 2) return b;
    const unsigned out = 255 - (((255 - a) * (255 - ba)) >> 8);
    const unsigned ratio = a * 255 / out;
    uint32_t rgb;
    if (ratio >= 253) rgb = f;
    else if (ratio <= 2) rgb = b;
    else {
        const unsigned inv = 255 - ratio;
        rgb = ((((f & 0xff00ff) * ratio + (b & 0xff00ff) * inv) >> 8) & 0xff00ff) |
              ((((f & 0xff00) * ratio + (b & 0xff00) * inv) >> 8) & 0xff00);
    }
    return (rgb & 0xffffff) | (out << 24);
}

struct Encoder::Z {
    z_stream s{};
    explicit Z(const Options& o) {
        if (deflateInit2(&s, o.level, Z_DEFLATED, 15, 8, o.strategy) != Z_OK) throw std::runtime_error("deflateInit2");
    }
    ~Z() { deflateEnd(&s); }
    // Appends zlib of size bytes to out.
    void compress(const uint8_t* in, size_t size, std::vector<uint8_t>& out) {
        deflateReset(&s);
        const size_t at = out.size();
        out.resize(at + deflateBound(&s, uLong(size)));
        s.next_in = const_cast<Bytef*>(in); s.avail_in = uInt(size);
        s.next_out = out.data() + at; s.avail_out = uInt(out.size() - at);
        if (deflate(&s, Z_FINISH) != Z_STREAM_END) throw std::runtime_error("deflate");
        out.resize(out.size() - s.avail_out);
    }
};

Encoder::Encoder(Sink& sink, Options options) : sink_(sink), options_(options), z_(new Z(options)) {
    if (options_.sync_level >= 0 && options_.sync_level != options_.level) {
        Options o = options_; o.level = options_.sync_level;
        z_sync_ = new Z(o);
    }
    if (options_.threaded) worker_ = std::thread([this] { run(); });
}
Encoder::~Encoder() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
    delete z_;
    delete z_sync_;
}
void Encoder::start(uint64_t origin_us) {
    drain();
    std::lock_guard<std::mutex> lock(mutex_);
    origin_ = origin_us; started_ = true; force_sync_ = true; dropping_ = false;
    any_ = false; last_t_ = 0;
    stats_ = {};
}
void Encoder::finish(uint64_t now_us) {
    drain();
    sink_.finish(now_us >= origin_ ? now_us - origin_ : 0);
    started_ = false;
}
bool Encoder::begin(uint64_t now_us) {
    frame_ = Frame();
    in_frame_ = true;
    frame_.t = now_us >= origin_ ? now_us - origin_ : 0;
    frame_.sync = force_sync_ || frame_.t >= last_sync_ + options_.sync_interval_us;
    // A reader may start at a sync sample with nothing: every layer whole again.
    if (frame_.sync) for (auto& s : shadows_) s.valid = false;
    return frame_.sync;
}
Encoder::Record& Encoder::record(uint8_t layer, uint8_t op) {
    frame_.records.push_back(Record{layer, op, {}, 0, {}});
    return frame_.records.back();
}
void Encoder::define(uint8_t layer, uint8_t z, int x, int y, int w, int h) {
    auto& r = record(layer, Define);
    const uint16_t v[4] = {clamp16(w), clamp16(h), clamp16(x), clamp16(y)};
    r.fixed[0] = z; r.fixed[1] = 0;
    for (int i = 0; i < 4; ++i) { r.fixed[2 + 2 * i] = uint8_t(v[i]); r.fixed[3 + 2 * i] = uint8_t(v[i] >> 8); }
    r.fixed_size = 10;
    auto& s = shadows_[layer];
    s = Shadow{};
    // Defined, a layer is transparent: zeros, made when its first image comes.
    if (w > 0 && h > 0 && size_t(w) * h <= options_.shadow_pixels) { s.w = w; s.h = h; s.valid = true; }
}
void Encoder::image(uint8_t layer, int x, int y, int w, int h, std::vector<uint32_t>&& pixels) {
    if (w <= 0 || h <= 0) return;
    if (pixels.size() != size_t(w) * h) throw std::invalid_argument("overlay image size");
    // Rectangles of one layer in one frame share a record.
    Record* r = nullptr;
    for (auto& existing : frame_.records) if (existing.layer == layer && existing.op == Image) r = &existing;
    if (!r) r = &record(layer, Image);
    frame_.bytes += pixels.size() * 4;
    r->rects.push_back(Rect{clamp16(x), clamp16(y), clamp16(w), clamp16(h), std::move(pixels), {}});
}
// What of a rectangle differs from the layer as recorded so far, as
// rectangles: bands of changed rows, and in each the runs of changed columns
// (8 pixels at a time). Rows or columns up to kJoin apart are one rectangle -
// each costs a header and a zlib stream.
void Encoder::changed(Shadow& s, int x, int y, int w, int h, const uint32_t* pixels, size_t stride, std::vector<Box>& out) {
    constexpr int kJoin = 2, kCell = 8;
    auto row_differs = [&](int row) {
        return std::memcmp(&s.pixels[size_t(y + row) * s.w + x], pixels + size_t(row) * stride, size_t(w) * 4) != 0;
    };
    const int cells = (w + kCell - 1) / kCell;
    std::vector<uint8_t> cell(static_cast<size_t>(cells), uint8_t(0));
    for (int row = 0; row < h;) {
        if (!row_differs(row)) { ++row; continue; }
        int last = row;
        for (int next = row + 1; next < h && next - last <= kJoin + 1; ++next) if (row_differs(next)) last = next;
        std::fill(cell.begin(), cell.end(), 0);
        for (int r = row; r <= last; ++r) {
            const uint32_t* a = &s.pixels[size_t(y + r) * s.w + x];
            const uint32_t* b = pixels + size_t(r) * stride;
            for (int c = 0; c < cells; ++c)
                if (!cell[c] && std::memcmp(a + c * kCell, b + c * kCell, size_t(std::min(kCell, w - c * kCell)) * 4)) cell[c] = 1;
        }
        for (int c = 0; c < cells;) {
            if (!cell[c]) { ++c; continue; }
            int end = c;
            for (int next = c + 1; next < cells && next - end <= kJoin + 1; ++next) if (cell[next]) end = next;
            out.push_back(Box{c * kCell, row, std::min(w, (end + 1) * kCell) - c * kCell, last - row + 1});
            c = end + 1;
        }
        row = last + 1;
    }
}
void Encoder::image(uint8_t layer, int x, int y, int w, int h, const uint32_t* pixels, size_t stride) {
    if (w <= 0 || h <= 0) return;
    // Only what differs from the layer as the samples so far leave it: the
    // capture gives the box around everything it redrew, most of it the same
    // pixels again (on a P1 Nano VRX, a flight replayed: 62 MB of such boxes
    // to deflate in 90 s, 9% of a core).
    auto& s = shadows_[layer];
    const bool inside = s.w > 0 && x >= 0 && y >= 0 && x + w <= s.w && y + h <= s.h;
    const bool whole = inside && x == 0 && y == 0 && w == s.w && h == s.h;
    if (inside && (s.valid || whole)) {
        if (s.pixels.empty()) s.pixels.assign(size_t(s.w) * s.h, 0);
        std::vector<Box> boxes;
        if (whole && (!s.valid || frame_.sync)) boxes.push_back(Box{0, 0, w, h});
        else changed(s, x, y, w, h, pixels, stride, boxes);
        s.valid = true;
        for (const auto& b : boxes) {
            std::vector<uint32_t> copy;
            copy.reserve(size_t(b.w) * b.h);
            for (int row = 0; row < b.h; ++row) {
                const uint32_t* from = pixels + size_t(b.y + row) * stride + b.x;
                copy.insert(copy.end(), from, from + b.w);
                std::memcpy(&s.pixels[size_t(y + b.y + row) * s.w + x + b.x], from, size_t(b.w) * 4);
            }
            image(layer, x + b.x, y + b.y, b.w, b.h, std::move(copy));
        }
        return;
    }
    if (inside) s.valid = false;   // the layer changes by more than this encoder followed
    // Filled row by row, not zeroed first and then written.
    std::vector<uint32_t> copy;
    copy.reserve(size_t(w) * h);
    for (int row = 0; row < h; ++row) copy.insert(copy.end(), pixels + size_t(row) * stride, pixels + size_t(row) * stride + w);
    image(layer, x, y, w, h, std::move(copy));
}
void Encoder::image_alpha(uint8_t layer, int x, int y, int w, int h, const uint8_t* alpha, size_t stride) {
    if (w <= 0 || h <= 0) return;
    std::vector<uint8_t> copy(size_t(w) * h);
    for (int row = 0; row < h; ++row) std::memcpy(copy.data() + size_t(row) * w, alpha + size_t(row) * stride, size_t(w));
    Record* r = nullptr;
    for (auto& existing : frame_.records) if (existing.layer == layer && existing.op == Image) r = &existing;
    if (!r) r = &record(layer, Image);
    frame_.bytes += copy.size();
    r->rects.push_back(Rect{clamp16(x), clamp16(y), clamp16(w), clamp16(h), {}, std::move(copy)});
}
void Encoder::offset(uint8_t layer, int dx, int dy) {
    auto& r = record(layer, Offset);
    const int16_t v[2] = {int16_t(std::clamp(dx, -32768, 32767)), int16_t(std::clamp(dy, -32768, 32767))};
    for (int i = 0; i < 2; ++i) { r.fixed[2 * i] = uint8_t(uint16_t(v[i])); r.fixed[2 * i + 1] = uint8_t(uint16_t(v[i]) >> 8); }
    r.fixed_size = 4;
}
void Encoder::opacity(uint8_t layer, uint8_t opa, uint8_t red, uint8_t green, uint8_t blue) {
    auto& r = record(layer, Opacity);
    r.fixed[0] = opa; r.fixed[1] = red; r.fixed[2] = green; r.fixed[3] = blue; r.fixed_size = 4;
}
void Encoder::show(uint8_t layer, bool visible) {
    auto& r = record(layer, Show);
    r.fixed[0] = visible; r.fixed_size = 1;
}
void Encoder::end() {
    if (!in_frame_) return;
    in_frame_ = false;
    if (frame_.records.empty() || !started_) { frame_ = Frame(); return; }
    std::unique_lock<std::mutex> lock(mutex_);
    ++stats_.frames;
    // After a drop only a sync sample can follow: the frames between would
    // change layers the reader no longer has right.
    if (dropping_ && !frame_.sync) { ++stats_.dropped; frame_ = Frame(); for (auto& s : shadows_) s.valid = false; return; }
    if (options_.threaded && queued_bytes_ && queued_bytes_ + frame_.bytes > options_.queue_bytes) {
        ++stats_.dropped;
        if (!dropping_) ++stats_.drops;
        dropping_ = true; force_sync_ = true;
        // This frame's images are in no sample: the layers as followed are
        // not the reader's any more, until each is given whole (the sync).
        for (auto& s : shadows_) s.valid = false;
        frame_ = Frame();
        return;
    }
    dropping_ = false;
    if (frame_.sync) { force_sync_ = false; last_sync_ = frame_.t; }
    queued_bytes_ += frame_.bytes;
    stats_.queue_peak = std::max(stats_.queue_peak, queued_bytes_);
    if (!options_.threaded) {
        Frame frame = std::move(frame_);
        frame_ = Frame();
        lock.unlock();
        write(frame);
        lock.lock();
        queued_bytes_ -= frame.bytes;
        return;
    }
    queue_.push_back(std::move(frame_));
    frame_ = Frame();
    lock.unlock();
    wake_.notify_one();
}
void Encoder::write(Frame& frame) {
    const uint64_t cpu = thread_cpu_us();
    std::vector<uint8_t> out;
    out.reserve(64 + frame.bytes / 8);
    out.push_back(kVersion); out.push_back(frame.sync ? kSync : 0);
    put16(out, uint16_t(std::min<size_t>(frame.records.size(), 65535)));
    std::array<uint64_t, 256> layer_bytes{};
    uint64_t raw = 0;
    for (auto& r : frame.records) {
        const size_t at = out.size();
        out.push_back(r.layer); out.push_back(r.op);
        out.insert(out.end(), r.fixed.begin(), r.fixed.begin() + r.fixed_size);
        if (r.op == Image) {
            put16(out, uint16_t(r.rects.size()));
            for (auto& rect : r.rects) {
                put16(out, rect.x); put16(out, rect.y); put16(out, rect.w); put16(out, rect.h);
                if (!rect.alpha.empty()) {
                    rect.pixels.resize(rect.alpha.size());
                    for (size_t i = 0; i < rect.alpha.size(); ++i) rect.pixels[i] = uint32_t(rect.alpha[i]) << 24 | 0xffffff;
                    std::vector<uint8_t>().swap(rect.alpha);
                }
                // Transparent pixels' colour is never seen: zero it, it compresses.
                for (auto& p : rect.pixels) if (!(p >> 24)) p = 0;
                const size_t len_at = out.size();
                put32(out, 0);
                const size_t data_at = out.size();
                (frame.sync && z_sync_ ? z_sync_ : z_)->compress(reinterpret_cast<const uint8_t*>(rect.pixels.data()), rect.pixels.size() * 4, out);
                const uint32_t len = uint32_t(out.size() - data_at);
                for (int i = 0; i < 4; ++i) out[len_at + i] = uint8_t(len >> (8 * i));
                raw += rect.pixels.size() * 4;
                std::vector<uint32_t>().swap(rect.pixels);
            }
        }
        layer_bytes[r.layer] += out.size() - at;
    }
    const uint64_t spent = thread_cpu_us() - cpu;
    // One thread writes (the worker, or end() unthreaded): samples reach the
    // sink in order, and never under mutex_ - a slow card must not hold up
    // the UI thread's end().
    uint64_t t = frame.t;
    if (any_ && t <= last_t_) t = last_t_ + 1;
    last_t_ = t; any_ = true;
    sink_.sample(out.data(), out.size(), t, frame.sync);
    std::lock_guard<std::mutex> lock(mutex_);
    stats_.deflate_us += spent;
    stats_.raw_bytes += raw;
    for (size_t i = 0; i < 256; ++i) stats_.layer_bytes[i] += layer_bytes[i];
    ++stats_.samples; stats_.bytes += out.size();
    if (frame.sync) ++stats_.syncs;
}
void Encoder::run() {
#ifdef __linux__
    pthread_setname_np(pthread_self(), "rec-overlay");   // its CPU in top -H, apart from the UI's
    // Behind the UI and the decoder when the CPU is short: falling behind
    // only drops frames from the track (until a sync), never holds them up.
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
#endif
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        wake_.wait(lock, [&] { return quit_ || !queue_.empty(); });
        if (queue_.empty()) { if (quit_) return; continue; }
        Frame frame = std::move(queue_.front());
        queue_.pop_front();
        busy_ = true;
        lock.unlock();
        write(frame);
        lock.lock();
        queued_bytes_ -= frame.bytes;
        busy_ = false;
        if (queue_.empty()) idle_.notify_all();
    }
}
void Encoder::drain() {
    std::unique_lock<std::mutex> lock(mutex_);
    idle_.wait(lock, [&] { return queue_.empty() && !busy_; });
}
Stats Encoder::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

bool Decoder::apply(const uint8_t* bytes, size_t size) {
    size_t at = 0;
    auto need = [&](size_t n) {
        if (size - at < n) { error_ = "truncated sample"; return false; }
        return true;
    };
    auto u8 = [&] { return bytes[at++]; };
    auto u16 = [&] { const uint16_t v = uint16_t(bytes[at] | bytes[at + 1] << 8); at += 2; return v; };
    auto u32 = [&] { const uint32_t v = uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24; at += 4; return v; };
    if (!need(4)) return false;
    if (u8() != kVersion) { error_ = "unknown version"; return false; }
    const bool sync = u8() & kSync;
    const unsigned count = u16();
    std::array<bool, 256> defined{};
    for (unsigned i = 0; i < count; ++i) {
        if (!need(2)) return false;
        const uint8_t id = u8(), op = u8();
        auto& l = layers_[id];
        switch (op) {
        case Define: {
            if (!need(10)) return false;
            const uint8_t z = u8(), blend = u8();
            const int w = u16(), h = u16(), x = u16(), y = u16();
            if (crop_ && l.defined && !l.pixels.empty() && l.w == w && l.h == h) {
                // The same layer again (a sync sample): its pixels kept for
                // what is drawn next, never a second buffer beside them.
                Layer n;
                n.pixels = std::move(l.pixels);
                n.bx = l.bx; n.by = l.by; n.bw = l.bw; n.bh = l.bh;
                n.stale = true;
                l = std::move(n);
            } else {
                retire(l);
                l = Layer();
            }
            l.defined = true; l.z = z; l.blend = blend;
            l.w = w; l.h = h; l.x = x; l.y = y;
            if (!lazy_) l.pixels.assign(size_t(l.w) * l.h, 0);
            if (!crop_) { l.bx = l.by = 0; l.bw = l.w; l.bh = l.h; }
            l.version = ++serial_ ? serial_ : ++serial_;
            l.dx0 = 0; l.dy0 = 0; l.dx1 = l.w; l.dy1 = l.h;
            defined[id] = true;
            break;
        }
        case Image: {
            if (!need(2)) return false;
            const unsigned n = u16();
            for (unsigned k = 0; k < n; ++k) {
                if (!need(12)) return false;
                const int x = u16(), y = u16(), w = u16(), h = u16();
                const uint32_t len = u32();
                if (!need(len)) return false;
                if (!l.defined) { error_ = "image of an undefined layer"; return false; }
                const size_t n_px = size_t(w) * h;
                uLongf out = uLongf(n_px * 4);
                if (!l.pixels.empty() && x == l.bx && w == l.bw && y >= l.by && y + h <= l.by + l.bh &&
                    (!l.stale || h == l.bh)) {
                    // Whole rows: straight into the layer (no copy of a full-screen image).
                    if (uncompress(reinterpret_cast<Bytef*>(&l.pixels[size_t(y - l.by) * l.bw]), &out, bytes + at, len) != Z_OK || out != n_px * 4) {
                        error_ = "bad image data"; return false;
                    }
                    l.stale = false;
                } else {
                    std::vector<uint32_t> px(n_px);
                    if (uncompress(reinterpret_cast<Bytef*>(px.data()), &out, bytes + at, len) != Z_OK || out != n_px * 4) {
                        error_ = "bad image data"; return false;
                    }
                    if (l.stale) { std::fill(l.pixels.begin(), l.pixels.end(), 0u); l.stale = false; }
                    // What of it is on the layer.
                    const int cx0 = std::max(0, x), cy0 = std::max(0, y), cx1 = std::min(l.w, x + w), cy1 = std::min(l.h, y + h);
                    const bool inside = !l.pixels.empty() && cx0 >= l.bx && cy0 >= l.by && cx1 <= l.bx + l.bw && cy1 <= l.by + l.bh;
                    if (cx0 < cx1 && cy0 < cy1 && !inside && lazy_) {
                        bool blank = true;
                        for (uint32_t p : px) if (p >> 24) { blank = false; break; }
                        if (blank) { at += len; continue; }   // still transparent there
                    }
                    if (cx0 < cx1 && cy0 < cy1) {
                        if (!inside && !grow(l, cx0, cy0, cx1 - cx0, cy1 - cy0)) { error_ = "bad layer"; return false; }
                        for (int row = cy0; row < cy1; ++row)
                            std::memcpy(&l.pixels[size_t(row - l.by) * l.bw + (cx0 - l.bx)], &px[size_t(row - y) * w + (cx0 - x)], size_t(cx1 - cx0) * 4);
                    }
                }
                at += len;
                l.version = ++serial_ ? serial_ : ++serial_;
                const int x1 = std::min(l.w, x + w), y1 = std::min(l.h, y + h);
                if (l.dx0 >= l.dx1) { l.dx0 = x; l.dy0 = y; l.dx1 = x1; l.dy1 = y1; }
                else { l.dx0 = std::min(l.dx0, x); l.dy0 = std::min(l.dy0, y); l.dx1 = std::max(l.dx1, x1); l.dy1 = std::max(l.dy1, y1); }
            }
            break;
        }
        case Offset:
            if (!need(4)) return false;
            l.dx = int16_t(u16()); l.dy = int16_t(u16());
            break;
        case Opacity:
            if (!need(4)) return false;
            l.opa = u8(); l.r = u8(); l.g = u8(); l.b = u8();
            break;
        case Show:
            if (!need(1)) return false;
            l.visible = u8() != 0;
            break;
        default:
            error_ = "unknown op " + std::to_string(op);
            return false;
        }
    }
    if (sync) for (size_t id = 0; id < 256; ++id) if (!defined[id] && layers_[id].defined) { retire(layers_[id]); layers_[id] = Layer(); }
    // Defined again and nothing drawn: transparent now.
    for (size_t id = 0; id < 256; ++id) if (layers_[id].stale) { retire(layers_[id]); layers_[id].stale = false; layers_[id].bw = layers_[id].bh = 0; }
    return true;
}
// The layer's pixels made to cover x, y, w, h too (within the layer): all of
// the layer, or in a cropping decoder its box grown to hold it.
bool Decoder::grow(Layer& l, int x, int y, int w, int h) {
    int nx = 0, ny = 0, nw = l.w, nh = l.h;
    if (crop_) {
        nx = x; ny = y; nw = w; nh = h;
        if (!l.pixels.empty()) {
            nx = std::min(x, l.bx); ny = std::min(y, l.by);
            nw = std::max(x + w, l.bx + l.bw) - nx; nh = std::max(y + h, l.by + l.bh) - ny;
        }
    }
    if (nw <= 0 || nh <= 0) return false;
    std::vector<uint32_t> px(size_t(nw) * nh, 0u);
    if (!l.pixels.empty())
        for (int row = 0; row < l.bh; ++row)
            std::memcpy(&px[size_t(row + l.by - ny) * nw + (l.bx - nx)], &l.pixels[size_t(row) * l.bw], size_t(l.bw) * 4);
    retire(l);
    l.pixels = std::move(px);
    l.bx = nx; l.by = ny; l.bw = nw; l.bh = nh;
    return true;
}
void Decoder::retire(Layer& l) {
    if (keep_ && !l.pixels.empty()) retired_.push_back(std::move(l.pixels));
    l.pixels = {};
}
void Decoder::reset() {
    for (auto& l : layers_) if (l.defined) { retire(l); l = Layer(); }
    error_.clear();
}
void Decoder::compose(uint32_t* out, int width, int height) const {
    std::fill(out, out + size_t(width) * height, 0u);
    std::vector<int> order;
    for (int id = 0; id < 256; ++id) if (layers_[id].defined && layers_[id].visible && layers_[id].opa > 2 && !layers_[id].pixels.empty()) order.push_back(id);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return layers_[a].z < layers_[b].z; });
    for (int id : order) {
        const auto& l = layers_[id];
        const bool tint = l.r != 255 || l.g != 255 || l.b != 255;
        const int ox = l.x + l.dx + l.bx, oy = l.y + l.dy + l.by;
        const int x1 = std::max(0, ox), x2 = std::min(width, ox + l.bw);
        for (int y = std::max(0, oy); y < std::min(height, oy + l.bh); ++y) {
            const uint32_t* src = &l.pixels[size_t(y - oy) * l.bw];
            uint32_t* dst = out + size_t(y) * width;
            for (int x = x1; x < x2; ++x) {
                uint32_t p = src[x - ox];
                unsigned a = p >> 24;
                if (l.opa < 253) a = a * l.opa >> 8;
                // LVGL draws a layer's shapes, not its rectangle: where nothing
                // is, nothing is blended (its "over" would clear a faint pixel).
                if (!a) continue;
                if (tint) {
                    const unsigned r = ((p >> 16 & 255) * l.r + 127) / 255, g = ((p >> 8 & 255) * l.g + 127) / 255,
                                   b = ((p & 255) * l.b + 127) / 255;
                    p = r << 16 | g << 8 | b;
                }
                dst[x] = over((p & 0xffffff) | a << 24, dst[x]);
            }
        }
    }
}
} // namespace overlay
