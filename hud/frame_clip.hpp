// HUD Inset on the VRX Pro: the wings cut at the HUD's own edges.
#pragma once

#include <algorithm>
#include <cmath>

#include "display/display.hpp"
#include "render/canvas.hpp"
#include "ui/hud_place.hpp"

namespace hud {

// HUD Inset: the panels' ground and rails run past the screen's edge on
// purpose (kBleed), so that the edge cuts them. Brought in from it, they are
// cut at the HUD's own edges instead, inside the picture's clip, and the clip
// put back after. The AR9311s' wing regions start there too
// (ui_lvgl/canopy_wedge.hpp canopy_wing_region).
template <class In> class FrameClip {
public:
    FrameClip(render::Canvas& canvas, const In& in) : canvas_(canvas), in_(in) {
        on_ = in.clip_w > 0 && (in.place.left > 0 || in.place.right > 0);
        if (!on_) return;
        const int l = in.clip_x + (int)lroundf(in.clip_w * in.place.left);
        const int r = in.clip_x + in.clip_w - (int)lroundf(in.clip_w * in.place.right);
        canvas_.clip(l, in.clip_y, std::max(1, r - l), in.clip_h);
    }
    ~FrameClip() { if (on_) canvas_.clip(in_.clip_x, in_.clip_y, in_.clip_w, in_.clip_h); }
    FrameClip(const FrameClip&) = delete;
    FrameClip& operator=(const FrameClip&) = delete;
private:
    render::Canvas& canvas_;
    const In& in_;
    bool on_ = false;
};

// The picture's rectangle (frame_begin's clip) into a CanopyIn, for FrameClip.
template <class In> void picture_clip(const display::Display* dev, int W, int H, In& in) {
    in.clip_x = 0; in.clip_y = 0; in.clip_w = W; in.clip_h = H;
    if (dev) dev->picture_rect(W, H, in.clip_x, in.clip_y, in.clip_w, in.clip_h);
}

// A picture clip and the HUD's edges, for a panel that is not the canopy's
// (the ARENA wings, hud_arena.cpp).
struct EdgeClip {
    hud_place::Edges place;
    int clip_x = 0, clip_y = 0, clip_w = 0, clip_h = 0;
};

}  // namespace hud
