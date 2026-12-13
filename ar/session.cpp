#include <algorithm>
#include "ar/session.hpp"

#include <cctype>
#include <cmath>
#include <string>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace ar {

namespace {
constexpr int kMinSats = 6;
constexpr double kFlashS = 3.0;
constexpr double kNoticeS = 2.0;   // a command's reply, in the picture
}  // namespace

void Session::configure(const SessionConfig& c) {
    cfg_ = c;
    pf_.configure(c.pose);
    library_ = Library(c.library_dir);
}

void Session::record(FILE* f) {
    rec_ = f;
    if (!rec_) return;
    std::fprintf(rec_, "# kar 1\n");
    if (!gates_.empty()) set_gates(gates_, 0);
}

void Session::set_look(const Palette& pal, bool day, bool line, bool ghost) {
    scene_.pal = pal;
    scene_.day = day;
    scene_.line = line;
    ghost_on_ = ghost;
}

void Session::set_tilt(double deg) {
    if (std::fabs(deg - cfg_.pose.tilt_deg) < 0.5) return;
    cfg_.pose.tilt_deg = deg;
    pf_.configure(cfg_.pose);
}

void Session::set_gates(const std::vector<GateNed>& g, double t) {
    gates_ = g;
    race_.set_gates(gates_);
    scene_.pass_t.assign(gates_.size(), -1e9);
    scene_.pass_p.assign(gates_.size(), Vec3{});
    if (rec_ && !playing_) {
        std::fprintf(rec_, "KC %.4f\n", t);
        for (const GateNed& x : gates_)
            std::fprintf(rec_, "K %.2f %.2f %.2f %.1f %.1f\n", x.c.x, x.c.y, -x.c.z, x.heading, x.size);
    }
}

void Session::put_away(double t) {
    pending_.clear();
    course_best_ = 0;
    course_id_.clear();
    course_name_.clear();
    set_gates({}, t);
}

bool Session::select(const std::string& id, double t, std::string* reply) {
    std::vector<Gate> g;
    CourseInfo info;
    if (!library_.load(id, &g) || !library_.find(id, &info)) { *reply = "no course " + id; return false; }
    put_away(t);
    course_id_ = id;
    course_name_ = info.name;
    course_best_ = info.best_s;
    // Placed now if the first fix is in, else when it comes (gps()).
    if (geo_.has_origin()) {
        std::vector<GateNed> n;
        for (const Gate& x : g) n.push_back(to_ned(geo_, x));
        set_gates(n, t);
    } else {
        pending_ = g;
    }
    *reply = info.name + ": " + std::to_string(info.gates) + (info.gates == 1 ? " gate" : " gates");
    return true;
}

void Session::clock(double t) {
    // Streams arrive out of order by their delays (GPS 0.15 s): a whole second back is not that.
    if (last_t_ >= 0 && t < last_t_ - 1.0) {
        pf_.reset();
        race_.restart();
        scene_.pass_t.assign(gates_.size(), -1e9);
    scene_.pass_p.assign(gates_.size(), Vec3{});
        flash_until_ = notice_until_ = -1;
        landed_t_ = -1;
        last_t_ = t;
        return;
    }
    last_t_ = std::max(last_t_, t);
}

void Session::gyro(double t, const Quat& q) {
    clock(t);
    pf_.gyro(t, q);
    if (rec_ && !playing_) std::fprintf(rec_, "G %.4f %.6f %.6f %.6f %.6f\n", t, q.w, q.x, q.y, q.z);
}

void Session::accel(double t, const Vec3& u, double samples, double sum_g2) {
    clock(t);
    pf_.accel(t, u);
    if (rec_ && !playing_) std::fprintf(rec_, "U %.4f %.4f %.4f %.4f %.0f %.4f\n", t, u.x, u.y, u.z, samples, sum_g2);
}

void Session::travel(double t1, double t2, const Vec3& dir, int used, double parallax90_deg) {
    clock(t2);
    pf_.travel(t1, t2, dir, used, parallax90_deg);
    if (rec_ && !playing_)
        std::fprintf(rec_, "D %.4f %.4f %.5f %.5f %.5f %d %.3f\n", t1, t2, dir.x, dir.y, dir.z, used, parallax90_deg);
}

void Session::gyro_reset(double t) {
    clock(t);
    pf_.gyro_reset();
    if (rec_ && !playing_) std::fprintf(rec_, "Z %.4f\n", t);
}

void Session::fc_attitude(double t, double roll, double pitch, double heading) {
    clock(t);
    pf_.fc_attitude(t, roll, pitch, heading);
    if (rec_ && !playing_) std::fprintf(rec_, "A %.4f %.1f %.1f %.1f\n", t, roll, pitch, heading);
}

void Session::gps(double t, double lat, double lon, int fix, int sats, double speed, double course) {
    clock(t);
    if (!geo_.has_origin()) {
        if (fix < 2 || sats < kMinSats) return;
        geo_.set_origin(lat, lon);
        if (!pending_.empty()) {
            std::vector<GateNed> g;
            for (const Gate& x : pending_) g.push_back(to_ned(geo_, x));
            pending_.clear();
            set_gates(g, t);
        }
    }
    gps_ned(t, geo_.to_ned(lat, lon, 0), fix, sats, speed, course);
}

void Session::gps_alt(double t, double alt_m) {
    clock(t);
    if (!geo_.has_origin()) return;
    if (!alt0_ok_) { alt0_ = alt_m; alt0_ok_ = true; }
    if (rec_ && !playing_) std::fprintf(rec_, "Q %.4f %.1f\n", t, alt_m - alt0_);
}

void Session::fc_imu(double t, const int16_t acc[3], const int16_t gyro[3]) {
    if (rec_ && !playing_)
        std::fprintf(rec_, "B %.4f %d %d %d %d %d %d\n", t, acc[0], acc[1], acc[2], gyro[0], gyro[1], gyro[2]);
}

void Session::imu_raw(double t, const float w[3], const float a[3]) {
    if (rec_ && !playing_)
        std::fprintf(rec_, "I %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n", t, w[0], w[1], w[2], a[0], a[1], a[2]);
}

void Session::fc_answer(double t, int cmd, const uint8_t* p, int n) {
    if (cmd == 102 && n >= 6) {   // MSP_RAW_IMU: the accelerometer, 2048 a g
        int16_t a[3];
        for (int i = 0; i < 3; i++) a[i] = (int16_t)(p[2 * i] | p[2 * i + 1] << 8);
        pf_.fc_accel(t, Vec3{ a[0] / 2048.0, a[1] / 2048.0, a[2] / 2048.0 });
    }
    if (!rec_ || playing_) return;
    char hex[2 * 64 + 1];
    int k = 0;
    for (int i = 0; i < n && i < 64; i++) k += std::snprintf(hex + k, sizeof(hex) - k, "%02x", p[i]);
    hex[k] = 0;
    std::fprintf(rec_, "S %.4f %d %s\n", t, cmd, n ? hex : "-");
}

void Session::set_armed(double t, bool armed) {
    clock(t);
    if ((armed ? 1 : 0) == armed_) return;
    const bool was = armed_ == 1;
    armed_ = armed ? 1 : 0;
    pf_.set_armed(armed);
    if (armed) {
        // A flight begins: its laps from here, against the best so far.
        flight_laps_.clear();
        flight_best_before_ = race_.has_best() ? race_.best() : 0;
        if (course_best_ > 0 && (flight_best_before_ <= 0 || course_best_ < flight_best_before_)) flight_best_before_ = course_best_;
        landed_t_ = -1;
    } else if (was) {
        // Landed: the lap in the air is not finished (the next flight starts at gate 1),
        // and the flight's race is summed up.
        race_.restart();
        if (!flight_laps_.empty()) {
            RaceText::Summary& m = summary_;
            m = RaceText::Summary();
            m.course = course_name_;
            m.laps = flight_laps_;
            m.best = *std::min_element(flight_laps_.begin(), flight_laps_.end());
            for (double l : flight_laps_) m.total += l;
            m.avg = m.total / flight_laps_.size();
            m.last = flight_laps_.back();
            m.before = flight_best_before_;
            m.new_best = flight_best_before_ <= 0 || m.best < flight_best_before_;
            landed_t_ = t;
        }
    }
    if (rec_ && !playing_) std::fprintf(rec_, "R %.4f %d\n", t, armed_);
}

void Session::set_compass(double t, bool compass) {
    clock(t);
    if ((compass ? 1 : 0) == compass_flag_) return;
    compass_flag_ = compass ? 1 : 0;
    pf_.set_compass(compass);
    if (rec_ && !playing_) std::fprintf(rec_, "M %.4f %d\n", t, compass_flag_);
}

void Session::gps_ned(double t, const Vec3& ne, int fix, int sats, double speed, double course) {
    clock(t);
    if (rec_ && !playing_)
        std::fprintf(rec_, "P %.4f %.2f %.2f %d %d %.2f %.1f\n", t, ne.x, ne.y, fix, sats, speed, course);
    if (fix < 2) return;
    pf_.fix(t, ne, speed, course);
}

void Session::height(double t, double alt_m, double vario) {
    clock(t);
    pf_.height(t, alt_m, vario);
    if (rec_ && !playing_) std::fprintf(rec_, "H %.4f %.2f %.2f\n", t, alt_m, vario);
}

bool Session::command(double t, const std::string& cmd, std::string* reply) {
    clock(t);
    if (rec_ && !playing_) std::fprintf(rec_, "C %.4f %s\n", t, cmd.c_str());
    const bool ok = run(t, cmd, reply);
    // Said in the picture for a moment, as it is said to the menu.
    notice_ = *reply;
    notice_until_ = t + kNoticeS;
    return ok;
}

bool Session::run(double t, const std::string& cmd, std::string* reply) {
    char word[16] = { 0 }, rest[64] = { 0 };
    const int n = std::sscanf(cmd.c_str(), "%15s %63s", word, rest);
    if (n < 1) { *reply = "?"; return false; }
    const std::string w = word, arg = n >= 2 ? rest : "";
    const bool on = cmd.find("off") == std::string::npos;
    // Played back, the gates come from the recorded course lines instead of these, and
    // the library is not touched.
    if (w == "select") {
        if (playing_) { recording_ = false; course_id_ = arg; *reply = "played"; return true; }
        if (recording_) { *reply = "recording: finish or cancel first"; return false; }
        return select(arg, t, reply);
    }
    if (w == "none") {
        recording_ = false;
        if (!playing_) put_away(t);
        *reply = "no course";
        return true;
    }
    if (w == "delete") {
        if (playing_) { *reply = "played"; return true; }
        CourseInfo info;
        if (!library_.find(arg, &info) || !library_.remove(arg)) { *reply = "no course " + arg; return false; }
        if (course_id_ == arg) put_away(t);
        *reply = info.name + " deleted";
        return true;
    }
    if (w == "record") {
        if (recording_) { *reply = "recording"; return true; }
        before_id_ = course_id_;
        recording_ = true;
        if (!playing_) put_away(t);
        *reply = "recording: drop the gates";
        return true;
    }
    if (w == "drop") {
        // Not recording: this drop starts a new course (the one raced is put away), if it
        // can be dropped at all - a refused drop leaves things as they were.
        const bool start = !recording_;
        if (playing_) {   // the recording's own course lines say what was dropped
            if (start) run(t, "record", reply);
            *reply = "played";
            return true;
        }
        GateNed g;
        const char* why = "";
        if (!drop_gate(pf_.at(t), arg.empty() ? 0 : std::atof(arg.c_str()), cfg_.gate_size_m, start ? 0 : (int)gates_.size(), &g, &why)) {
            *reply = std::string("not dropped: ") + why;
            return false;
        }
        if (start) run(t, "record", reply);
        std::vector<GateNed> all = gates_;
        all.push_back(g);
        set_gates(all, t);
        *reply = "gate " + std::to_string(all.size());
        return true;
    }
    if (w == "undo") {
        if (!recording_) { *reply = "not recording"; return false; }
        if (gates_.empty()) { *reply = "no gate to remove"; return false; }
        if (playing_) { *reply = "played"; return true; }
        std::vector<GateNed> all = gates_;
        all.pop_back();
        set_gates(all, t);
        *reply = "gate " + std::to_string(all.size() + 1) + " removed";
        return true;
    }
    if (w == "finish") {
        if (!recording_) { *reply = "not recording"; return false; }
        recording_ = false;
        if (playing_) { *reply = "played"; return true; }
        if (gates_.empty()) {
            *reply = "nothing recorded";
            if (!before_id_.empty()) { std::string r; select(before_id_, t, &r); }
            return false;
        }
        std::vector<GateNed> all = gates_;
        smooth_headings(&all);
        set_gates(all, t);
        std::vector<Gate> g;
        for (const GateNed& x : gates_) g.push_back(to_gate(geo_, x));
        const std::string id = library_.add(g, (int64_t)std::time(nullptr));
        CourseInfo info;
        course_id_ = id;
        course_name_ = !id.empty() && library_.find(id, &info) ? info.name : "NEW COURSE";
        *reply = course_name_ + ": " + std::to_string(gates_.size()) + (gates_.size() == 1 ? " gate" : " gates") +
                 (id.empty() && !library_.dir().empty() ? " (not saved)" : "");
        return true;
    }
    if (w == "cancel") {
        if (!recording_) { *reply = "not recording"; return false; }
        recording_ = false;
        if (playing_) { *reply = "played"; return true; }
        put_away(t);
        std::string r;
        if (!before_id_.empty()) select(before_id_, t, &r);
        *reply = "recording cancelled";
        return true;
    }
    if (w == "race") {
        race_.restart();
        *reply = "to gate 1";
        return true;
    }
    if (w == "ghost") {
        ghost_on_ = on;
        *reply = ghost_on_ ? "ghost on" : "ghost off";
        return true;
    }
    *reply = "unknown: " + w;
    return false;
}

void smooth_headings(std::vector<GateNed>* gates) {
    std::vector<GateNed>& g = *gates;
    const int n = (int)g.size();
    if (n < 2) return;
    std::vector<double> hd(n);
    for (int i = 0; i < n; i++) {
        // The loop's direction at the gate: from the one before to the one after (the
        // tangent of the Catmull-Rom line through them); two gates: first to second.
        const Vec3 d = n == 2 ? g[1].c - g[0].c : g[(i + 1) % n].c - g[(i - 1 + n) % n].c;
        if (std::hypot(d.x, d.y) < 0.5) { hd[i] = g[i].heading; continue; }
        double h = std::atan2(d.y, d.x) / kDeg;
        hd[i] = h < 0 ? h + 360 : h;
    }
    for (int i = 0; i < n; i++) g[i].heading = hd[i];
}

void HudLead::drawn(uint64_t gen, double t) {
    gen_[gen % 16] = gen;
    t_[gen % 16] = t;
}

void HudLead::lit(uint64_t gen, double t) {
    if (gen == last_gen_ && t == last_t_) return;   // the same flip, seen again
    last_gen_ = gen;
    last_t_ = t;
    if (!gen || gen_[gen % 16] != gen) return;
    const double d = t - t_[gen % 16];
    if (d < 0 || d > kMaxS) return;
    got_[at_] = d;
    at_ = (at_ + 1) % kKeep;
    if (n_ < kKeep) n_++;
    if (n_ < 8) return;
    double s[kKeep];
    std::copy(got_, got_ + n_, s);
    std::nth_element(s, s + n_ / 2, s + n_);
    lead_ = s[n_ / 2];
}

bool PictureClock::take(double t, double wall, double* use) {
    if (have_ && t < newest_ - kStaleS) {
        if (stale_since_ < 0) stale_since_ = wall;
        if (wall - stale_since_ < kRestartS) { *use = newest_; return false; }
        newest_ = t;   // in the past all along: the clock started over
    } else {
        newest_ = have_ ? std::max(newest_, t) : t;
        have_ = true;
    }
    stale_since_ = -1;
    *use = t;
    return true;
}

void Session::frame(double t, Scene* out) {
    clock(t);
    if (rec_ && !playing_) std::fprintf(rec_, "F %.4f\n", t);
    events_.clear();
    const Pose p = pf_.at(t);
    if (p.pos && !recording_) race_.step(t, p.p, &events_);
    for (const RaceEvent& e : events_) {
        if (e.gate >= 0 && e.gate < (int)scene_.pass_t.size()) {
            scene_.pass_t[e.gate] = e.t;
            scene_.pass_p[e.gate] = p.p;
        }
        if (e.kind != RaceEvent::kLap) continue;
        flight_laps_.push_back(e.lap_s);
        flash_until_ = t + kFlashS;
        flash_lap_ = e.lap_s;
        // BEST LAP: the course's best, as kept, not only this session's.
        flash_best_ = e.best && (course_best_ <= 0 || e.lap_s < course_best_);
        if (!course_id_.empty() && (course_best_ <= 0 || e.lap_s < course_best_)) {
            course_best_ = e.lap_s;
            if (!playing_) library_.set_best(course_id_, course_best_);
        }
    }
    if (!out) return;
    out->clear();
    SceneState st = scene_;
    st.ghost = ghost_on_ && !recording_;
    st.line = scene_.line && !recording_;
    build_scene(cfg_.lens, p, gates_, race_, t, st, out);
    out->race.course = course_name_;
    out->race.laps = flight_laps_;
    if (course_best_ > 0 && (out->race.best_s <= 0 || course_best_ < out->race.best_s)) out->race.best_s = course_best_;
    if (landed_t_ >= 0 && t >= landed_t_ && t < landed_t_ + kSummaryS && armed_ != 1) {
        out->race.summary = summary_;
        out->race.summary.show = true;
        out->race.summary.since = t - landed_t_;
    }
    out->race.no_heading = p.att && !p.north;
    if (recording_) {
        out->race.show = true;
        out->race.recording = true;
        out->race.gates = (int)gates_.size();
    }
    if (t < flash_until_) {
        out->race.flash = (flash_best_ ? "BEST LAP " : "LAP ") + format_time(flash_lap_);
        out->race.flash_best = flash_best_;
    } else if (t < notice_until_) {
        out->race.flash = notice_;
    }
}

bool Session::play(const char* line, double* frame_t) {
    playing_ = true;
    double t = 0, a = 0, b = 0, c = 0, d = 0, e = 0;
    int i = 0, j = 0;
    bool ok = true;
    if (line[0] == 'G' && std::sscanf(line + 1, "%lf %lf %lf %lf %lf", &t, &a, &b, &c, &d) == 5) {
        gyro(t, Quat{ a, b, c, d });
    } else if (line[0] == 'U' && std::sscanf(line + 1, "%lf %lf %lf %lf %lf %lf", &t, &a, &b, &c, &d, &e) == 6) {
        accel(t, Vec3{ a, b, c }, d, e);
    } else if (line[0] == 'D' && std::sscanf(line + 1, "%lf %lf %lf %lf %lf %d %lf", &t, &a, &b, &c, &d, &i, &e) == 7) {
        travel(t, a, Vec3{ b, c, d }, i, e);
    } else if (line[0] == 'Z' && std::sscanf(line + 1, "%lf", &t) == 1) {
        gyro_reset(t);
    } else if (line[0] == 'A' && std::sscanf(line + 1, "%lf %lf %lf %lf", &t, &a, &b, &c) == 4) {
        fc_attitude(t, a, b, c);
    } else if (line[0] == 'P' && std::sscanf(line + 1, "%lf %lf %lf %d %d %lf %lf", &t, &a, &b, &i, &j, &c, &d) == 7) {
        gps_ned(t, Vec3{ a, b, 0 }, i, j, c, d);
    } else if (line[0] == 'H' && std::sscanf(line + 1, "%lf %lf %lf", &t, &a, &b) == 3) {
        height(t, a, b);
    } else if (line[0] == 'R' && std::sscanf(line + 1, "%lf %d", &t, &i) == 2) {
        set_armed(t, i != 0);
    } else if (line[0] == 'M' && std::sscanf(line + 1, "%lf %d", &t, &i) == 2) {
        set_compass(t, i != 0);
    } else if (line[0] == 'K' && line[1] == 'C' && std::sscanf(line + 2, "%lf", &t) == 1) {
        set_gates({}, t);
    } else if (line[0] == 'K' && std::sscanf(line + 1, "%lf %lf %lf %lf %lf", &a, &b, &c, &d, &e) == 5) {
        GateNed g;
        g.c = { a, b, -c };
        g.heading = d;
        g.size = e;
        std::vector<GateNed> all = gates_;
        all.push_back(g);
        set_gates(all, t);
    } else if (line[0] == 'C' && std::sscanf(line + 1, "%lf %n", &t, &i) >= 1) {
        std::string cmd = line + 1 + i, reply;
        while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == '\r')) cmd.pop_back();
        command(t, cmd, &reply);
    } else if (line[0] == 'S' && std::sscanf(line + 1, "%lf %d %n", &t, &i, &j) >= 2) {
        uint8_t b[64];
        int n = 0;
        for (const char* h = line + 1 + j; n < 64 && std::isxdigit((unsigned char)h[0]) && std::isxdigit((unsigned char)h[1]); h += 2)
            b[n++] = (uint8_t)std::strtol(std::string(h, 2).c_str(), nullptr, 16);
        fc_answer(t, i, b, n);
    } else if (line[0] == 'F' && std::sscanf(line + 1, "%lf", &t) == 1) {
        if (frame_t) *frame_t = t;
    } else {
        ok = false;
    }
    playing_ = false;
    return ok;
}

}  // namespace ar
