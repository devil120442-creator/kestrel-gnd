#pragma once
// The recording's HUD overlay track (track 3 of the fpvOS recording, mime
// application/vnd.fpvos.overlay): what the pilot saw, as pixels per layer,
// composited by the reader in z order. No HUD logic in it, so a reader never
// changes when the HUD does.
//
// A sample is one frame's changes, little-endian:
//   u8  version (1)
//   u8  flags (1: sync - every layer is defined again and given whole)
//   u16 count of records, then each record:
//   u8  layer id, u8 op, the op's payload:
//     1 define   u8 z, u8 blend (0: straight-alpha over), u16 w, u16 h, u16 x, u16 y
//                (re)creates the layer: transparent, offset 0, opacity 255,
//                no tint, visible
//     2 image    u16 n, n x {u16 x, u16 y, u16 w, u16 h, u32 len, len bytes}:
//                rectangles of the layer replaced, in layer coordinates; the
//                bytes are zlib (RFC 1950) of w*h pixels, rows top down, each
//                pixel a little-endian u32 0xAARRGGBB (bytes B, G, R, A),
//                straight alpha
//     3 offset   i16 dx, i16 dy: where the layer is drawn, from its x, y
//     4 opacity  u8 opacity, u8 r, u8 g, u8 b: the layer drawn at opacity, its
//                colours multiplied by r, g, b (255, 255, 255: no tint)
//     5 show     u8 visible
// A sync sample defines every layer there is: a reader drops the others. A
// layer not shown (show 0, or opacity 2 or less) may be defined without its
// image: the image then comes in the sample that shows it. A frame that
// changes nothing is not written.
//
// The layer ids, the same from both engines (the AR9311s' LVGL view,
// ui_lvgl/view_overlay.cpp; the VRX Pro's GLES HUD, hud/osd_overlay.cpp):
//   0-7  the HUD's regions by index - 0 the left wing, 1 the right (the VRX
//        Pro has those two: its canopy's halves)
//   8, 9 the link warning's glow, top and bottom rail: a white alpha mask,
//        faded and pulsed by its opacity, amber or red by its tint
//   10   the Betaflight OSD
//   11   the clock
// z is each engine's drawing order. The Dynamic HUD's motion is each layer's
// offset; the VRX Pro's bank (a tilt of up to 3.5 degrees at MEDIUM) is not
// in the track.
//
// The reader composes as LVGL does on the receiver (ui_lvgl/argb_blend.c):
// layers by z (then id), each pixel's colour tinted ((c * t + 127) / 255),
// its alpha times the opacity (a * o >> 8, unless o >= 253), a layer at
// opacity 2 or less not drawn, pixels of alpha 0 (after the opacity) not
// drawn, and LVGL's straight-alpha "over" on a transparent screen
// (Decoder::compose). Any player's own "over" is the same
// within a unit or two.
#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace overlay {
constexpr const char* kMime = "application/vnd.fpvos.overlay";
constexpr uint8_t kVersion = 1;
enum Op : uint8_t { Define = 1, Image = 2, Offset = 3, Opacity = 4, Show = 5 };
constexpr uint8_t kSync = 1;

// Where samples go: the MP4 writer's overlay track. Called on the encoder's
// worker thread, in time order, t_us on the recording's timeline (the first
// video sample is 0); finish() once the recording ends, at its end.
class Sink {
public:
    virtual ~Sink() = default;
    virtual void sample(const uint8_t* bytes, size_t size, uint64_t t_us, bool sync) = 0;
    virtual void finish(uint64_t end_us) { (void)end_us; }
};
// The MP4 writer's generic data track behind Sink, once it has one (the
// multi-track writer: add_meta_track(entry, mime), put_meta_sample(track,
// bytes, size, t, dur, sync)). A sample lasts until the next one, so each is
// written when the next comes (the last at finish()). Not used yet: the
// recorder makes one per recording.
template <class Writer, class Track> class MetaTrackSink final : public Sink {
public:
    MetaTrackSink(Writer& writer, Track track) : writer_(writer), track_(track) {}
    void sample(const uint8_t* bytes, size_t size, uint64_t t_us, bool sync) override {
        if (holding_) writer_.put_meta_sample(track_, held_.data(), held_.size(), held_t_, t_us > held_t_ ? t_us - held_t_ : 1, held_sync_);
        held_.assign(bytes, bytes + size); held_t_ = t_us; held_sync_ = sync; holding_ = true;
    }
    void finish(uint64_t end_us) override {
        if (holding_) writer_.put_meta_sample(track_, held_.data(), held_.size(), held_t_, end_us > held_t_ ? end_us - held_t_ : 1, held_sync_);
        holding_ = false;
    }
private:
    Writer& writer_;
    Track track_;
    std::vector<uint8_t> held_;
    uint64_t held_t_ = 0;
    bool held_sync_ = false, holding_ = false;
};

struct Stats {
    uint64_t frames = 0;          // frames given (end() calls with records)
    uint64_t samples = 0, syncs = 0, bytes = 0;
    uint64_t dropped = 0;         // frames not written: the worker was behind
    uint64_t drops = 0;           // times it fell behind (each ends at a sync)
    uint64_t raw_bytes = 0;       // pixels before deflate
    uint64_t deflate_us = 0;      // the worker's CPU time
    size_t queue_peak = 0;        // bytes of pixels waiting, at most
    std::array<uint64_t, 256> layer_bytes{};  // each layer's records in the samples
};

// Builds samples from the capture's calls (UI thread) and deflates them on a
// worker thread. Its queue is bounded: a frame that would overflow it is
// dropped, and so is every frame after it until a sync sample (begin() asks
// for one at once): the UI never waits.
class Encoder {
public:
    struct Options {
        // A sync sample gives every layer whole: on the Nano VRX + Ascent Lite
        // flight (12-18) syncs were 62% of the pixels and 70% of the deflate
        // at 2 s and level 6, and the recording's deflate took ~18% of an A53
        // core on a receiver with none to spare. A player rewinds to the sync
        // before where it lands (dvr/stream_player.cpp), so a longer interval
        // only means more samples applied after a seek, never a missing HUD.
        uint64_t sync_interval_us = 10000000;
        size_t queue_bytes = 4u << 20;   // pixels waiting for the worker (a sync sample's are ~2.6 MB at 1080p)
        // zlib's levels. On the SteadyDigital flight: 3/6 123 KB/s for 7.8 ms/s
        // of an Apple M5 core, 6/6 113 KB/s for 10.5, 1/1 181 KB/s for 4.2
        // (an A53 is ~17x slower). On the 12-18 flight's syncs level 1 took
        // 37% of level 6's time for 1.7x the bytes (still ~1% of the video's).
        // On a P1 Nano VRX bench (12-19, the 15:11 tricks flight replayed,
        // recording): level 1 deflated in 4.2 s what 3 did in 4.6 s, for 1.2x
        // the bytes - rec-overlay 6.8% of a core against 7.4%. Kept at 3.
        // image() keeps each layer's pixels as recorded, to give only what
        // changed: layers up to this many pixels (a 1080p HUD panel is ~0.25 M,
        // 1 MB of RAM while recording; Betaflight's full-screen band is not).
        size_t shadow_pixels = 512u << 10;
        int level = 3;
        int sync_level = 1;              // a sync sample's (-1: level)
        int strategy = 0;                // zlib's (Z_DEFAULT_STRATEGY)
        bool threaded = true;            // false: deflate in end() (tests)
    };
    explicit Encoder(Sink& sink) : Encoder(sink, Options()) {}
    Encoder(Sink& sink, Options options);
    ~Encoder();
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;
    // The recording's t = 0 on the capture's clock (the View's now).
    void start(uint64_t origin_us);
    // Writes what is queued, then Sink::finish at now_us.
    void finish(uint64_t now_us);
    // One frame. begin() says whether it is a sync sample: then the capture
    // defines every layer and gives it whole, with its offset, opacity and
    // visibility.
    bool begin(uint64_t now_us);
    void define(uint8_t layer, uint8_t z, int x, int y, int w, int h);
    // Copies w x h pixels (stride in pixels) at x, y of the layer.
    void image(uint8_t layer, int x, int y, int w, int h, const uint32_t* pixels, size_t stride);
    void image(uint8_t layer, int x, int y, int w, int h, std::vector<uint32_t>&& pixels);
    // An alpha mask as white pixels of that alpha (a tinted layer's image).
    void image_alpha(uint8_t layer, int x, int y, int w, int h, const uint8_t* alpha, size_t stride);
    void offset(uint8_t layer, int dx, int dy);
    void opacity(uint8_t layer, uint8_t opa, uint8_t r, uint8_t g, uint8_t b);
    void show(uint8_t layer, bool visible);
    void end();
    bool started() const { return started_; }
    Stats stats() const;
    // Waits until the worker has written everything queued (tests, tools).
    void drain();
private:
    // Pixels, or an alpha mask made white pixels on the worker (a quarter of
    // the memory while queued).
    struct Rect { uint16_t x, y, w, h; std::vector<uint32_t> pixels; std::vector<uint8_t> alpha; };
    struct Record { uint8_t layer, op; std::array<uint8_t, 10> fixed; uint8_t fixed_size; std::vector<Rect> rects; };
    struct Frame { uint64_t t = 0; bool sync = false; size_t bytes = 0; std::vector<Record> records; };
    Record& record(uint8_t layer, uint8_t op);
    // A layer as the samples given so far leave it (UI thread). valid: it is
    // the reader's too; not after a dropped frame or a partial image the
    // encoder could not place, until the layer is given whole.
    struct Shadow { int w = 0, h = 0; bool valid = false; std::vector<uint32_t> pixels; };
    struct Box { int x, y, w, h; };
    void changed(Shadow& s, int x, int y, int w, int h, const uint32_t* pixels, size_t stride, std::vector<Box>& out);
    std::array<Shadow, 256> shadows_;
    void write(Frame& frame);           // worker: serialize, deflate, emit
    void run();
    Sink& sink_;
    Options options_;
    uint64_t origin_ = 0, last_sync_ = 0;
    bool started_ = false, force_sync_ = true, dropping_ = false, in_frame_ = false;
    Frame frame_;
    // Worker side.
    struct Z; Z* z_ = nullptr; Z* z_sync_ = nullptr;
    uint64_t last_t_ = 0;                // the last sample's (they never share one)
    bool any_ = false;
    mutable std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::deque<Frame> queue_;
    size_t queued_bytes_ = 0;
    bool busy_ = false, quit_ = false;
    Stats stats_;
    std::thread worker_;
};

// The reference reader: applies samples and composes the layers as the
// receiver's LVGL does.
struct Layer {
    bool defined = false, visible = true;
    uint8_t z = 0, blend = 0;
    int x = 0, y = 0, w = 0, h = 0, dx = 0, dy = 0;
    uint8_t opa = 255, r = 255, g = 255, b = 255;
    std::vector<uint32_t> pixels;   // bw x bh; empty: transparent (a lazy decoder's, until drawn on)
    // The part of the layer the pixels cover, in layer coordinates: all of it
    // (0, 0, w, h), or in a cropping decoder what has been drawn on - the
    // rest is transparent.
    int bx = 0, by = 0, bw = 0, bh = 0;
    bool stale = false;             // defined again over the last pixels, not yet drawn on (inside apply())
    uint32_t version = 0;           // changes whenever the pixels do (never 0 once defined)
    // The pixels changed since clear_damage(), a box in layer coordinates
    // (x0 >= x1: none) - a player's repaint.
    int dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0;
};
class Decoder {
public:
    // lazy: a layer's pixels are allocated only once something not
    // transparent is drawn on it (a player's memory: an empty full-screen
    // layer, as the Betaflight OSD's off, costs nothing).
    // crop (with lazy): a layer's pixels cover only the box drawn on so far,
    // and a layer defined again at the same size keeps them (no second copy
    // of every layer at each sync sample). On a P1 Nano VRX (137 MB) a
    // recording's full-screen layer with a 276 x 34 figure on it was 8.3 MB,
    // and twice that at a sync: playing it ran the receiver out of memory.
    explicit Decoder(bool lazy = false, bool crop = false) : lazy_(lazy), crop_(lazy && crop) {}
    // false: malformed (error() says why); the layers are then as far as it went.
    bool apply(const uint8_t* bytes, size_t size);
    // Every layer gone (a player's seek).
    void reset();
    // Clears out (width x height, ARGB8888) and draws every visible layer.
    void compose(uint32_t* out, int width, int height) const;
    const std::array<Layer, 256>& layers() const { return layers_; }
    const std::string& error() const { return error_; }
    // The pixel buffers layers let go of (redefined, dropped, reset), for a
    // reader that may still be drawing from them to free later; a decoder
    // with keep_retired false (the default) frees them at once.
    void keep_retired(bool keep) { keep_ = keep; }
    std::vector<std::vector<uint32_t>> take_retired() { auto r = std::move(retired_); retired_.clear(); return r; }
    void clear_damage() { for (auto& l : layers_) l.dx0 = l.dy0 = l.dx1 = l.dy1 = 0; }
private:
    void retire(Layer& l);
    std::array<Layer, 256> layers_{};
    std::string error_;
    bool grow(Layer& l, int x, int y, int w, int h);
    bool lazy_ = false, crop_ = false, keep_ = false;
    uint32_t serial_ = 0;
    std::vector<std::vector<uint32_t>> retired_;
};
// One pixel of LVGL's straight-alpha "over" (ui_lvgl/argb_blend.c's mix).
uint32_t over(uint32_t f, uint32_t b);
} // namespace overlay
