#pragma once
// Which way the camera is travelling, from the picture alone.
//
// Corners are found in one picture and followed into the next (Lucas-Kanade, coarse to
// fine, there and back). Between two pictures a point of the still world moves for two
// reasons: the camera turned - every point by the same rotation - and the camera moved -
// each point along the great circle through the direction of travel, away from it, the
// nearer the farther. Fitting both (the turn started from the gyro's) leaves the direction
// of travel in the camera's own axes: what the pose turns into the world and compares with
// the GPS velocity (PoseFilter::travel) - north, with no sideslip or wind in it.
//
// After the vision study (ar-vision-study.md): 4 to 5 degrees a pair of pictures, 1.5 a
// second, on three flights. No maps, no memory beyond the last picture.
#include <cstdint>
#include <functional>
#include <vector>

#include "ar/geom.hpp"
#include "ar/lens.hpp"

namespace ar {

struct FlowConfig {
    int max_corners = 160;
    int min_dist = 14;           // pixels between corners
    int block = 7;               // the corner measure's window
    double quality = 0.005;      // of the best corner's measure
    int win = 15;                // the tracker's window (odd)
    int levels = 4;              // pyramid levels, the picture itself included
    int iters = 20;
    double back_px = 0.5;        // there and back must come this near
    int mask_margin = 5;         // a corner this near something masked is not taken
};

struct TrackedPoint { float x0, y0, x1, y1; };

// Corners of the last picture given followed into this one. Pictures are 8-bit grey, w x h,
// rows from the top; mask (same size, or null) is 0 where the picture is not the world
// (the HUD, the aircraft's own arm).
class FlowTracker {
public:
    void configure(const FlowConfig& c) { cfg_ = c; }
    // Where a point of the last picture should be in this one before looking (the gyro's turn
    // says, for a point far away): the search starts there, so a fast turn loses nothing.
    using Guess = std::function<bool(float x, float y, float* gx, float* gy)>;
    // False for the first picture or when too little was followed. `pairs` is filled either way.
    bool step(const uint8_t* grey, const uint8_t* mask, int w, int h, std::vector<TrackedPoint>* pairs,
              const Guess& guess = nullptr);
    void reset() { have_ = false; }

private:
    struct Level { int w = 0, h = 0; std::vector<float> px; };
    using Pyramid = std::vector<Level>;
    void build(const uint8_t* grey, int w, int h, Pyramid* p) const;
    void corners(const Level& l, const uint8_t* mask, std::vector<float>* xy) const;
    bool track(const Pyramid& a, const Pyramid& b, float x, float y, float gx, float gy, float* ox, float* oy) const;

    FlowConfig cfg_;
    bool have_ = false;
    Pyramid prev_;
    std::vector<uint8_t> prev_mask_;
};

struct TravelFit {
    Vec3 dir;                 // the direction of travel, camera axes of the first picture, unit
    Quat turn;                // first-from-second camera, as fitted
    int used = 0;             // points that agree (within 1.5 px)
    double rms_px = 0;        // their misfit
    double parallax_px = 0;   // how far the points moved beyond the turn: the median and
    double parallax90_px = 0; // the 90th percentile
    double sd_deg = 0;        // the direction's own uncertainty from the fit
};

// The direction of travel from followed points. `lens` is the lens of the pictures the
// points are in (their size); turn0 is the gyro's first-from-second camera rotation.
// False when the points do not say (too few, no parallax).
bool fit_travel(const Lens& lens, const std::vector<TrackedPoint>& pts, const Quat& turn0, TravelFit* out);

// Where a far point at pixel (x, y) of the first picture is in the second, by the turn
// between them (first-from-second camera): FlowTracker's guess. False when it leaves the lens.
bool turned_pixel(const Lens& lens, const Quat& turn, float x, float y, float* ox, float* oy);

}  // namespace ar
