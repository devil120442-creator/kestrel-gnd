// Host test of the AR gates (ar/): the geometry, the lens, the course file, dropping a
// gate, the race, and a whole made-up flight (tools/test/ar_synth.hpp) through a
// Session - gates drawn where the truth says, laps counted, and a recording that plays
// back to the same.
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>

#include "ar/flow.hpp"
#include "ar/session.hpp"
#include "tools/test/ar_synth.hpp"

using namespace ar;

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static bool near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

// The trackers, as these tests were written for: the made-up flights send no flight
// controller accelerometer (the replays of recorded flights check the Kalman filter on it).
static PoseConfig trackers() {
    PoseConfig pc;
    pc.ekf = pc.ekf_accel = pc.ekf_fc_accel = false;
    pc.fc_acc_tilt_deg = -1;
    pc.ekf_baro_m = 0.10;
    pc.ekf_q_accel = 0.3;
    pc.baro_pitch_m_per_deg = 0;
    pc.baro_pitch_tau_s = 0;
    pc.gps_delay_s = 0.15;           // the fixes below come 0.15 s late, as an older receiver's did
    return pc;
}

static void geometry() {
    // heading_of(from_euler) is the heading, whatever the roll and pitch (under 90)
    CHECK(near(heading_of(from_euler(20, -30, 123)), 123, 1e-9));
    CHECK(near(heading_of(from_euler(0, 0, 359)), 359, 1e-9));
    // Pitch nose up: the nose points up (-z).
    Vec3 nose = rotate(from_euler(0, 30, 0), { 1, 0, 0 });
    CHECK(near(nose.z, -0.5, 1e-9) && near(nose.x, std::sqrt(0.75), 1e-9));
    // Roll right: the right side goes down (+z).
    Vec3 right = rotate(from_euler(30, 0, 0), { 0, 1, 0 });
    CHECK(near(right.z, 0.5, 1e-9));
    // Heading 90: the nose points east.
    nose = rotate(from_euler(0, 0, 90), { 1, 0, 0 });
    CHECK(near(nose.y, 1, 1e-9));
    // The camera, tilted up 30: its lens along the nose and up; its x to the right; its y down and forward.
    const Quat m = camera_mount(30);
    Vec3 z = rotate(m, { 0, 0, 1 }), x = rotate(m, { 1, 0, 0 }), y = rotate(m, { 0, 1, 0 });
    CHECK(near(z.x, std::cos(30 * kDeg), 1e-9) && near(z.z, -0.5, 1e-9));
    CHECK(near(x.y, 1, 1e-9));
    CHECK(near(y.z, std::cos(30 * kDeg), 1e-9) && near(y.x, 0.5, 1e-9));
    CHECK(near(angle_diff(10, 350), 20, 1e-9) && near(angle_diff(350, 10), -20, 1e-9));
    // from_matrix(qmat(q)) == q (or -q)
    const Quat q = motion::qnorm(Quat{ 0.3, -0.7, 0.2, 0.6 });
    double mm[9];
    motion::qmat(q, mm);
    const Quat r = from_matrix(mm);
    CHECK(near(std::fabs(r.w * q.w + r.x * q.x + r.y * q.y + r.z * q.z), 1, 1e-9));
    // Latitude and longitude to metres and back; a degree of latitude is 111.2 km.
    Geo geo;
    geo.set_origin(45.5, -73.6);
    Vec3 p = geo.to_ned(45.501, -73.6, 12);
    CHECK(near(p.x, 111.19, 0.05) && near(p.y, 0, 1e-6) && p.z == -12);
    p = geo.to_ned(45.5, -73.599, 0);
    CHECK(near(p.y, 111.19 * std::cos(45.5 * kDeg), 0.05));
    double lat, lon;
    geo.to_latlon({ 123.4, -56.7, 0 }, &lat, &lon);
    p = geo.to_ned(lat, lon, 0);
    CHECK(near(p.x, 123.4, 1e-6) && near(p.y, -56.7, 1e-6));
}

static void lens() {
    Lens l = Lens::fisheye_hfov(1920, 1080, 150);
    double u, v;
    CHECK(l.project({ 0, 0, 1 }, &u, &v) && u == 960 && v == 540);
    // 75 degrees right: the picture's edge
    CHECK(l.project({ std::sin(75 * kDeg), 0, std::cos(75 * kDeg) }, &u, &v) && near(u, 1920, 1e-6) && near(v, 540, 1e-6));
    // 45 degrees down: f * pi/4 below the centre
    CHECK(l.project({ 0, 1, 1 }, &u, &v) && near(v, 540 + l.f * kPi / 4, 1e-6));
    // behind, past 100 degrees: not drawn
    CHECK(!l.project({ 0, 0, -1 }, &u, &v));
    CHECK(l.project({ 1, 0, -0.1 }, &u, &v) && !l.inside(u, v));   // 96 degrees: drawn, off the picture
    Lens p;
    p.kind = Lens::kPinhole;
    CHECK(p.project({ 0.1, 0, 1 }, &u, &v) && near(u, 960 + 81.4, 1e-6));
    CHECK(!p.project({ 0, 0, -1 }, &u, &v) && !p.project({ 1, 0, 0 }, &u, &v));
}

static void course_file() {
    char path[] = "/tmp/ar_test_course_XXXXXX";
    const int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    std::vector<Gate> g(2);
    g[0] = { 45.50000123, -73.60000456, 10, 90, 6 };
    g[1] = { 45.5001, -73.6002, 22.5, 270.5, 4 };
    CHECK(save_course(path, g));
    std::vector<Gate> back;
    CHECK(load_course(path, &back) && back.size() == 2);
    CHECK(near(back[0].lat, 45.50000123, 1e-8) && near(back[0].lon, -73.60000456, 1e-8));
    CHECK(back[1].height == 22.5 && back[1].heading == 270.5 && back[1].size == 4);
    // comments, short lines, no size, nonsense
    FILE* f = std::fopen(path, "w");
    std::fprintf(f, "# a course\n45.5 -73.6 10 0   # gate 1\n\n1 2\n95 0 1 1 1\n45.6 -73.5 5 180 -2\n");
    std::fclose(f);
    CHECK(load_course(path, &back) && back.size() == 2 && back[0].size == 6 && back[1].size == 6);
    CHECK(!load_course("/nonexistent/course.txt", &back) && back.empty());
    unlink(path);
    // a gate kept low (its 6 m sides into the ground) is drawn with its bottom 0.5 m up
    Geo geo;
    geo.set_origin(45.5, -73.6);
    CHECK(near(to_ned(geo, Gate{ 45.5, -73.6, 2.2, 0, 6 }).c.z, -3.5, 1e-6));
    CHECK(near(to_ned(geo, Gate{ 45.5, -73.6, 10, 0, 6 }).c.z, -10, 1e-6));
}

static Pose level_pose(double heading, double alt, double pitch = 0) {
    Pose p;
    p.att = p.pos = p.north = true;
    p.q = motion::qmul(from_euler(0, pitch, heading), camera_mount(0));
    p.p = { 5, 6, -alt };
    return p;
}

static void dropping() {
    GateNed g;
    const char* why = "";
    CHECK(drop_gate(level_pose(90, 10), 15, 5, 0, &g, &why));
    CHECK(near(g.c.x, 5, 1e-9) && near(g.c.y, 21, 1e-9) && near(g.c.z, -10, 1e-9) && near(g.heading, 90, 1e-9));
    CHECK(drop_gate(level_pose(0, 0.5, 20), 0, 5, 3, &g, &why) && g.c.z == -3.0);   // on the ground: its 5 m gate's bottom 0.5 m up
    CHECK(!drop_gate(level_pose(0, 10, -89), 15, 5, 0, &g, &why) && !std::strcmp(why, "camera straight up or down"));
    CHECK(!drop_gate(level_pose(0, 118), 15, 5, 0, &g, &why) && !std::strcmp(why, "above 120 m"));
    CHECK(!drop_gate(level_pose(0, 10), 15, 5, kMaxGates, &g, &why));
    Pose nopos = level_pose(0, 10);
    nopos.pos = false;
    CHECK(!drop_gate(nopos, 15, 5, 0, &g, &why) && !std::strcmp(why, "no GPS"));
}

static void racing() {
    // Three gates on a line north, 20 m apart, facing north; back south outside them.
    std::vector<GateNed> g(3);
    for (int i = 0; i < 3; i++) { g[i].c = { 20.0 * i, 0, -10 }; g[i].heading = 0; g[i].size = 4; }
    Race r;
    r.set_gates(g);
    std::vector<RaceEvent> ev;
    double t = 0;
    auto fly = [&](Vec3 a, Vec3 b, double secs) {
        for (int i = 1; i <= (int)(secs * 10); i++) { t += 0.1; r.step(t, lerp(a, b, i / (secs * 10)), &ev); }
    };
    const Vec3 start{ -10, 0, -10 }, end{ 50, 0, -10 }, back{ 50, 30, -10 }, home{ -10, 30, -10 };
    r.step(t, start, &ev);
    fly(start, end, 6);       // through 1, 2, 3
    CHECK(ev.size() == 3 && ev[0].kind == RaceEvent::kLapStart && ev[1].kind == RaceEvent::kPass && ev[1].gate == 1 && ev[2].gate == 2);
    CHECK(near(ev[0].t, 1.0, 1e-9) && r.in_lap() && r.next_gate() == 0);
    fly(end, back, 3); fly(back, home, 6); fly(home, start, 3);
    ev.clear();
    fly(start, end, 6);       // gate 1 ends the lap (18 s) and starts the next
    CHECK(ev.size() >= 2 && ev[0].kind == RaceEvent::kLap && near(ev[0].lap_s, 18, 1e-6) && ev[0].best);
    CHECK(r.has_best() && r.laps() == 1);
    CHECK(r.lap_number() == 2);
    double d = 99;
    CHECK(r.delta(&d) && near(d, 0, 0.11));   // gates 2 and 3 at the first lap's pace
    Vec3 gp;
    CHECK(r.ghost_at(t, &gp));   // 6 s into this lap: where the first was at 6 s
    CHECK(near(gp.x, 50, 0.6) && near(gp.y, 0, 0.6));
    // Missing the square (3.5 m + 1.5 m margin off the centre, sideways) does not count.
    r.restart();
    ev.clear();
    r.step(t += 0.1, { -10, 5.0, -10 }, &ev);
    fly({ -10, 5.0, -10 }, { 10, 5.0, -10 }, 2);
    CHECK(ev.empty() && !r.in_lap());
    fly({ 10, 3.0, -10 }, { -10, 3.0, -10 }, 2);   // inside the margin, flown backwards: counts
    CHECK(ev.size() == 1 && ev[0].kind == RaceEvent::kLapStart);
    // A GPS jump across a gate is not a pass.
    ev.clear();
    r.step(t += 0.1, { 15, 0, -10 }, &ev);
    r.step(t += 0.1, { 85, 0, -10 }, &ev);
    CHECK(ev.empty());
    // One gate: each pass is a lap.
    Race one;
    one.set_gates({ g[0] });
    ev.clear();
    t = 0;
    one.step(0, { -5, 0, -10 }, &ev);
    one.step(1, { 5, 0, -10 }, &ev);
    one.step(5, { -5, 0, -10 }, &ev);
    CHECK(ev.size() == 3 && ev[2].kind == RaceEvent::kLapStart);
    ev.clear();
    one.step(9, { 5, 0, -10 }, &ev);
    CHECK(ev.size() == 2 && ev[0].kind == RaceEvent::kLap && near(ev[0].lap_s, 4, 1e-9) && ev[1].kind == RaceEvent::kLapStart);
}

// Drives a Session from the synthetic flight; checks each picture against the truth.
struct Driver {
    Session& s;
    const ar_synth::Flight& fl;
    Lens lens;
    double worst_px = 0, worst_t = 0, sum_px = 0, worst_m = 0, north_t = -1;
    int frames = 0, checked = 0, laps = 0, best_laps = 0;
    double last_lap = 0;
    std::vector<double> frame_times = {};
    void gates(const std::vector<GateNed>& g) {
        s.set_gates(g, 0);
    }
    void gyro(double t, const Quat& q) { s.gyro(t, q); }
    void fc(double t, double r, double p, double h) { s.fc_attitude(t, r, p, h); }
    void fix(double t, const Vec3& ne, double sp, double c) { s.gps_ned(t, ne, 2, 12, sp, c); }
    void height(double t, double a, double v) { s.height(t, a, v); }
    void frame(double t) {
        frames++;
        frame_times.push_back(t);
        s.frame(t, nullptr);
        for (const RaceEvent& e : s.events())
            if (e.kind == RaceEvent::kLap) { laps++; last_lap = e.lap_s; best_laps += e.best; }
        if (t < 2.0) return;   // aligning
        const Pose p = s.pose(t), tr = fl.truth(t);
        if (!p.att || !p.pos) { worst_px = 1e9; return; }
        if (!p.north) return;   // not yet anchored (north from the course: not moving yet)
        if (north_t < 0) north_t = t;
        if (t < north_t + 3.0) return;   // the first alignment settling (gates sliding into place)
        // Position: GPS's noise, its lag taken off, and carried between fixes.
        worst_m = std::max(worst_m, norm(p.p - tr.p));
        // Attitude: every gate centre in the picture, where it is drawn (from the true
        // position) vs where it is.
        for (const GateNed& g : s.gates()) {
            double u0, v0, u1, v1;
            const Vec3 ct = rotate(motion::qconj(tr.q), g.c - tr.p);
            if (!lens.project(ct, &u0, &v0) || !lens.inside(u0, v0) || norm(ct) < 5) continue;
            const Vec3 ce = rotate(motion::qconj(p.q), g.c - tr.p);
            if (!lens.project(ce, &u1, &v1)) { worst_px = 1e9; continue; }
            const double e = std::hypot(u1 - u0, v1 - v0);
            sum_px += e;
            checked++;
            if (e > worst_px) { worst_px = e; worst_t = t; }
        }
    }
};

static void flight(const char* name, ar_synth::Flight fl, PoseConfig pc, double max_px, FILE* rec = nullptr) {
    SessionConfig sc;
    sc.pose = trackers();
    pc.tilt_deg = fl.tilt;
    pc.thrust_tau_s = 0;   // the made-up flight sways without its path following: no lean to read north from
    sc.pose = pc;
    sc.lens = Lens::fisheye_hfov(1920, 1080, 150);
    Session s;
    s.configure(sc);
    if (rec) s.record(rec);
    Driver d{ s, fl, sc.lens };
    fl.run(d);
    const double lap = 2 * kPi * fl.radius / fl.speed;
    std::printf("%s: %d pictures, north from %.2f s, %d gate checks, attitude error mean %.1f px, worst %.1f px at %.2f s; "
                "position worst %.2f m; %d laps, last %.2f s (true %.2f)\n",
                name, d.frames, d.north_t, d.checked, d.checked ? d.sum_px / d.checked : 0, d.worst_px, d.worst_t,
                d.worst_m, d.laps, d.last_lap, lap);
    CHECK(d.checked > 1000);
    CHECK(d.worst_px < max_px);
    CHECK(d.worst_m < 1.0);
    CHECK(d.north_t >= 0 && d.north_t < fl.wait_s + 2.0);   // no compass: ten straight fixes flying
    CHECK(d.laps == (int)((fl.fly_s - (-fl.start_deg * kDeg) / fl.omega()) / lap));
    CHECK(near(d.last_lap, lap, 0.15));
}

// The air unit restarts mid-session: its clock starts again from zero. What came on the old
// clock goes, and the second flight is tracked as the first was (before, every sample on the
// new clock was older than the last on the old one and was dropped: no attitude, no GPS).
static void clock_restart() {
    ar_synth::Flight fl;
    fl.fly_s = 40;
    SessionConfig sc;
    sc.pose = trackers();
    PoseConfig pc = trackers();
    pc.tilt_deg = fl.tilt;
    pc.thrust_tau_s = 0;   // the made-up flight sways without its path following: no lean to read north from
    sc.pose = pc;
    sc.lens = Lens::fisheye_hfov(1920, 1080, 150);
    Session s;
    s.configure(sc);
    Driver first{ s, fl, sc.lens };
    fl.run(first);
    Driver second{ s, fl, sc.lens };
    fl.run(second);
    std::printf("clock restart: second run %d gate checks, worst %.1f px, position worst %.2f m, %d laps\n",
                second.checked, second.worst_px, second.worst_m, second.laps);
    CHECK(second.checked > 1000 && second.worst_px < 25 && second.worst_m < 1.0);
    CHECK(second.laps == first.laps);
    GateNed g;
    const char* why = "";
    CHECK(drop_gate(s.pose(second.frame_times.back()), 0, 6, 0, &g, &why));
}

// Landing after laps: the flight's race summed up for a while, gone at the next arming;
// the lap in the air dropped (the next flight starts at gate 1).
static void race_summary() {
    ar_synth::Flight fl;
    SessionConfig sc;
    sc.pose = trackers();
    PoseConfig pc = trackers();
    pc.tilt_deg = fl.tilt;
    pc.thrust_tau_s = 0;   // the made-up flight sways without its path following: no lean to read north from
    sc.pose = pc;
    sc.lens = Lens::fisheye_hfov(1920, 1080, 150);
    Session s;
    s.configure(sc);
    s.set_armed(0, false);
    s.set_armed(0.01, true);
    Driver d{ s, fl, sc.lens };
    fl.run(d);
    const double end = d.frame_times.back();
    Scene sc2;
    s.frame(end, &sc2);
    CHECK((int)sc2.race.laps.size() == d.laps && d.laps >= 2 && !sc2.race.summary.show);
    s.set_armed(end + 0.1, false);
    sc2.clear();
    s.frame(end + 2, &sc2);
    const RaceText::Summary& m = sc2.race.summary;
    const double lap = 2 * kPi * fl.radius / fl.speed;
    std::printf("race summary: %d laps, best %.2f, average %.2f, last %.2f, total %.2f (true lap %.2f)\n",
                (int)m.laps.size(), m.best, m.avg, m.last, m.total, lap);
    CHECK(m.show && near(m.since, 1.9, 1e-6) && (int)m.laps.size() == d.laps);
    CHECK(near(m.best, lap, 0.2) && near(m.avg, lap, 0.2) && m.best <= m.avg && near(m.total, m.avg * m.laps.size(), 1e-9));
    CHECK(m.new_best && m.before == 0);   // (no course from the library: none kept)
    CHECK(!s.race().in_lap() && s.race().next_gate() == 0);
    sc2.clear();
    s.frame(end + 1 + Session::kSummaryS, &sc2);
    CHECK(!sc2.race.summary.show);
    // Armed again: gone at once, and this flight's laps start from none.
    s.set_armed(end + 3, true);
    sc2.clear();
    s.frame(end + 3.1, &sc2);
    CHECK(!sc2.race.summary.show && sc2.race.laps.empty());
}

// A recording plays back to the same poses and laps.
static void recording() {
    ar_synth::Flight fl;
    fl.fly_s = 30;
    PoseConfig pc = trackers();
    char path[] = "/tmp/ar_test_rec_XXXXXX";
    const int fd = mkstemp(path);
    FILE* f = fdopen(fd, "w");
    flight("recorded", fl, pc, 25, f);
    std::fclose(f);

    SessionConfig sc;
    sc.pose = trackers();
    pc.tilt_deg = fl.tilt;
    pc.thrust_tau_s = 0;   // the made-up flight sways without its path following: no lean to read north from
    sc.pose = pc;
    Session a, b;
    a.configure(sc);
    b.configure(sc);
    Driver da{ a, fl, sc.lens };
    fl.run(da);
    f = std::fopen(path, "r");
    char line[256];
    int n = 0, frames = 0, bad = 0;
    double ft = -1;
    while (std::fgets(line, sizeof(line), f)) {
        if (line[0] == '#') continue;
        n++;
        ft = -1;
        if (!b.play(line, &ft)) { bad++; continue; }
        if (ft >= 0) {
            b.frame(ft, nullptr);
            frames++;
        }
    }
    std::fclose(f);
    unlink(path);
    CHECK(bad == 0 && n > 5000 && frames == da.frames);
    const double t = da.frame_times.back();
    const Pose pa = a.pose(t), pb = b.pose(t);
    // Printed to 4 decimals: the same within a hair.
    CHECK(pb.att && pb.pos && norm(pa.p - pb.p) < 0.05);
    CHECK(near(std::fabs(pa.q.w * pb.q.w + pa.q.x * pb.q.x + pa.q.y * pb.q.y + pa.q.z * pb.q.z), 1, 1e-6));
    CHECK(a.race().laps() == b.race().laps() && b.gates().size() == 5);
}

// A fresh folder for a library of courses.
static std::string temp_dir() {
    char d[] = "/tmp/ar_test_lib_XXXXXX";
    return mkdtemp(d) ? std::string(d) : std::string();
}

static void remove_dir(const std::string& d) {
    std::string cmd = "rm -rf '" + d + "'";
    CHECK(std::system(cmd.c_str()) == 0);
}

static void session_commands() {
    const std::string dir = temp_dir();
    Session s;
    SessionConfig sc;
    sc.pose = trackers();
    sc.library_dir = dir;
    s.configure(sc);
    std::string reply;
    // Not recording, a drop starts a recording - if it can drop: no GPS, nothing changes.
    CHECK(!s.command(0, "drop", &reply) && reply == "not dropped: no GPS" && !s.recording());
    CHECK(s.command(0, "record", &reply) && s.recording());
    CHECK(!s.command(0, "drop", &reply) && reply == "not dropped: no GPS");
    // Hovering still, facing east, 10 m up, from t0 to t1.
    auto hover = [&](Session& ss, double t0, double t1, double lat) {
        for (double t = t0; t < t1; t += 0.05) {
            ss.gyro(t, Quat());
            ss.fc_attitude(t, 0, 0, 90);
            ss.gps(t, lat, -73.6, 2, 9, 0, 0);
            ss.height(t, 10, 0);
        }
    };
    // Not a fix to set the origin by: too few satellites.
    s.gps(0.1, 45.5, -73.6, 2, 4, 0, 0);
    CHECK(!s.has_origin());
    hover(s, 0.2, 2.2, 45.5);
    CHECK(s.has_origin());
    CHECK(s.command(2.15, "drop 15", &reply) && reply == "gate 1" && s.recording());
    CHECK(s.command(2.15, "finish", &reply) && reply == "COURSE 1: 1 gate" && !s.recording());
    CHECK(s.course_id() == "course-1" && s.course_name() == "COURSE 1");
    CHECK(s.gates().size() == 1 && near(s.gates()[0].c.y, 15, 0.1) && near(s.gates()[0].heading, 90, 0.5));
    std::vector<Gate> saved;
    CHECK(s.library().load("course-1", &saved) && saved.size() == 1 && near(saved[0].lat, 45.5, 1e-6) && saved[0].lon > -73.6);
    // A new session, the same place: selected, the course is placed once the origin is known.
    Session s2;
    s2.configure(sc);
    CHECK(s2.gates().empty() && s2.course_id().empty());
    CHECK(s2.command(0, "select course-1", &reply) && reply == "COURSE 1: 1 gate" && s2.gates().empty());
    s2.gps(0, 45.5001, -73.6, 2, 9, 0, 0);
    CHECK(s2.gates().size() == 1 && near(s2.gates()[0].c.x, -11.1, 0.1) && near(s2.gates()[0].c.y, 15, 0.1));
    CHECK(!s2.command(0, "select course-9", &reply) && reply == "no course course-9");
    CHECK(s.command(2.15, "ghost off", &reply) && reply == "ghost off");
    CHECK(s.command(2.15, "race", &reply));
    CHECK(!s.command(2.15, "jump", &reply));
    CHECK(s.command(2.15, "none", &reply) && s.gates().empty() && s.course_id().empty());
    // A scene with no gates: nothing (the race text only comes with gates).
    Scene sc2;
    s.frame(2.15, &sc2);
    CHECK(sc2.mesh.vertices() == 0 && sc2.plates.empty() && !sc2.race.show);
    CHECK(s.command(2.15, "record", &reply) && s.command(2.15, "drop 20", &reply) && s.command(2.15, "finish", &reply));
    CHECK(reply == "COURSE 2: 1 gate");
    hover(s, 2.2, 3.2, 45.5);
    sc2.clear();
    s.frame(3.15, &sc2);
    CHECK(sc2.mesh.vertices() > 1000 && sc2.race.show && !sc2.race.in_lap && sc2.race.gate == 1 && near(sc2.race.dist_m, 20, 0.5));
    CHECK(sc2.race.course == "COURSE 2" && sc2.race.lap == 0 && !sc2.race.has_delta);
    CHECK(sc2.plates.size() == 1 && sc2.plates[0].number == 1 && near(sc2.plates[0].x, sc.lens.w / 2.0, 2));
    // Recording, then cancelled: back to the course raced before.
    CHECK(s.command(3.15, "record", &reply) && s.gates().empty() && s.course_id().empty());
    CHECK(s.command(3.15, "drop", &reply) && s.command(3.15, "cancel", &reply) && reply == "recording cancelled");
    CHECK(!s.recording() && s.course_id() == "course-2" && s.gates().size() == 1);
    // A drop while racing it: a new recording, its first gate here.
    CHECK(s.command(3.15, "drop", &reply) && reply == "gate 1" && s.recording() && s.gates().size() == 1);
    CHECK(s.course_id().empty() && s.gates().size() == 1 && near(s.gates()[0].c.y, 0, 0.1));
    CHECK(s.command(3.15, "cancel", &reply) && s.course_id() == "course-2");
    CHECK(s.library().list().size() == 2);
    // Deleted: gone from the library, and put away if it was raced.
    CHECK(s.command(3.15, "delete course-2", &reply) && reply == "COURSE 2 deleted" && s.course_id().empty() && s.gates().empty());
    CHECK(s.library().list().size() == 1 && !s.command(3.15, "delete course-2", &reply));
    // With the gyro gone, the flight controller alone still draws.
    for (double t = 3.2; t < 4.2; t += 0.2) s.fc_attitude(t, 0, 0, 90);
    CHECK(s.pose(4.0).att && s.pose(4.0).north);
    remove_dir(dir);
}

// The library: courses by where they are, named in turn; the old single file brought in.
static void library() {
    const std::string dir = temp_dir();
    Library lib(dir);
    CHECK(lib.list().empty());
    // An old single course file, brought in as COURSE 1, once.
    const std::string old = dir + "/../ar_test_old_course.txt";
    std::vector<Gate> here(3);
    here[0] = { 45.5000, -73.6000, 5, 0, 5 };
    here[1] = { 45.5003, -73.6000, 5, 90, 5 };
    here[2] = { 45.5003, -73.5996, 5, 180, 5 };
    CHECK(save_course(old, here));
    CHECK(lib.import(old, 100) && !lib.import(old, 100));
    std::vector<Gate> far(1, Gate{ 46.0, -73.6, 5, 0, 5 });
    CHECK(lib.add(far, 200) == "course-2");
    const std::vector<CourseInfo> all = lib.list();
    CHECK(all.size() == 2 && all[0].name == "COURSE 1" && all[1].name == "COURSE 2" && all[0].recorded == 100);
    CHECK(all[0].gates == 3 && near(all[0].lat, 45.5002, 1e-4));
    // Round the gates and back: 33.4 m north, 31.2 m east, 45.7 m back.
    CHECK(near(all[0].length_m, 33.36 + 31.19 + 45.66, 0.5));
    // Near (45.5, -73.6): the first, its middle 24.5 m away; the second is 55 km off.
    std::vector<CourseInfo> near_here = lib.nearby(45.5, -73.6, 2000);
    CHECK(near_here.size() == 1 && near_here[0].id == "course-1" && near(near_here[0].dist_m, 24.5, 1));
    CHECK(lib.nearby(45.8, -73.6, 100000).size() == 2 && lib.nearby(45.8, -73.6, 100000)[0].id == "course-2");
    CHECK(near(distance_m(45.5, -73.6, 46.0, -73.6), 55597, 5));
    CHECK(lib.remove("course-1") && lib.list().size() == 1 && lib.add(here, 300) == "course-3");
    CHECK(!lib.load("../x", &here) && !lib.remove("a/b"));
    std::remove(old.c_str());
    remove_dir(dir);
}

// Recording a course by flying it: a gate at each press, then finished - the gates turned to
// face along the course, saved, raced.
static void course_recording() {
    // Headings along the loop: a 40 m square flown A B C D (north, east), each gate facing
    // from the one before it to the one after.
    std::vector<GateNed> sq(4);
    const Vec3 corner[4] = { { 0, 0, -5 }, { 0, 40, -5 }, { 40, 40, -5 }, { 40, 0, -5 } };
    for (int i = 0; i < 4; i++) { sq[i].c = corner[i]; sq[i].heading = 90; }
    smooth_headings(&sq);
    CHECK(near(sq[0].heading, 135, 1e-6) && near(sq[1].heading, 45, 1e-6));
    CHECK(near(sq[2].heading, 315, 1e-6) && near(sq[3].heading, 225, 1e-6));
    std::vector<GateNed> two(sq.begin(), sq.begin() + 2);
    smooth_headings(&two);
    CHECK(near(two[0].heading, 90, 1e-6) && near(two[1].heading, 90, 1e-6));   // first to second
    std::vector<GateNed> one(1, sq[0]);
    one[0].heading = 12;
    smooth_headings(&one);
    CHECK(one[0].heading == 12);

    const std::string dir = temp_dir();
    SessionConfig sc;
    sc.pose = trackers();
    sc.library_dir = dir;
    Session s;
    s.configure(sc);
    std::string reply;
    // Hovering at (north, east) metres from the origin, 5 m up, facing east, t0 to t1.
    const double lat0 = 45.5, lon0 = -73.6;
    auto hover = [&](double t0, double t1, double n, double e) {
        for (double t = t0; t < t1; t += 0.05) {
            s.gyro(t, Quat());
            s.fc_attitude(t, 0, 0, 90);
            s.gps(t, lat0 + n / 111194.93, lon0 + e / (111194.93 * std::cos(lat0 * kDeg)), 2, 10, 0, 0);
            s.height(t, 5, 0);
            s.frame(t, nullptr);
        }
    };
    hover(0, 2, 0, 0);
    CHECK(!s.command(2, "finish", &reply) && reply == "not recording");
    CHECK(s.command(2, "record", &reply) && reply == "recording: drop the gates");
    CHECK(s.command(2, "drop", &reply) && reply == "gate 1" && s.recording());
    Scene sc2;
    s.frame(2, &sc2);
    CHECK(sc2.race.recording && sc2.race.gates == 1 && sc2.race.flash == "gate 1");
    hover(2, 4, 0, 40);
    CHECK(s.command(4, "drop", &reply) && reply == "gate 2");
    hover(4, 6, 40, 40);
    CHECK(s.command(6, "drop", &reply) && reply == "gate 3");
    CHECK(s.command(6, "drop", &reply) && s.command(6, "undo", &reply) && reply == "gate 4 removed" && s.recording());
    hover(6, 8, 40, 0);
    CHECK(s.command(8, "drop", &reply) && reply == "gate 4");
    std::vector<Gate> saved;
    CHECK(s.library().list().empty());   // nothing kept until it is finished
    CHECK(s.command(8, "finish", &reply) && reply == "COURSE 1: 4 gates" && !s.recording());
    CHECK(s.gates().size() == 4 && near(s.gates()[0].heading, 135, 1) && near(s.gates()[2].heading, 315, 1));
    CHECK(near(s.gates()[1].c.y, 40, 0.5) && near(s.gates()[2].c.x, 40, 0.5) && near(s.gates()[0].c.z, -5, 0.3));
    CHECK(s.library().load("course-1", &saved) && saved.size() == 4 && near(saved[1].heading, 45, 1));
    // Its best lap, kept in its file: none yet, then set, read back, and the gates as they were.
    {
        CourseInfo ci;
        CHECK(s.library().find("course-1", &ci) && ci.best_s == 0 && ci.name == "COURSE 1");
        Library lib(dir);
        CHECK(lib.set_best("course-1", 13.69) && lib.find("course-1", &ci) && near(ci.best_s, 13.69, 1e-6) && ci.name == "COURSE 1");
        std::vector<Gate> again;
        CHECK(lib.load("course-1", &again) && again.size() == 4 && near(again[1].heading, 45, 1) && near(again[0].lat, saved[0].lat, 1e-8));
        CHECK(!lib.set_best("course-9", 10) && !lib.set_best("course-1", 0));
    }
    sc2.clear();
    s.frame(8.2, &sc2);
    CHECK(!sc2.race.recording && sc2.race.show && sc2.race.gate == 1);
    // A second course: the first stays as it is; selecting while recording is refused.
    CHECK(s.command(8, "record", &reply) && s.command(8, "drop", &reply) && reply == "gate 1" && s.gates().size() == 1);
    CHECK(!s.command(8, "select course-1", &reply) && reply == "recording: finish or cancel first");
    CHECK(s.command(8, "finish", &reply) && reply == "COURSE 2: 1 gate");
    CHECK(s.library().load("course-1", &saved) && saved.size() == 4 && s.library().list().size() == 2);
    CHECK(s.command(8, "select course-1", &reply) && s.gates().size() == 4 && near(s.gates()[2].c.x, 40, 0.5));
    // Nothing recorded: nothing kept, the course before back.
    CHECK(s.command(8, "record", &reply) && !s.command(8, "finish", &reply) && reply == "nothing recorded");
    CHECK(s.course_id() == "course-1" && s.library().list().size() == 2);
    remove_dir(dir);
}

// The lap being flown, and how it goes against the best: at each gate and at the line.
static void lap_delta() {
    std::vector<GateNed> g(3);
    for (int i = 0; i < 3; i++) { g[i].c = { 20.0 * i, 0, -10 }; g[i].heading = 0; g[i].size = 4; }
    Race r;
    r.set_gates(g);
    std::vector<RaceEvent> ev;
    double t = 0;
    auto fly = [&](Vec3 a, Vec3 b, double secs) {
        for (int i = 1; i <= (int)(secs * 20); i++) { t += 0.05; r.step(t, lerp(a, b, i / (secs * 20)), &ev); }
    };
    const Vec3 start{ -10, 0, -10 }, end{ 50, 0, -10 }, back{ 50, 30, -10 }, home{ -10, 30, -10 };
    // Lap 1: north at 10 m/s (6 s), round and back in 12 s.
    r.step(t, start, &ev);
    fly(start, end, 6);
    CHECK(r.lap_number() == 1);
    double d = 0;
    CHECK(!r.delta(&d));                      // no best yet
    fly(end, back, 3); fly(back, home, 6); fly(home, start, 3);
    // Lap 2: north at 20 m/s - gate 2 (20 m in) 1 s sooner, gate 3 2 s sooner.
    const Vec3 mid{ 10, 0, -10 }, after2{ 30, 0, -10 };
    fly(start, mid, 1.0);                     // through gate 1: lap 1 ends (17.5 s), lap 2 begins
    CHECK(r.lap_number() == 2 && r.has_best() && near(r.best(), 17.5, 0.06));
    CHECK(!r.delta(&d));                      // at the line: no best before the first lap
    fly(mid, after2, 1.0);                    // through gate 2: 1 s in, the best took 2 s
    CHECK(r.delta(&d) && near(d, -1.0, 0.06));
    fly(after2, end, 1.0);                    // through gate 3: 2 s in, the best took 4 s
    CHECK(r.delta(&d) && near(d, -2.0, 0.06));
    fly(end, back, 3); fly(back, home, 6); fly(home, start, 3);
    fly(start, mid, 1.0);                     // the line: 15 s against 17.5
    CHECK(r.lap_number() == 3 && r.delta(&d) && near(d, -2.5, 0.06) && near(r.best(), 15.0, 0.06));
    r.restart();
    CHECK(!r.delta(&d) && r.lap_number() == 0);
}

// Sitting still: the gate must stay put whatever the GPS, the barometer and a compass-less
// heading do; then flying, the position follows again at once.
static void stillness() {
    PoseFilter pf;
    PoseConfig pc = trackers();
    pc.tilt_deg = 0;
    pf.configure(pc);
    pf.set_armed(false);
    ar_synth::rnd_seed(7);
    auto noise = [](double a) { return a * (2.0 * ar_synth::rnd() / ar_synth::kRndMax - 1.0); };
    double wander_x = 0, wander_y = 0;
    double max_dev = 0, max_turn = 0;
    Vec3 first;
    bool have_first = false;
    // Picked up and turned 20 degrees at 30 s, put back at 31 s (the gyro alone says so).
    auto handled = [](double t) { return t >= 30 && t < 31; };
    Vec3 before{}, after{};
    for (int k = 0; k <= 6000; k++) {   // 60 s at 100 Hz
        const double t = k * 0.01;
        pf.gyro(t, handled(t) ? from_euler(0, 0, 20 * std::sin(kPi * (t - 30))) : Quat());
        if (k == 2990) before = pf.at(t).p;
        if (k == 3300) after = pf.at(t).p;
        if (k % 20 == 0 && !(t > 29.9 && t < 31.1)) pf.fc_attitude(   // its own turn not given
            t + 0.06, noise(0.3), noise(0.3), 90 + 0.2 * t);   // heading drifting
        if (k % 10 == 3) {
            wander_x = wander_x * 0.99 + noise(0.1);              // GPS wander (about 0.6 m round
            wander_y = wander_y * 0.99 + noise(0.1);              // its spot) and noise
            // Its speed at rest: mostly under 0.3 m/s, now and then 0.9 (as a receiver on the bench).
            const double sp = k % 170 == 3 || k % 170 == 13 ? 0.9 : std::fabs(noise(0.3));
            pf.fix(t + 0.15, { wander_x + noise(1.5), wander_y + noise(1.5), 0 }, sp, noise(180) + 180);
        }
        if (k % 10 == 6) pf.height(t + 0.06, -7.0 + noise(0.4), noise(0.2));   // drifted, disarmed
        if (t >= 5 && k % 10 == 0 && !(t >= 29.9 && t < 33)) {
            const Pose p = pf.at(t);
            CHECK(p.pos && p.att && p.still);
            if (!have_first) { first = p.p; have_first = true; }
            max_dev = std::max(max_dev, norm(p.p - first));
            CHECK(std::fabs(p.p.z) < 0.05);   // disarmed, on the ground (glided there)
            const Vec3 f = p.forward();
            // (until handled: moving, it takes the flight controller's heading, drifted 6 degrees by then)
            if (t < 29.9) max_turn = std::max(max_turn, std::fabs(angle_diff(std::atan2(f.y, f.x) / kDeg, 90)));
        }
    }
    std::printf("still: held within %.2f m over 55 s, camera turned at most %.2f deg (FC heading drifted 6); "
                "handled and put back: %.2f m from before\n", max_dev, max_turn, norm(after - before));
    CHECK(max_dev < 0.6 && max_turn < 1.0);
    CHECK(norm(after - before) < 0.01);
    // Armed (Betaflight zeroes the height there), then flying east at 10 m/s from t = 60.
    pf.set_armed(true);
    const Vec3 hold = pf.at(60).p;
    double worst = 0;
    for (int k = 6001; k <= 6400; k++) {
        const double t = k * 0.01, ft = std::max(0.0, t - 60.5);
        pf.gyro(t, Quat());
        if (k % 20 == 0) pf.fc_attitude(t + 0.06, 0, 0, 90);
        if (k % 10 == 3) pf.fix(t + 0.15, { hold.x + noise(1.0), hold.y + 10 * ft + noise(1.0), 0 }, t > 60.5 ? 10 : 0, 90);
        if (k % 10 == 6) pf.height(t + 0.06, 3 + noise(0.2), 0);
        if (t >= 61.5) {
            const Pose p = pf.at(t);
            CHECK(!p.still);
            worst = std::max(worst, std::hypot(p.p.x - hold.x, p.p.y - (hold.y + 10 * ft)));
            CHECK(std::fabs(-p.p.z - 3) < 0.5);
        }
    }
    std::printf("moving: within %.2f m of the truth, 1 s after it set off\n", worst);
    CHECK(worst < 1.5);

    // Carried 40 m without a turn: the hold lets go at the first fix that far.
    PoseFilter pf2;
    pf2.configure(pc);
    for (int k = 0; k <= 500; k++) {
        const double t = k * 0.01;
        pf2.gyro(t, Quat());
        if (k % 20 == 0) pf2.fc_attitude(t, 0, 0, 90);
        if (k % 10 == 3) pf2.fix(t + 0.15, { t < 3 ? 0.0 : 40.0, 0, 0 }, 0, 0);
        if (k % 10 == 6) pf2.height(t, 2, 0);
    }
    CHECK(near(pf2.at(5).p.x, 40, 0.5));
}

// The fixes as the 12-06 flights gave them: taken every 0.1 s, each asked for 0.15 s later
// or - just missed - 0.25 s later, after a repeat of the one before, the next one then
// skipped. Flying a 1 g turn at 10 m/s, the place drawn stays on the true one, and moves
// smoothly picture to picture.
static void fix_times() {
    PoseFilter pf;
    PoseConfig pc = trackers();
    pc.tilt_deg = 0;
    pf.configure(pc);
    const double R = 10.0, w = 1.0;   // 10 m/s round a 10 m circle
    auto truth = [&](double t) { return Vec3{ R * std::cos(w * t), R * std::sin(w * t), 0 }; };
    auto fix_of = [&](int n, double stamp) {   // the fix taken at n * 0.1, stamped at `stamp`
        const double tf = n * 0.1;
        double c = std::fmod((w * tf + kPi / 2) / kDeg, 360.0);
        pf.fix(stamp, truth(tf), R * w, c < 0 ? c + 360 : c);
    };
    double worst = 0, jerk = 0;
    Vec3 p1{}, p2{};
    for (int k = 0; k <= 3000; k++) {   // 30 s at 100 Hz
        const double t = k * 0.01;
        pf.gyro(t, axis_angle(0, 1, 0, -w * t));
        if (k % 20 == 0) pf.fc_attitude(t + 0.03, 0, 0, std::fmod((w * t) / kDeg + 90, 360.0));
        if (k % 10 == 5) {
            // Asked every 0.1 s, 0.15 s after a fix is taken; in every 0.7 s one answer is
            // the fix before again, and the next is the one after the one missed, on time.
            const int n = k / 10 - 1, ph = (k / 10) % 7;
            if (ph == 3) fix_of(n - 1, t);        // a repeat
            else fix_of(n, t);                    // (after it: a step of two)
        }
        if (k % 17 == 0) pf.height(t + 0.03, 5, 0);
        if (t < 3) continue;
        const Pose p = pf.at(t);
        CHECK(p.pos);
        worst = std::max(worst, norm(Vec3{ p.p.x, p.p.y, 0 } - truth(t)));
        if (t > 3.05) jerk = std::max(jerk, norm((p.p - p1) - (p1 - p2)) / 1e-4);
        p2 = p1;
        p1 = p.p;
    }
    std::printf("fix times: within %.2f m of the truth in a 1 g turn at 10 m/s, drawn acceleration at most %.0f m/s2\n", worst, jerk);
    CHECK(worst < 0.25 && jerk < 40);
}

// A flight controller whose heading is 180 degrees off at take-off (the 19:06 flight on
// 12-06) and has a compass: the course flown turns north round within a few seconds of
// flying straight, and the flight controller's heading does not turn it back.
static void wrong_heading() {
    PoseFilter pf;
    PoseConfig pc = trackers();
    pc.tilt_deg = 0;
    pf.configure(pc);
    pf.set_compass(true);
    double err_at_3 = 0, err_end = 0;
    for (int k = 0; k <= 1000; k++) {   // flying north at 10 m/s, the FC says south
        const double t = k * 0.01;
        pf.gyro(t, Quat());
        if (k % 20 == 0) pf.fc_attitude(t + 0.03, 0, 0, 180);
        if (k % 10 == 5) pf.fix(t + 0.15, { 10 * t, 0, 0 }, 10, 0);
        if (k % 17 == 0) pf.height(t + 0.03, 5, 0);
        const Pose p = pf.at(t);
        if (!p.att) continue;
        const Vec3 f = p.forward();
        const double e = std::fabs(angle_diff(std::atan2(f.y, f.x) / kDeg, 0));
        if (k == 300) err_at_3 = e;
        if (k == 1000) err_end = e;
    }
    std::printf("wrong heading: %.1f degrees off after 3 s of flight, %.1f after 10\n", err_at_3, err_end);
    CHECK(err_at_3 < 5 && err_end < 5);
}

// A slalom north at 10 m/s, the flight controller's heading 15 degrees off all along (as
// one pulled to the course in turns is): the lean against the velocity's change turns north
// right, and the flight controller's heading does not turn it back.
static void thrust_heading() {
    PoseFilter pf;
    PoseConfig pc = trackers();
    pc.tilt_deg = 0;
    pf.configure(pc);
    pf.set_compass(true);
    const double A = 4.0, w = 2 * kPi * 0.7;   // m/s2 sideways, 0.7 Hz
    double err = 0;
    for (int k = 0; k <= 6000; k++) {   // 60 s at 100 Hz
        const double t = k * 0.01;
        const double roll = std::atan2(A * std::sin(w * t), 9.81) / kDeg;   // leaning east: right side down
        pf.gyro(t, motion::qmul(from_euler(roll, 0, 0), camera_mount(0)));
        if (k % 20 == 0) pf.fc_attitude(t + 0.03, roll, 0, 15);
        if (k % 10 == 5) {
            const double tf = t - 0.15;   // taken 0.15 s before it is stamped
            const double ve = -A / w * std::cos(w * tf), e = -A / (w * w) * std::sin(w * tf);
            double c = std::atan2(ve, 10.0) / kDeg;
            pf.fix(t, { 10 * tf, e, 0 }, std::hypot(10.0, ve), c < 0 ? c + 360 : c);
        }
        if (k % 17 == 0) pf.height(t + 0.03, 5, 0);
        if (k == 6000) {
            const Vec3 f = rotate(motion::qmul(pf.at(t).q, motion::qconj(camera_mount(0))), { 1, 0, 0 });
            err = angle_diff(std::atan2(f.y, f.x) / kDeg, 0);
        }
    }
    std::printf("thrust heading: %.1f degrees off after a minute of slalom (the flight controller's: 15)\n", err);
    CHECK(std::fabs(err) < 4);
}

// The Kalman filter on a flight that obeys the model it is built on: thrust along the body's
// up, gravity, drag against a wind - a left-hand circuit, banking and pitching, the thrust
// varying; the flight controller's heading 12 degrees off all along. With the model alone,
// and with the accelerometer (its readings offset): where it is drawn against where it is,
// and north.
static void kalman(bool accel) {
    PoseFilter pf;
    PoseConfig pc = trackers();
    pc.tilt_deg = 0;
    pc.ekf = true;
    pc.ekf_accel = accel;
    pf.configure(pc);
    pf.set_compass(true);
    pf.set_armed(true);
    const double g = 9.80665, k = 0.40, dt = 0.005;
    const Vec3 wind{ 2.0, -1.5, 0 };
    const Quat c0 = motion::qnorm(Quat{ 0.7, 0.2, -0.4, 0.5 });   // the gyro's arbitrary start
    const double bias[3] = { 0.25, -0.15, 0.2 };                  // the accelerometer's offset, camera axes
    Vec3 p{ 0, 0, -5 }, v{}, u{};
    struct Fix { double t; Vec3 p, v; };
    std::vector<Fix> sent;
    double worst = 0, sum2 = 0, north = 0;
    int n = 0;
    for (int i = 0; i <= 14000; i++) {   // 70 s
        const double t = i * dt, ft = t - 4;   // at rest 4 s, then flying
        const bool fly = ft > 0;
        const double ramp = fly ? std::min(1.0, ft / 2) : 0;
        const double hd = fly ? -23.0 * ft : 0;
        const double roll = ramp * (-24 + 9 * std::sin(0.9 * ft)), pitch = ramp * (-16 + 7 * std::sin(0.5 * ft));
        const Quat wb = from_euler(roll, pitch, hd), wc = motion::qmul(wb, camera_mount(0));
        const Vec3 up = rotate(wb, { 0, 0, -1 });
        const double f = fly ? g / -up.z + 2.5 * ramp * std::sin(0.7 * ft) : g;
        const Vec3 a = fly ? up * f + Vec3{ 0, 0, g } - (v - wind) * k : Vec3{};
        const Vec3 sf = fly ? a - Vec3{ 0, 0, g } : Vec3{ 0, 0, -g };   // what an accelerometer feels, world
        const Quat qg = motion::qmul(motion::qconj(c0), wc);
        if (i % 3 == 0) {
            pf.gyro(t, qg);
            pf.accel(t, u);
        }
        if (i % 40 == 0)
            pf.fc_attitude(t + 0.03, roll, pitch, std::fmod(hd + 12 + 36000, 360.0));
        if (i % 20 == 7) {   // a fix every 0.1 s, stamped 0.15 s later
            double c = std::atan2(v.y, v.x) / kDeg;
            pf.fix(t + 0.15, { p.x, p.y, 0 }, std::hypot(v.x, v.y), c < 0 ? c + 360 : c);
        }
        if (i % 33 == 3) pf.height(t + 0.03, -p.z, -v.z);
        if (i % 3 == 0 && ft > 30) {
            const Pose q = pf.at(t);
            CHECK(q.pos && q.att);
            const double e = norm(q.p - p);
            worst = std::max(worst, e);
            sum2 += e * e;
            n++;
            const Vec3 fw = rotate(motion::qmul(q.q, motion::qconj(camera_mount(0))), { 1, 0, 0 });
            north = std::max(north, std::fabs(angle_diff(std::atan2(fw.y, fw.x) / kDeg, hd)));
        }
        // on to the next step: the accelerometer summed in the gyro's start frame, with its offset
        const Vec3 b = rotate(qg, { bias[0], bias[1], bias[2] });
        u = u + (rotate(motion::qconj(c0), sf) + b) * dt;
        p = p + v * dt + a * (0.5 * dt * dt);
        v = v + a * dt;
    }
    std::printf("kalman (%s): drawn within %.2f m of the truth (rms %.2f) and north within %.1f degrees, 30 to 70 s; "
                "the flight controller's heading 12 off\n", accel ? "accelerometer" : "model", worst, std::sqrt(sum2 / n), north);
    CHECK(worst < 0.5 && north < 4.0);
}

// The eye's two halves. A textured picture moved by a known amount is followed to a tenth
// of a pixel; and points of a still world seen from a camera that turned and moved give
// back the way it moved, with the turn the gyro gave a degree wrong.
static void picture_flow() {
    const int w = 240, h = 136;
    ar_synth::rnd_seed(3);
    // smooth random texture: blurred noise
    std::vector<float> tex((size_t)(w + 40) * (h + 40));
    for (float& v : tex) v = (float)(ar_synth::rnd() % 256);
    for (int pass = 0; pass < 3; pass++) {
        std::vector<float> t2 = tex;
        for (int y = 1; y < h + 39; y++)
            for (int x = 1; x < w + 39; x++) {
                float s = 0;
                for (int j = -1; j <= 1; j++)
                    for (int i = -1; i <= 1; i++) s += tex[(size_t)(y + j) * (w + 40) + x + i];
                t2[(size_t)y * (w + 40) + x] = s / 9;
            }
        tex.swap(t2);
    }
    auto shot = [&](float ox, float oy, std::vector<uint8_t>* out) {
        out->resize((size_t)w * h);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const float fx = x + 20 + ox, fy = y + 20 + oy;
                const int x0 = (int)fx, y0 = (int)fy;
                const float ax = fx - x0, ay = fy - y0;
                const float* p = &tex[(size_t)y0 * (w + 40) + x0];
                const float v = (p[0] * (1 - ax) + p[1] * ax) * (1 - ay) + (p[w + 40] * (1 - ax) + p[w + 41] * ax) * ay;
                (*out)[(size_t)y * w + x] = (uint8_t)std::lround(std::min(255.0f, std::max(0.0f, (v - 96) * 4)));
            }
    };
    std::vector<uint8_t> a, b;
    shot(0, 0, &a);
    shot(-3.4f, 2.2f, &b);   // the scene moves right 3.4 and up 2.2 in the picture
    FlowTracker tr;
    FlowConfig fc;
    fc.levels = 3;
    tr.configure(fc);
    std::vector<TrackedPoint> pairs;
    tr.step(a.data(), nullptr, w, h, &pairs);
    CHECK(tr.step(b.data(), nullptr, w, h, &pairs));
    double worst = 0;
    for (const TrackedPoint& p : pairs) worst = std::max(worst, (double)std::hypot(p.x1 - p.x0 - 3.4f, p.y1 - p.y0 + 2.2f));
    std::printf("picture flow: %zu points followed, the worst %.2f px off\n", pairs.size(), worst);
    CHECK(pairs.size() >= 30 && worst < 0.15);

    // The direction of travel: 150 points 10 to 80 m away, the camera moved 0.3 m and turned 3 degrees.
    const Lens lens = Lens::fisheye_hfov(480, 270, 134);
    const Quat turn = motion::qnorm(Quat{ std::cos(0.026), 0.3 * std::sin(0.026), 0.9 * std::sin(0.026), 0.3 * std::sin(0.026) });   // first-from-second
    const Vec3 move = Vec3{ 0.25, -0.05, 0.95 } * (0.3 / std::sqrt(0.25 * 0.25 + 0.05 * 0.05 + 0.95 * 0.95));
    std::vector<TrackedPoint> pts;
    for (int i = 0; i < 150; i++) {
        const double u0 = 20 + ar_synth::rnd() % 440, v0 = 20 + ar_synth::rnd() % 230, d = 10 + ar_synth::rnd() % 70;
        // the point, in the first camera: along its pixel's ray
        const double dx = u0 - lens.cx, dy = v0 - lens.cy, r = std::hypot(dx, dy), th = r / lens.f;
        const Vec3 p1 = Vec3{ dx / r * std::sin(th), dy / r * std::sin(th), std::cos(th) } * d;
        const Vec3 p2 = rotate(motion::qconj(turn), p1 - move);   // in the second
        double u1, v1;
        if (!lens.project(p2, &u1, &v1)) continue;
        pts.push_back({ (float)u0, (float)v0, (float)(u1 + 0.1 * (ar_synth::rnd() % 200 - 100) / 100.0), (float)(v1 + 0.1 * (ar_synth::rnd() % 200 - 100) / 100.0) });
    }
    const double w1[3] = { 0.01, -0.012, 0.008 };   // the gyro's turn, off by about a degree
    TravelFit fit;
    CHECK(fit_travel(lens, pts, motion::qnorm(motion::qmul(motion::qexp(w1), turn)), &fit));
    const Vec3 dir = move * (1.0 / norm(move));
    const double off = std::acos(std::min(1.0, dot(fit.dir, dir))) / kDeg;
    std::printf("travel fit: the direction %.2f degrees off, %d of %zu points agreeing\n", off, fit.used, pts.size());
    CHECK(off < 2.0 && fit.used > 100);
}

// North from the picture in the pose: flying a circle with north 25 degrees off and the
// flight controller's heading as wrong, the readings of the direction of travel (each a few
// degrees out) bring north back and keep it.
static void picture_north() {
    PoseFilter pf;
    PoseConfig pc = trackers();
    pc.tilt_deg = 0;
    pc.thrust_tau_s = 0;   // (the circle is flown flat: no lean to read)
    pf.configure(pc);
    pf.set_compass(true);
    ar_synth::rnd_seed(5);
    auto noise = [](double a) { return a * (2.0 * ar_synth::rnd() / ar_synth::kRndMax - 1.0); };
    const double R = 30, w = 0.3;   // 9 m/s
    double err = 0;
    for (int k = 0; k <= 4000; k++) {   // 40 s
        const double t = k * 0.01, hd = w * t / kDeg + 90;   // the nose along the way it goes
        const Quat wc = motion::qmul(from_euler(0, 0, hd), camera_mount(0));
        pf.gyro(t, wc);
        if (k % 20 == 0) pf.fc_attitude(t + 0.03, 0, 0, std::fmod(hd + 25 + 720, 360.0));
        if (k % 10 == 5) {
            const double tf = t - 0.15;
            double c = std::fmod(w * tf / kDeg + 90, 360.0);
            pf.fix(t, { R * std::cos(w * tf), R * std::sin(w * tf), 0 }, R * w, c);
        }
        if (k % 17 == 0) pf.height(t + 0.03, 5, 0);
        if (k % 7 == 3 && k > 200) {
            // the direction of travel, camera axes: straight ahead, a few degrees out
            const double a = noise(6) * kDeg;
            pf.travel(t - 0.07, t - 0.003, { std::sin(a), 0, std::cos(a) }, 100, 1.5);
        }
        if (k == 4000) {
            const Vec3 f = pf.at(t).forward();
            err = angle_diff(std::atan2(f.y, f.x) / kDeg, hd);
        }
    }
    std::printf("picture north: %.1f degrees off after 40 s (started 25 off)\n", err);
    CHECK(std::fabs(err) < 2.0);
}

// Pictures stamped in the past (the radio's clock re-found): held, unless it lasts.
static void picture_clock() {
    PictureClock c;
    double u = 0;
    CHECK(c.take(100.0, 0.0, &u) && u == 100.0);
    CHECK(c.take(100.1, 0.1, &u) && u == 100.1);
    CHECK(!c.take(83.8, 0.12, &u) && u == 100.1);          // 16.3 s in the past: the newest held
    CHECK(c.take(100.2, 0.2, &u) && u == 100.2);           // good ones between
    CHECK(c.take(100.0, 0.25, &u) && u == 100.0);          // a little behind: jitter, taken
    for (double w = 0.3; w < 2.3; w += 0.1) CHECK(!c.take(83.9 + w, w, &u) && u == 100.2);
    CHECK(c.take(86.3, 2.4, &u) && u == 86.3);             // in the past for 2 s: started over
    CHECK(c.take(86.4, 2.5, &u) && u == 86.4);
}

// The HUD frames go up with later pictures: by the median of what they met.
static void hud_lead() {
    HudLead h;
    CHECK(h.lead() == 0);
    double t = 10.0;
    for (uint64_t g = 1; g <= 40; g++) {
        h.drawn(g, t);
        h.lit(g, t + (g % 3 == 0 ? 0.020 : 0.010));   // a third 20 ms on, the rest 10
        h.lit(g, t + (g % 3 == 0 ? 0.020 : 0.010));   // seen twice: once
        t += 0.0167;
    }
    CHECK(std::fabs(h.lead() - 0.010) < 1e-9);
    for (uint64_t g = 41; g <= 140; g++) { h.drawn(g, t); h.lit(g, t + 0.020); t += 0.0167; }
    CHECK(std::fabs(h.lead() - 0.020) < 1e-9);
    h.drawn(141, t);
    h.lit(141, t + 3.0);              // not the next picture: not taken
    h.lit(999, t);                    // a frame not drawn here
    CHECK(std::fabs(h.lead() - 0.020) < 1e-9);
}

int main() {
    hud_lead();
    picture_clock();
    geometry();
    lens();
    course_file();
    dropping();
    racing();
    session_commands();
    library();
    lap_delta();
    stillness();
    fix_times();
    wrong_heading();
    thrust_heading();
    kalman(false);
    kalman(true);
    picture_flow();
    picture_north();
    course_recording();
    PoseConfig pc = trackers();
    flight("flight", ar_synth::Flight(), pc, 25);
    // No compass, the flight controller's heading 40 degrees off: north from the GPS course
    // instead. Lined up on the first straight fixes flying (within the nose's sway), settled
    // over the next seconds (up to ~3.5 degrees then, 45 px), then held: the gates are where
    // they are, 10 px on average. A compass does better (the flight above): 25.
    ar_synth::Flight off;
    off.fc_heading_error = 40;
    pc.heading_from_course = true;
    flight("course heading", off, pc, 50);
    recording();
    clock_restart();
    race_summary();
    std::printf(fails ? "%d failed\n" : "all passed\n", fails);
    return fails != 0;
}
