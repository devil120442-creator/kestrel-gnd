#pragma once
// Where the camera is and where it points, in the world, at a given moment.
//
// Attitude: the camera's gyro (motion/imu_stream: its orientation from an arbitrary start,
// integrated on the air unit's clock, the same clock as each picture's capture stamp) says
// precisely how the camera turned, but not which way is level or north, and it drifts. The
// flight controller's attitude (MSP_ATTITUDE, a few a second) says both, coarsely and late.
// So the world is C * gyro(t), and C is pulled towards what each flight-controller sample
// says, slowly: level with a 2 s time constant, north with a 5 s one (g3ar's). A sample
// taken while the camera turns fast is not used - a late sample would then be wrong by
// the turn. With no gyro (a unit without a camera IMU and no stand-in), the flight
// controller's attitude is used alone, interpolated.
//
// Position: GPS fixes (metres from the first), each timed on the receiver's own period
// (fix_time), and the flight controller's height, each carried on past the newest by its
// rate and that rate's change; what is drawn glides onto each new one (Glide).
//
// All times are seconds on one clock, the air unit's: the owner converts.
#include <string>
#include <vector>

#include "ar/geom.hpp"

namespace ar {

struct Pose {
    bool att = false;      // q is good
    bool north = false;    // and its heading is anchored to north (not just level)
    bool pos = false;      // p and v are good
    bool still = false;    // the aircraft is still: its position and height held (PoseFilter)
    Quat q;                // world-from-camera (camera axes: x right, y down, z out of the lens)
    Vec3 p, v;             // NED metres from the first fix, m/s

    Vec3 forward() const { return rotate(q, { 0, 0, 1 }); }
};

struct PoseConfig {
    double tilt_deg = 25.0;          // the camera's uptilt on the airframe (motion/cam_tilt)
    // How slowly the flight controller's level pulls the gyro's: in flight barely - its
    // accelerometer reads thrust, not gravity, in turns and punches, and on the first flight
    // pulling with 2 s made the gates bob 150 degrees in all, while the gyro's own level
    // drifted under 1 degree a flight - and at rest fast, where its level is right and the
    // quad is handled between flights (+4 degrees then).
    double tau_level_s = 60.0;
    double tau_level_rest_s = 1.0;
    // And its heading, slowly: against a real goal frame tracked in the goggles' recordings
    // over the laps of two flights (12-06, 19:06 and 19:41), the flight controller's heading
    // wandered 11 and 13 degrees lap to lap about the gyro's (Betaflight pulls it to the GPS
    // course in every turn), and followed in 5 s the gates wandered with it; in 60 s they
    // are 3 and 4 degrees apart. The gyro's own heading drifts about a degree a lap.
    double tau_north_s = 60.0;
    double fc_delay_s = 0.03;        // a flight controller sample's age when it is stamped (attitude, height):
                                     // 30 ms fitted its attitude to the camera's gyro over a flight
    double gps_delay_s = 0.08;       // a GPS fix's (the receiver's own lag on top): 80 ms fitted an M10's
                                     // place to the picture's over a flight (0.15 for an older receiver)
    double max_rate_dps = 60.0;      // turning faster than this, samples do not correct
    double heading_max_pitch = 60.0; // nor the heading, pitched more than this
    // North from the GPS course instead of the flight controller's heading: always without
    // a compass (set_compass). A flight controller without one only knows its gyro's heading
    // since it started - 155 degrees off on the first flight - and swings it onto the GPS
    // course in flight, which turned the whole world in the goggles. The course is taken
    // only flying straight - faster than course_min_speed, the camera turning under
    // course_max_turn_dps over a second and the course itself as steady - and an FPV quad's
    // nose is still not quite where it goes on each stretch (it crabs and slides): following
    // the latest stretch turned north 40 degrees over the second flight, the take-off marker
    // wandering metres. So each straight fix is one reading of north against the gyro, and
    // north is their average: snapped on course_snap_n readings agreeing within 10 degrees,
    // then the mean of all of them, older ones forgotten over tau_course_s (the gyro does
    // drift, slowly), none course_reject_deg off the mean (a slide). Until the snap the
    // heading is not known (Pose::north false).
    bool heading_from_course = false;
    double course_min_speed = 5.0;   // m/s
    double course_max_turn_dps = 30.0;
    int course_snap_n = 10;
    double tau_course_s = 300.0;
    double course_reject_deg = 20.0;
    // With a compass the course still checks the flight controller's heading: course_snap_n
    // straight fixes agreeing that it is more than course_distrust_deg off turn north to the
    // course at once, and the course keeps it until the flight controller's heading has
    // been within course_agree_deg of north for course_agree_n samples in a row.
    double course_distrust_deg = 45.0;
    double course_agree_deg = 10.0;
    int course_agree_n = 15;
    // North from how it flies, with or without a compass (PoseFilter::thrust_north): the
    // aircraft speeds up the way it leans, less its drag. The last thrust_tau_s of fixes
    // say how far north is off; once that is known to thrust_max_sd_deg (and from
    // thrust_min_n readings) north is walked to it over thrust_turn_s, and neither the
    // flight controller's heading nor the course flown turns it. 0: not used.
    double thrust_tau_s = 60.0;
    double thrust_drag = 0.43;       // drag over speed, 1/s: what four flights of a 5" quad gave (0.41-0.45)
    double thrust_min_speed = 2.0;   // m/s: slower, a reading says little
    double thrust_min_n = 150;       // readings (two a fix): about 10 s of flying
    double thrust_max_sd_deg = 4.0;
    double thrust_turn_s = 10.0;
    // The Kalman filter (ar/pose_ekf.cpp): place, velocity, level and north in one estimate.
    // On, with the flight controller's accelerometer (the camera's z axis is broken in flight):
    // against the 16:41 flight's video-only poses the gates wobble 5 px instead of 11 (median,
    // gates 10 m or more away), with the same error. Off: the trackers above.
    bool ekf = true;
    bool ekf_accel = true;           // the accelerometer's velocity (PoseFilter::accel) instead of the lean's model
    bool ekf_fc_accel = true;        // that velocity from the flight controller's accelerometer (fc_accel), not the camera's
    double fc_acc_delay_s = 0.006;   // a flight controller accelerometer sample's age when the air unit stamps it
    // The camera's uptilt against the flight controller's axes, degrees. <0: tilt_deg, the
    // camera's tilt the goggles learn at each arming (imu_cam_tilt_deg: the camera against
    // gravity as the quad sits; Betaflight's level is calibrated to the same). On the test
    // quad that learned 13-18 and the gyro fitted 18; a quad armed on a slope learns its
    // slope with it.
    double fc_acc_tilt_deg = -1;
    double ekf_delay_s = 0.5;        // with no fix lately, how far behind the newest picture it runs
    double ekf_gps_pos_m = 0.15;     // a fix's place, and its velocity (m/s), each way
    double ekf_gps_vel = 0.25;
    double ekf_baro_m = 2.0;         // loose: the barometer only holds the slow part, the accelerometer the rest
    double ekf_gate = 5.0;           // a fix this many times farther off than it can be: the filter's place and speed put there, nothing learnt from it
    double ekf_level_deg = 10.0;     // the flight controller's level in flight (it reads thrust, not gravity)
    double ekf_north_sd_deg = 10.0;  // north when the filter starts, and after the course turns it
    double ekf_north_sure_deg = 6.0;
    double ekf_q_model = 1.2;        // what the lean's model misses of the acceleration, m/s per root second
    double ekf_q_accel = 0.1;        // and the accelerometer
    double ekf_q_coast = 3.0;        // not flying (carried): no model
    double ekf_q_north_dps = 0.1;    // the gyro's heading drifting, degrees per root second
    double ekf_q_wind = 0.2;         // the wind changing, m/s per root second
    double ekf_q_thrust = 15.0;      // the thrust changing, m/s2 per root second
    double ekf_q_push = 0.3;         // and the push the model misses
    // North from the picture (ar/flow, PoseFilter::travel): the direction of travel seen
    // between two pictures, turned into the world, against the GPS velocity's. No sideslip
    // and no wind in it, 4 to 5 degrees a pair of pictures. Each second the median of the
    // last travel_window_s of readings turns north travel_gain of the way; more than
    // travel_snap_deg off over two seconds, at once (a wrong heading at take-off). While it
    // reads, nothing else turns north.
    // (Replayed on the three 12-06 flights with a screen recording: the real goal frame fits
    // to 82 / 29 / 31 px with it, 90 / 49 / 42 without.)
    bool travel_north = true;
    double travel_min_speed = 4.0;        // m/s
    int travel_min_used = 40;             // points agreeing in a pair
    double travel_min_parallax_deg = 0.4; // the points' own move, 90th percentile
    double travel_window_s = 8.0;         // the readings north is taken from
    int travel_min_n = 15;                // how many of them at least (the goggles read about 10 a second)
    double travel_gain = 0.3;             // of what they say, each second
    double travel_snap_deg = 20.0;        // farther off than this over two seconds: at once
    int travel_snap_n = 10;               // (from this many readings,
    int travel_snap_first_s = 6;          // and only in its first seconds of reading)
    double travel_hold_s = 10.0;          // how long after its last turn it still holds north
    double extrapolate_s = 0.5;      // position carried on past the newest fix
    double stale_s = 1.5;            // a fix (or height) older than this: no position
    // Still: no turn past still_turn_deg in any quarter second of the last still_after_s,
    // and not still_speed_n fixes in a row at still_speed or faster (a receiver at rest
    // reads up to 0.9 m/s now and then: 5 fixes in a row at 0.5, never 2 at 0.8). Then the
    // fixes are averaged and held, not followed.
    double still_turn_deg = 1.0;
    double still_speed = 1.0;        // m/s
    int still_speed_n = 3;
    double still_after_s = 1.0;
    double still_jump_m = 12.0;      // five fixes in a row farther than this from the held place: moving
                                     // (a receiver at rest wandered 6.5 m in 45 s on the bench)
    double still_lock_s = 3.0;       // the place (and height) averaged this long, then locked:
                                     // a still receiver wanders, and the gates would with it
    double still_resume_m = 3.0;     // still again with the first fix this near the last held
                                     // place: that place again (handled, not moved)
    // Moving: each fix and height pulled this far towards what was measured, from where
    // the last one and its rate say it should be now (GPS noise smoothed without lag).
    double gps_alpha = 0.4;
    // Along the way it is going, faster than 2 m/s: the air unit asks for GPS 10 times a
    // second, so a fix is 0 to 100 ms older than its stamp - up to a metre along the way at
    // 10 m/s, back and forth fix to fix. Its velocity (Doppler) is good: along the way the
    // fixes pull this little, and the velocity carries it.
    double gps_alpha_along = 0.2;
    // Each fix's (and height's) step glided in: what is drawn keeps its place and its speed
    // at the moment a fix comes and closes on the new track from there, critically damped
    // with this time constant - no jump and no kink, picture to picture.
    double ease_s = 0.07;
    // The receiver's fixes are gps_period_s apart exactly, but the flight controller is asked
    // when it is asked: a fix is stamped anything up to a period and more after its
    // earliest (gps_delay_s is that one's age), and one just missed comes a question later
    // as a repeat and then a step of two. So a fix's time is the one before's and a whole
    // number of periods (PoseFilter::fix_time). 0: every fix gps_delay_s old as stamped.
    double gps_period_s = 0.1;
    // A turn carried on: the velocity's change fix to fix (their times exact), each pulled
    // accel_alpha towards the newest, bends the track past the newest fix for accel_s at
    // most - a fix is 0.15 to 0.45 s old when drawn, and at 10 m/s in a 1 g turn a straight
    // track is half a metre wide of it by then. 0: straight.
    double accel_alpha = 0.5;
    double accel_s = 0.4;
    double gps_creep_s = 0.0003;     // the chain's creep forward, each fix
    // The height is Betaflight's own estimate, smooth already (no noise to see, 6 a second),
    // and its vario is that height's rate 0.2 s late and a third smaller: carried by the
    // vario and pulled 0.12 it was half a metre behind every climb and dive. So the height
    // is taken nearly as given, and its rate is its own change, sample to sample.
    double alt_alpha = 1.0;
    double alt_rate_alpha = 1.0;     // 0: the vario as given
    // The barometer reads high with the nose down hard (the propellers' wash past it): this
    // much per degree past baro_pitch_deg, taken off (16:41 flight against the picture's
    // own poses: 0.07 m/deg past 15, the same fitted on either half). 0: off.
    double baro_pitch_m_per_deg = 0.07;
    double baro_pitch_deg = 15;
    double baro_pitch_tau_s = 2;     // the pitch smoothed this long first
    double alt_accel_alpha = 1.0;    // and that rate's own change, carried on as a turn's is (0: not)
};

class PoseFilter {
public:
    void configure(const PoseConfig& c) {
        cfg_ = c;
        mount_ = camera_mount(c.tilt_deg);
        fc_mount_ = camera_mount(c.fc_acc_tilt_deg >= 0 ? c.fc_acc_tilt_deg : c.tilt_deg);
    }
    const PoseConfig& config() const { return cfg_; }

    // The camera's orientation from the gyro (from an arbitrary start, in its own axes).
    void gyro(double t, const Quat& q);
    // The accelerometer summed up to the same t (m/s, the gyro's start frame), after gyro(t).
    void accel(double t, const Vec3& u);
    // The direction of travel between the pictures at t1 and t2 (ar/flow's fit_travel): in the
    // first one's camera axes; how many points agreed, how far they moved (90th percentile,
    // degrees).
    void travel(double t1, double t2, const Vec3& dir, int used, double parallax90_deg);
    // The gyro started over (its start moved): alignment starts over too.
    void gyro_reset();
    // The flight controller's attitude, degrees, as received (the delay is taken off here).
    void fc_attitude(double t, double roll, double pitch, double heading);
    // A GPS fix in metres from the origin (only x and y are used), ground speed m/s and
    // course degrees, as received (the delay is taken off here, as for height).
    void fix(double t, const Vec3& ne, double speed, double course_deg);
    // Height above take-off (m, up) and its rate (m/s, up).
    void height(double t, double alt_m, double vario);
    // The flight controller's arming. Disarmed, the height is from the barometer's reading
    // while sitting still on the ground: it drifts metres before Betaflight zeroes it at
    // arming. Taken as armed until told.
    // Arming, Betaflight zeroes its barometer: the height starts over from its readings,
    // not pulled across slowly from the one before.
    void set_armed(bool armed) {
        if (armed != armed_) {
            alt_ok_ = false;
            hold_hn_ = 0;
            hold_alt_ = 0;
            hold_ht0_ = -1;
        }
        armed_ = armed;
    }
    // Whether the flight controller has a compass: without one, north is from the GPS course.
    // Taken as having one until told.
    void set_compass(bool compass) { compass_ = compass; }
    bool still() const { return still_; }
    // The filter's estimates, for a log line.
    std::string ekf_debug() const;
    // The flight controller's accelerometer (MSP_RAW_IMU, in g, its own axes: forward, left,
    // up), on the picture's clock: with ekf_fc_accel, what the filter's velocity is made of.
    void fc_accel(double t, const Vec3& a_flu_g);

    Pose at(double t) const;

    bool gyro_live(double t) const;
    void reset();

private:
    struct G { double t; Quat q; Vec3 u; bool has_u; };
    struct A { double t; Quat q; };          // world-from-camera by the FC alone
    // One axis of what is drawn: the track (a place, its rate, when) and how far off it the
    // drawn one still is, closing since `ts`.
    struct Glide {
        bool ok = false;
        double p = 0, v = 0, a = 0, t = 0;   // the track: a place, its rate and that one's
        double o = 0, od = 0, ts = 0;    // off it at ts, and its rate then
        double a_max_s = 0;              // the track bends this long past t
        double track(double at, double max_s, double* rate = nullptr) const;
        void eval(double at, double tau, double max_s, double* pos, double* rate) const;
        // A new track from `now` on: the drawn place and rate carried across.
        void retarget(double np, double nv, double na, double nt, double now, double tau, double max_s, double max_jump);
    };
    double fix_time(double t_rx, const Vec3& z, const Vec3& v, double speed);
    // The Kalman filter (ar/pose_ekf.cpp).
    struct Ekf {
        bool ok = false;
        double t = 0;                    // its time: ekf_delay_s behind the newest picture
        Vec3 p, v;
        double th[3] = { 0, 0, 0 };      // the turn of the world still to make
        double ba[3] = { 0, 0, 0 };      // the accelerometer's offset, camera axes, m/s2 (without it: the push the model misses, NED)
        double k = 0.43, wx = 0, wy = 0; // drag over speed; the wind
        double f = 9.80665;              // the thrust: the acceleration it gives along the body's up, m/s2
        int far = 0;                     // fixes in a row far from it
        double P[16][16] = {};
    };
    struct Meas {
        enum Kind { kFix, kHeight } kind;
        double t, a, b, c, d;            // a fix: north east vn ve; a height: up, rate
    };
    void ekf_reset();
    void ekf_start(double t);
    void ekf_measure(const Meas& m);
    void ekf_motion(const G& a, const G& b, const Vec3& v, bool flying, Vec3* dv, double F[16][16]) const;
    void ekf_step(const G& a, const G& b);
    void ekf_advance(double th);
    void ekf_measurements();
    void ekf_fuse(const double h[16], double innov, double r);
    void ekf_fold();
    void ekf_level(double rx, double ry, double sd_deg);
    void ekf_north_reset();
    bool ekf_predict(double t, Vec3* p, Vec3* v, Vec3* acc) const;
    bool ekf_north_sure() const;   // the filter knows north to ekf_north_sure_deg: the course no longer checks it
    bool ekf_draws() const { return ek_.ok && !still_; }   // what is drawn comes from it
    // Its height too only with the accelerometer: the height comes at once, the fixes late,
    // and without a measured climb the height's own tracker, at the newest height, is nearer.
    bool ekf_draws_height() const { return ekf_draws() && cfg_.ekf_accel; }

    bool gyro_at(double t, Quat* q) const;
    double gyro_rate_dps(double t) const;
    bool course_mode() const { return cfg_.heading_from_course || !compass_; }
    void course_north(double t, const Vec3& v);   // a fix's velocity: north from the course
    void thrust_north(double t, const Vec3& v);   // and from the lean against the velocity's change
    bool quiet(double t) const;           // no turn over the last second
    void update_still(double t);
    void end_hold();

    PoseConfig cfg_;
    Quat mount_ = camera_mount(25.0);
    Quat fc_mount_ = camera_mount(25.0);      // the same for the flight controller's accelerometer
    struct FA { double t; Vec3 a; };          // its samples, camera axes, g
    std::vector<FA> fcs_;
    Vec3 fu_{};                               // their velocity, summed in the gyro's start frame (m/s)
    bool fc_acc_at(double t, Vec3* a) const;
    std::vector<G> g_;                        // a few seconds of gyro
    std::vector<A> a_;                        // the last few FC attitudes
    int nf_ = 0, nh_ = 0;                     // fixes and heights taken (0, 1, many)
    double f_t_ = 0, h_t_ = 0;                // the newest one's time
    Glide gx_, gy_, gz_;                      // what is drawn: north, east, height
    Ekf ek_;
    // North from the picture: readings waiting for the fix after them, the fix before, this
    // second's readings, and when it last turned north.
    struct Travel { double t1, tm; Vec3 dir; };
    std::vector<Travel> tv_wait_;
    bool tv_have_fix_ = false;
    double tv_fix_t_ = 0;
    Vec3 tv_fix_v_;
    std::vector<double> tv_bin_;
    struct Reading { double t, d, turned; };   // turned: the world's heading (heading_of(c_)) when read
    std::vector<double> tv_bin_yaw_;
    std::vector<Reading> tv_hist_;
    double tv_bin_s_ = -1e18, tv_last_ = -1e18, tv_turned_ = 0;
    int tv_seconds_ = 0;                      // seconds it has turned north in
    void travel_fix(double t, const Vec3& v);
    void travel_second();
    bool travel_holds(double t) const { return t - tv_last_ <= cfg_.travel_hold_s; }
    double ek_fix_t_ = -1e9;                  // the newest fix's time
    std::vector<Meas> mq_;                    // measurements waiting for the filter's time, in order
    mutable double asked_t_ = -1e9;           // the newest time a pose was asked for
    // The fixes' times: the newest one's, as its earliest arrival would be stamped, its
    // own stamp, and what it said.
    bool ep_ok_ = false;
    double ep_ = 0, ep_rx_ = 0;
    Vec3 ep_z_, ep_v_;
    Quat c_;                                  // world-from-gyro-start
    bool level_ = false, north_ = false;
    bool course_ok_ = false;                  // north is the course's (snapped)
    // North from the lean (thrust_north): the last fix's time and velocity, the readings' weight and misfit.
    bool thr_ok_ = false, thr_have_ = false;
    double thr_t_ = 0, thr_n_ = 0, thr_yy_ = 0;
    double thr_a_[4][4] = {}, thr_b_[4] = {};   // the fit's sums: north's error, drag, drag times wind (2)
    Vec3 thr_v_;
    int agree_n_ = 0;                         // the flight controller's heading agreeing again, samples in a row
    double last_corr_t_ = -1;
    // Still, and what is held meanwhile.
    bool still_ = false, armed_ = true, compass_ = true;
    int course_n_ = 0;                        // agreeing course samples, before the snap
    double course_s_ = 0, course_c_ = 0, course_first_ = 0, course_t_ = -1;
    double crs_prev_ = 0, crs_prev_t_ = -1;    // the course a second or so ago
    // The readings of north since the snap, as sums of their sines and cosines (fading), each
    // against the gyro as it was at the snap; and how far north has been turned since.
    double north_s_ = 0, north_c_ = 0, north_turned_ = 0;
    double quiet_since_ = -1;
    int fast_n_ = 1000;                       // fixes in a row at still_speed or faster (none yet: many)
    int hold_n_ = 0, hold_hn_ = 0;
    double hold_x_ = 0, hold_y_ = 0, hold_alt_ = 0;
    double hold_t0_ = -1, hold_ht0_ = -1;     // when the hold began (its place, its height)
    int far_n_ = 0;                           // fixes in a row far from the held place
    Vec3 raw_z_;                              // the last fix as received (a repeat is not a fix)
    double raw_speed_ = -1, raw_course_ = 0;
    double fix_seen_t_ = -1e9;               // the newest fix received, repeats included
    bool last_hold_ok_ = false;               // the last place held, once locked
    double last_hold_x_ = 0, last_hold_y_ = 0;
    // The smoothed fix and height, and the barometer's reading on the ground (disarmed).
    bool fx_ok_ = false, alt_ok_ = false, ground_ok_ = false;
    Vec3 fx_, fv_, fa_;
    double fx_t_ = 0, alt_ = 0, alt_t_ = 0, ground_ = 0;
    double alt_raw_ = 0, alt_rate_ = 0, alt_acc_ = 0;
    double fc_nose_down_ = 0, fc_nose_t_ = -1;                 // the flight controller's pitch, nose down, degrees       // the last height as given, and the height's rate
};

}  // namespace ar
