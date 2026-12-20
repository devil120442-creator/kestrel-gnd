#pragma once
// The recording's HUD overlay track (ui/overlay_track.hpp) from the VRX Pro's
// HUD: what OSD::capture_overlay (hud/osd_overlay.cpp) keeps between frames,
// and what the strip's draws note for it (hud_strip.cpp).
//
// The HUD here is drawn as GPU geometry, every frame, into one framebuffer:
// there are no layers to read. So each recorded layer is drawn a second time,
// at rest (without the Dynamic HUD's motion), into a texture of its own
// (Canvas::begin_layer); the GPU compares it in 16 x 16 tiles with the last
// frame's (Canvas::layer_tiles), and only the tiles that changed are read
// back, made straight alpha, and given to the encoder. The motion goes in as
// each layer's offset; the warning's fade and pulse as its opacity, its amber
// or red as its tint. The layer ids, ops and meaning are the AR9311s'
// (ui_lvgl/view_overlay.cpp):
//
//    0  left wing (the canopy's left half)        z 2
//    1  right wing (its right half)                z 3
//    8  warning glow, top rail (an alpha mask)    z 5
//    9  warning glow, bottom rail                 z 6
//   10  Betaflight OSD                            z 4
//   11  clock                                     z 1
#include <cstdint>
#include <mutex>
#include <vector>

#include "render/canvas.hpp"

namespace overlay { class Encoder; }
class OSD;

class HudOverlay {
public:
    // What draw_top_strip drew of the clock this frame, and draw_link_edge of
    // the warning: noted as they draw, every frame, taken by the capture.
    struct Clock {
        bool drawn = false;
        char text[16] = {0};
        float x = 0, y = 0, icon = 0, gap = 0, scale = 0;
        bool operator==(const Clock& o) const;
    };
    struct Edge {
        bool drawn = false;
        float fw = 0, fh = 0, depth = 0, strength = 0;   // the rails' shape
        float a = 0, r = 0, g = 0, b = 0;                // the fade and pulse, the colour
    };
    Clock clock;
    Edge edge;

    // Time spent in the capture since last asked, microseconds (tests).
    static uint64_t take_us(OSD& osd);

private:
    friend class OSD;
    friend struct HudOverlayFree;
    friend HudOverlay* hud_overlay_new();
    HudOverlay();
    ~HudOverlay();
    enum Group { kCanopy, kEdge, kBf, kClock, kGroups };
    struct Rect {
        int x = 0, y = 0, w = 0, h = 0;
        bool empty() const { return w <= 0 || h <= 0; }
    };
    struct Layer {
        uint8_t id, z;
        Group group;
        int region;           // 0 whole, 1 left / top half, 2 right / bottom half
        bool alpha;           // given as an alpha mask (the warning)
        bool known = false, pending = false;
        bool placeholder = false;   // defined before it held anything
        Rect rect;
        // As the reader has them now.
        int dx = 0, dy = 0;
        uint8_t opa = 255, r = 255, g = 255, b = 255;
        bool visible = true;
    };
    struct Texture {
        render::ImageId tex[2] = {0, 0};
        int cur = 0;
        bool have_before = false;
        bool drawn = false;   // this frame
        bool kept = false;    // as the last redraw left it (a frame between redraws shows that)
        std::vector<uint8_t> tiles;
        Clock clock_key;      // what the clock's holds (drawn again only on a change)
        Edge edge_key;        // the rails' likewise
    };

    std::mutex mutex_;                     // set_overlay against the HUD's thread
    overlay::Encoder* encoder_ = nullptr;
    bool fresh_ = true;                    // a new encoder: every layer defined again
    int w_ = 0, h_ = 0;
    Texture groups_[kGroups];
    std::vector<Layer> layers_;
    std::vector<uint8_t> rgba_;
    std::vector<uint32_t> argb_;
    std::vector<uint8_t> alpha_;
    uint64_t us_ = 0;
    // Pacing. A redraw compared and read at once waits for the GPU (GLES 2's
    // reads are synchronous): done every HUD frame, 67 ms of each on the VRX
    // Pro, its HUD went from the screen's rate to 14 fps while recording. So
    // the layers are redrawn at most every kRedrawMinUs, and no sooner than
    // kRedrawGapTimes what the last one cost; a held group's comparison is
    // asked for and taken a frame or more later, when the GPU has it; and
    // between redraws a frame says only what costs no GPU: where each layer
    // is (the Dynamic HUD), the warning's fade and pulse, every kMotionUs.
    // Off for a test that compares every frame with its screen.
    static constexpr uint64_t kRedrawMinUs = 66000, kRedrawMaxUs = 500000, kMotionUs = 33000;
    static constexpr int kRedrawGapTimes = 4;   // a redraw's cost, this many times over, before the next
    bool paced_ = true;
    bool turn_ = false;   // whose turn of the canopy and Betaflight (the capture)
    // The group whose comparison is asked for and not taken (-1: none), since
    // when; taken once the GPU has it, or kTakeLateUs on whatever it says.
    static constexpr uint64_t kTakeLateUs = 100000;
    int asked_ = -1;
    uint64_t asked_us_ = 0;
    uint64_t redraw_due_ = 0, motion_due_ = 0;
    // The capture's cost over a recording, said when it ends: captures, and
    // the time in the redraws, the tile comparisons and the reads back.
    struct Cost { uint64_t frames = 0, captures = 0, moves = 0, us = 0, draw_us = 0, tiles_us = 0, read_us = 0, max_us = 0; } cost_;

    void release(render::Canvas& canvas);
    Rect region(const Layer& l) const;
    // The tiles of t in r with these bits, as a pixel rectangle (empty: none).
    Rect tiles_bbox(const Texture& t, const Rect& r, uint8_t bits) const;
    void give(render::Canvas& canvas, overlay::Encoder& enc, Layer& l, const Rect& r);
};
