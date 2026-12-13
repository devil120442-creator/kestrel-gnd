#pragma once
// What the AR draws over one picture - the gates as hologram portals - in the picture's
// pixels, with no drawing API: one mesh of coloured triangles, the gates' number plates,
// and the race's text. The HUD draws the mesh with its canvas in one call; the replay tool
// rasterizes it.
//
// Every vertex is a point in the world bent through the lens (ar/lens.hpp) on the CPU, so
// the gates curve as the fisheye curves the picture, and nothing needs more than GLES 2's
// coloured triangles. Colours are premultiplied; alpha 0 adds light (a glow), alpha above
// 0 covers (the dark rim that keeps a glow legible over bright sky).
//
// A gate: a hoop of light (a soft glow, a bright core, and by day a dark rim under them),
// a faint pane filling it, brighter towards the hoop, rings sliding in through it towards
// its centre, and a small ring at the centre. Nothing holds it up: it is where it is in the
// air. The next gate is the theme's accent (the HUD's colour for "live"), the one after
// its data colour, the rest its quiet grey. A pass flares the pane and the hoop, and streaks rush out from the middle of the picture (the gate is behind the camera by then). A racing line runs
// on to the next gates, a little below their centres; an arrow at the edge points to the
// next gate when it is out of the picture; the best lap's ghost is a ring.
#include <cstdint>
#include <string>
#include <vector>

#include "ar/course.hpp"
#include "ar/lens.hpp"
#include "ar/race.hpp"

namespace ar {

struct Rgb {
    float r = 1, g = 1, b = 1;
};

// The HUD theme's roles (hud/hud_theme.hpp), as the AR uses them.
struct Palette {
    Rgb next{ 0.7f, 1.0f, 0.0f };          // accent: the gate to fly through
    Rgb after{ 0.0f, 0.9f, 1.0f };         // data: the one after it, the racing line
    Rgb other{ 0.55f, 0.62f, 0.7f };       // quiet: the rest
    Rgb ground{ 0.024f, 0.125f, 0.2f };    // the dark under the light
    Rgb text{ 1, 1, 1 };
};

struct Mesh2D {
    std::vector<float> v;   // per vertex x, y, r, g, b, a - premultiplied; triangles
    int vertices() const { return (int)(v.size() / 6); }
    void clear() { v.clear(); }
    void vertex(float x, float y, float r, float g, float b, float a) { v.insert(v.end(), { x, y, r, g, b, a }); }
};

struct Plate {                   // a gate's number, over its top
    float x = 0, y = 0;          // the plate's centre, picture pixels
    float size = 40;             // its height
    Rgb colour;
    float alpha = 1;
    int number = 1;
};

struct RaceText {
    bool show = false;
    bool in_lap = false;
    double lap_s = 0, best_s = 0;  // best_s 0: none yet
    int gate = 1, gates = 0;       // the next, 1-based
    double dist_m = -1;            // to it; -1: no position
    std::string flash;             // "BEST LAP 18.21" after a lap, or a command's reply, for a moment
    bool flash_best = false;
    bool recording = false;        // a course being recorded: gates is how many so far
    int lap = 0;                   // the lap being flown, from 1 (0: none)
    bool has_delta = false;        // against the best lap (Race::delta)
    double delta_s = 0;
    std::string course;            // its name ("COURSE 3")
    bool no_heading = false;       // north not known yet (no compass, not flown fast yet)
    std::vector<double> laps;      // this flight's laps so far, oldest first (the corner's counter)
    // After landing (disarmed) with laps flown: the flight's race, for a while.
    struct Summary {
        bool show = false;
        double since = 0;          // seconds since landing
        std::string course;
        std::vector<double> laps;  // each lap's time, oldest first
        double best = 0, avg = 0, last = 0, total = 0;
        bool new_best = false;     // better than any lap on this course before this flight
        double before = 0;         // the best before this flight (0: none)
    } summary;
};

struct Scene {
    Mesh2D mesh;
    std::vector<Plate> plates;
    RaceText race;
    void clear() { mesh.clear(); plates.clear(); race = RaceText(); }
};

struct SceneState {
    Palette pal;
    bool day = true;                 // the dark rim under the light
    bool line = true;                // the racing line
    bool ghost = true;
    std::vector<double> pass_t;      // when each gate was last passed (bursts its bubble)
    std::vector<Vec3> pass_p;        // where the aircraft was then
    float add_alpha = 0.5f;          // light added also covers this much of its brightness (0: added alone)
};

// Adds this moment's AR to out. Nothing without attitude; the gates need a position too.
void build_scene(const Lens& lens, const Pose& pose, const std::vector<GateNed>& gates,
                 const Race& race, double t, const SceneState& st, Scene* out);

// "1:02.34" or "12.34"
std::string format_time(double s);

}  // namespace ar
