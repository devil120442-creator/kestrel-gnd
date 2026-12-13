#pragma once
// The AR gates as one thing to drive: the inputs as they arrive, a scene per picture.
// The goggles feed it from the radio (the camera's gyro, the flight controller's MSP
// answers); the replay tool feeds it a recording. No clocks, threads or drawing here:
// every call carries its time, seconds on the air unit's clock.
//
// After g3ar (github.com/hambats/g3ar, MIT), AR gates in the DJI Goggles 3: its race
// rules, its slow pull of the gyro's heading to north and its gate drop are followed here.
//
// Recording (.kar, text, one line each, times in seconds):
//   # kar 1                          the format
//   G t w x y z                      the gyro's orientation (motion/imu_stream)
//   Z t                              the gyro started over
//   D t1 t2 x y z used parallax      the direction of travel seen between the pictures at t1 and t2
//                                    (ar/flow: camera axes of the first; points agreeing; their move, degrees)
//   U t x y z n g2                   the accelerometer summed up to t (motion/imu_stream: m/s in the
//                                    gyro's start frame, samples so far, their squared size summed, g)
//   A t roll pitch heading           MSP_ATTITUDE, degrees
//   P t north east fix sats speed course   a GPS fix, metres from the first, m/s, degrees
//   H t alt vario                    MSP_ALTITUDE, m and m/s up
//   Q t alt                          the GPS's altitude, m up from the first fix's (whole metres)
//   B t ax ay az gx gy gz            MSP_RAW_IMU, the flight controller's accelerometer and gyro as sent
//   I t wx wy wz ax ay az            a camera IMU sample: rad/s and g, camera axes (with ar_record_imu)
//   S t cmd hex                      a flight controller answer as the air unit stamped it (its clock), from the
//                                    video's SEI: MSP command and payload
//   R t 0|1                          disarmed, armed
//   M t 0|1                          the flight controller has no compass, has one
//   KC t                             the course changed; its gates follow:
//   K north east height heading size
//   C t command                      a command (drop, clear, race, ghost)
//   F t                              a picture was drawn at t
// Positions are metres from the first fix, never latitude and longitude: a recording
// can be shared without saying where it was flown.
#include <cstdio>
#include <string>
#include <vector>

#include "ar/course.hpp"
#include "ar/lens.hpp"
#include "ar/library.hpp"
#include "ar/pose.hpp"
#include "ar/race.hpp"
#include "ar/scene.hpp"

namespace ar {

struct SessionConfig {
    PoseConfig pose;
    Lens lens;
    double gate_size_m = 6.0;        // a dropped gate across, metres (5 looked small in the goggles)
    double drop_dist_m = 15.0;       // how far ahead a goggle button's drop puts a gate (the owner's)
    std::string library_dir;         // where the courses are kept (ar/library); "": in memory only
};

// A course's gates turned to face along it: each along the smooth line through all the
// gates in order, around the loop (the line the racing line follows) - the way it is
// flown, whatever way the aircraft pointed when each was dropped. Two gates face from
// the first to the second; one keeps its heading.
void smooth_headings(std::vector<GateNed>* gates);

// The pictures' times, as the air unit stamped them: one stamped well before the newest
// (the 12-10 21:06 flight: when the radio went from 20 to 40 MHz, some pictures came stamped
// 16.3 s in the past for 4 s, and the gates jumped 100 m) is not taken - the newest time is
// held instead - unless they stay in the past for kRestartS: then the clock started over.
class PictureClock {
public:
    static constexpr double kStaleS = 0.5;    // this far behind the newest: stamped wrong
    static constexpr double kRestartS = 2.0;  // in the past this long, by our clock: started over
    // A picture stamped t, at wall (our clock, seconds). Its time to use in *use; false if
    // it was stamped wrong (*use is then the newest time).
    bool take(double t, double wall, double* use);
private:
    bool have_ = false;
    double newest_ = 0, stale_since_ = -1;
};

// How much later than the picture it was drawn for a HUD frame goes up. The HUD draws for the
// picture just shown; the flip after it carries the frame, with a newer picture - 10 to 20 ms
// newer at 100 pictures a second on a 60 Hz screen (the 12-10 21:27 flight: the gates turned
// 16 ms behind the picture and shook between the two, 50 px a frame in 600 deg/s turns). The
// gates are drawn for the picture time plus this: the median of what the newest frames met.
class HudLead {
public:
    static constexpr int kKeep = 64;          // frames the median is of
    static constexpr double kMaxS = 0.05;     // longer: not the next picture, not taken
    // The frame numbered gen drawn for the picture stamped t, seconds.
    void drawn(uint64_t gen, double t);
    // The frame numbered gen went up with the picture stamped t.
    void lit(uint64_t gen, double t);
    // Seconds; 0 until 8 frames have been met.
    double lead() const { return lead_; }
private:
    uint64_t gen_[16] = {};
    double t_[16] = {};
    double got_[kKeep] = {};
    int n_ = 0, at_ = 0;
    uint64_t last_gen_ = 0;
    double last_t_ = -1, lead_ = 0;
};

class Session {
public:
    void configure(const SessionConfig& c);
    const SessionConfig& config() const { return cfg_; }
    // Every input is also written here (nullptr: none). The course is written at once.
    void record(FILE* f);

    // Inputs.
    void gyro(double t, const Quat& q);
    void gyro_reset(double t);
    // The direction of travel seen in the picture (ar/flow's fit_travel; PoseFilter::travel).
    void travel(double t1, double t2, const Vec3& dir, int used, double parallax90_deg);
    // The accelerometer summed up to t (motion/imu_stream's velocity_at), after gyro(t).
    void accel(double t, const Vec3& u, double samples, double sum_g2);
    void fc_attitude(double t, double roll, double pitch, double heading);
    // A fix as the flight controller gives it. The first 3D fix with 6 satellites or more
    // is the origin; until then (and with no fix) nothing moves.
    void gps(double t, double lat, double lon, int fix, int sats, double speed, double course);
    void gps_ned(double t, const Vec3& ne, int fix, int sats, double speed, double course);
    // The GPS's own altitude, m (MSP_RAW_GPS: whole metres), after gps(): recorded from the
    // first fix's, for now only recorded - the barometer drifts metres a flight.
    void gps_alt(double t, double alt_m);
    // Recorded only: the flight controller's IMU (MSP_RAW_IMU, as sent) and the camera IMU's samples.
    void fc_imu(double t, const int16_t acc[3], const int16_t gyro[3]);
    void imu_raw(double t, const float w[3], const float a[3]);
    void fc_answer(double t, int cmd, const uint8_t* p, int n);
    void height(double t, double alt_m, double vario);
    // The flight controller armed (PoseFilter::set_armed), and whether it has a compass:
    // without one north comes from the GPS course once flying (PoseFilter), and until then
    // the gates are not drawn - NO HEADING YET.
    void set_armed(double t, bool armed);
    void set_compass(double t, bool compass);
    // Courses, kept in the library: "select <id>" races one, "none" puts it away,
    // "delete <id>" removes one. A new one is recorded by flying it: "record" starts it,
    // each "drop [m]" (no distance: where the aircraft is) is the next gate, in order -
    // drops do nothing unless recording - "undo" takes the last one away, "finish" ends
    // it: the gates turned to face along the course (smooth_headings), kept as a course
    // of its own, and raced; "cancel" goes back to the course before. Gates are where the
    // aircraft has been, so none lands in a tree it has not met. No race while recording.
    // Also "race" (back to gate 1) and "ghost on|off". The reply says what happened, and
    // is shown in the picture for a moment. False: not done.
    bool command(double t, const std::string& cmd, std::string* reply);

    // The picture at t: the race run up to t, then its scene (cleared first). The events
    // of this step are in events() until the next.
    void frame(double t, Scene* out);
    // How it looks: the HUD theme's colours, the dark rim by day, the racing line, the ghost.
    void set_look(const Palette& pal, bool day, bool line, bool ghost);
    void set_add_alpha(float a) { scene_.add_alpha = a; }
    // The camera's uptilt (when it is learned again) and the lens (the picture's size).
    void set_tilt(double deg);
    void set_lens(const Lens& lens) { cfg_.lens = lens; }
    // Everything known of where the camera is and points, forgotten: its times are on
    // another clock from now on. The course and the race stay.
    void reset_pose() { pf_.reset(); }
    const std::vector<RaceEvent>& events() const { return events_; }

    Pose pose(double t) const { return pf_.at(t); }
    const std::vector<GateNed>& gates() const { return gates_; }
    const Race& race() const { return race_; }
    bool has_origin() const { return geo_.has_origin(); }

    // One recorded line, played: false if it is not one. A frame line sets *frame_t.
    bool play(const char* line, double* frame_t);

    // The course, all at once (not saved to the course file). The race starts over.
    void set_gates(const std::vector<GateNed>& g, double t);

    bool recording() const { return recording_; }
    // Something said in the picture for a few seconds (as a command's reply is).
    void notify(const std::string& text, double t) { notice_ = text; notice_until_ = t + 3.0; }
    static constexpr double kSummaryS = 15.0;   // the race's summary, after landing
    const std::string& course_id() const { return course_id_; }      // "": none
    const std::string& course_name() const { return course_name_; }
    const Library& library() const { return library_; }

private:
    bool run(double t, const std::string& cmd, std::string* reply);
    bool select(const std::string& id, double t, std::string* reply);
    void put_away(double t);
    // Every timed input passes here first: time far behind what came before is the air unit
    // restarted (its clock starts again from zero), and what is known on the old clock goes.
    void clock(double t);

    SessionConfig cfg_;
    PoseFilter pf_;
    Geo geo_;
    Race race_;
    SceneState scene_;
    std::vector<Gate> pending_;      // loaded before the origin was known
    std::vector<GateNed> gates_;
    std::vector<RaceEvent> events_;
    FILE* rec_ = nullptr;
    double flash_until_ = -1, flash_lap_ = 0;
    bool flash_best_ = false;
    bool ghost_on_ = true;
    bool recording_ = false;   // a course is being recorded
    Library library_{ "" };
    std::string course_id_, course_name_;   // the course raced ("": none)
    std::string before_id_;                 // the one raced before recording started
    int armed_ = -1, compass_flag_ = -1;    // as last recorded (-1: not yet)
    std::string notice_;
    double notice_until_ = -1;
    bool playing_ = false;
    double last_t_ = -1;     // the latest time seen (-1: none yet)
    bool alt0_ok_ = false;   // the GPS altitude at the first fix
    double alt0_ = 0;
    // This flight's laps (since arming), the best before it, and its summary after landing.
    std::vector<double> flight_laps_;
    double flight_best_before_ = 0;
    double course_best_ = 0;   // the course's best lap, as its file keeps it (0: none)
    RaceText::Summary summary_;
    double landed_t_ = -1;
};

}  // namespace ar
