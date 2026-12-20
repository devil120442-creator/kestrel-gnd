#pragma once
// Where the HUD sits on the screen: DISPLAY > HUD Height and HUD Inset (and
// the fpvOS configurator's hud_height, hud_inset), for both HUD engines.
//
//   height  moves the canopy up (positive) or down, in percent of the
//           screen's height;
//   inset   brings it in from the screen's edges towards the centre, in
//           percent of the screen's width from the left and right edges and
//           of its height from the bottom: for optics that cut the edges off
//           or make them hard to see.
//
// What moves is the canopy's two blades (and the ARENA panels, and the
// picker's names over them), whole: nothing else. The clock, the resources
// readout, the trick score, the link edge's glow and the Betaflight OSD stay
// where they are. Both 0 by default: the canopy exactly where it always was.
// Neither changes the size of anything (UI Scaling does that, and Picture
// Size shrinks the whole picture). The frame below (edges, pixels, world)
// is the one the blades sit against: an edge never leaves the screen, so a
// canopy raised past its inset sits at the screen's bottom no lower.
//
// The engines take the frame once, when the setting changes (the AR9311s'
// LVGL HUD lays itself out again then; the VRX Pro's GLES HUD reads it in its
// frame's boundaries): nothing about it costs a frame.
#include <algorithm>

namespace hud_place {

inline constexpr int kInsetMin = 0, kInsetMax = 20, kHeightMin = -20, kHeightMax = 20, kStep = 2;

inline bool valid_inset(int v) { return v >= kInsetMin && v <= kInsetMax && v % kStep == 0; }
inline bool valid_height(int v) { return v >= kHeightMin && v <= kHeightMax && v % kStep == 0; }

struct Placement {
    int inset = 0;    // percent, kInsetMin..kInsetMax in kSteps
    int height = 0;   // percent, positive up, kHeightMin..kHeightMax in kSteps
    bool none() const { return inset == 0 && height == 0; }
    bool operator==(const Placement& o) const { return inset == o.inset && height == o.height; }
    bool operator!=(const Placement& o) const { return !(*this == o); }
};

// How far in from each of the screen's edges the HUD's own edge is, as a
// fraction of the screen's width (left, right) or height (top, bottom).
struct Edges {
    float left = 0, right = 0, top = 0, bottom = 0;
};
inline Edges edges(const Placement& p) {
    const float in = std::clamp(p.inset, kInsetMin, kInsetMax) / 100.0f;
    const float up = std::clamp(p.height, kHeightMin, kHeightMax) / 100.0f;
    return {in, in, std::max(0.0f, in - up), std::max(0.0f, in + up)};
}

// The HUD's frame in screen pixels, y down from the top: the screen itself
// when the placement is none.
struct Rect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float width() const { return x1 - x0; }
    float height() const { return y1 - y0; }
    float cx() const { return (x0 + x1) / 2; }
};
inline Rect pixels(int width, int height, const Placement& p) {
    const Edges e = edges(p);
    return {width * e.left, height * e.top, width * (1 - e.right), height * (1 - e.bottom)};
}
// What an element anchored to the bottom (dy_bottom) or the top (dy_top) of
// the screen moves by, pixels, down positive.
inline float dy_bottom(int height, const Placement& p) { return -height * edges(p).bottom; }
inline float dy_top(int height, const Placement& p) { return height * edges(p).top; }
inline float dx_left(int width, const Placement& p) { return width * edges(p).left; }
inline float dx_right(int width, const Placement& p) { return -width * edges(p).right; }

// The same frame in the GLES OSD's frustum units (x right, y up, the screen
// -fw..fw by -fh..fh at the HUD's depth).
struct World {
    float left = 0, right = 0, bottom = 0, top = 0;
};
inline World world(float fw, float fh, const Placement& p) {
    const Edges e = edges(p);
    return {-fw + 2 * fw * e.left, fw - 2 * fw * e.right, -fh + 2 * fh * e.bottom, fh - 2 * fh * e.top};
}

}  // namespace hud_place
