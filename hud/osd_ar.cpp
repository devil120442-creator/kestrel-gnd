// The AR gates in the HUD: race gates anchored to the flight controller's GPS, drawn into
// the picture as hologram portals (ar/: the pose, the course, the race and the scene;
// here what feeds it and where it lands on the screen).
//
// Time is the picture's. Each frame the scene is built for the moment the picture on the
// screen was captured: with the air unit's camera IMU, on the air unit's clock - the
// picture's own capture stamp (SliceTimes::air_cap_us), at which the gyro is read - and the
// flight controller's answers, stamped on ours when they came, are moved onto it by the
// same picture's two stamps of its capture. Without one (no IMU, no stamps), everything is
// on our clock and the flight controller's attitude is the pose.
//
// The scene is in the picture's pixels: the picture fills picture_rect (stretched, not
// cropped), so a scale and an offset put it on the screen.
//
// The pilot's own button, through Betaflight: a switch or button given the USER1 mode
// records a course. Pressed and let go, a gate where the aircraft is - the first starts a
// new course; held 2 s, the course is finished: its gates turned to face along it, saved,
// raced (ar::Session::command). Nothing on the flight controller acts on the mode unless
// it is wired to a PINIO (set pinio_box = 40,... lists it in the Modes tab).
#include "hud/osd_detail.hpp"

#include <cctype>
#include <sys/stat.h>
#include <cmath>
#include <ctime>

#include "ar/session.hpp"
#include "base/ar_request.hpp"
#include "base/time_util.h"
#include "dvr/dvr_library.hpp"
#include "hud/ar_vision.hpp"
#include "ui/hud_theme.hpp"
#include "hud/settings.hpp"
#include "motion/imu_stream.hpp"
#include "base/fc_answers.hpp"

struct ArState {
    ar::Session s;
    ar::Scene scene;
    uint64_t fed[MspOsd::kTelemGroups] = {};   // the MSP stamps already fed
    uint64_t imu_resets = 0;
    int clock = -1;                  // 1: the air unit's (its IMU's), 0: ours
    int64_t air_minus_ground = 0;    // the air unit's clock less ours, from the last picture
    double last_t = 0;               // the last picture's time
    ar::PictureClock pclock;         // a picture stamped in the past is not taken (ar/session.hpp)
    uint64_t lead_log_us = 0;
    ar::HudLead lead;                // how much later the picture this frame goes up with
    int lens_w = 0, lens_h = 0, fov = 128;
    float glow_alpha = 0.5f;         // ar_glow_alpha
    bool patches = false;            // ar_test_patches
    std::vector<float> buf;
    // The pilot's USER1 button (Betaflight's mode), as last seen.
    bool user_known = false, user1 = false, user1_held = false;
    uint64_t user1_down_us = 0;
    bool noticed = false;            // a course nearby was said, once a session
    // The eye (hud/ar_vision), and when a picture was last handed to it.
    ArVision vision;
    bool vision_on = true;
    double vision_period = 0.1;
    double vsent_t = -1e9;
    std::vector<ArVision::Reading> vread;
    bool record_imu = false;
    std::vector<MspOsd::FcImuAnswer> fcq;
    std::vector<base::FcAnswer> seiq;
    std::vector<motion::ImuStream::Raw> rawq;
    FILE* rec = nullptr;             // this session's recording (ar_record)
    uint64_t rec_flush_us = 0;
    ~ArState() { if (rec) std::fclose(rec); }
};

namespace {

// The session, made the first time it is needed: the courses' folder (the older single
// course file brought into it, once), and the course last raced, selected again.
void ensure(std::shared_ptr<ArState>& ar, Settings& settings) {
    if (ar) return;
    ar = std::make_shared<ArState>();
    const int fov = settings.get(hud::setting::ar_fov_deg);
    ar->fov = fov >= 60 && fov <= 200 ? fov : 128;
    ar->glow_alpha = std::min(100, std::max(0, settings.get(hud::setting::ar_glow_alpha))) / 100.0f;
    ar->patches = settings.get(hud::setting::ar_test_patches);
    ar::SessionConfig c;
    c.library_dir = settings.get(hud::setting::ar_courses_dir);
    c.pose.ekf = settings.get(hud::setting::ar_ekf);
    ar->vision_on = settings.get(hud::setting::ar_vision);
    {
        const int hz = settings.get(hud::setting::ar_vision_hz);
        ar->vision_period = 1.0 / (hz >= 1 && hz <= 60 ? hz : 10);
    }
    c.pose.ekf_accel = settings.get(hud::setting::ar_ekf_accel);
    ar->s.configure(c);
    ar::Library(c.library_dir).import(settings.get(hud::setting::ar_course), (int64_t)std::time(nullptr));
    // Recorded from the start, the course selected below included.
    if (settings.get(hud::setting::ar_record)) {
        const std::string dir = dvr_lib::dir() + "/ar";
        mkdir(dir.c_str(), 0755);
        char name[64];
        const std::time_t now = std::time(nullptr);
        std::tm tm{};
        localtime_r(&now, &tm);
        std::strftime(name, sizeof(name), "/%Y%m%d-%H%M%S.kar", &tm);
        ar->rec = std::fopen((dir + name).c_str(), "w");
        if (ar->rec) { ar->s.record(ar->rec); printf("ar: recording %s%s\n", dir.c_str(), name); }
        else printf("ar: no recording (%s not writable)\n", dir.c_str());
        ar->record_imu = ar->rec && settings.get(hud::setting::ar_record_imu);
        motion::ImuStream::get().raw_tap(ar->record_imu);
    }
    const std::string last = settings.get(hud::setting::ar_course_id);
    std::string reply;
    if (!last.empty()) ar->s.command(0, "select " + last, &reply);
}

ar::Rgb rgb(const float c[3]) { return { c[0], c[1], c[2] }; }

int bit(unsigned g) {
    int i = 0;
    while (g > 1) { g >>= 1; i++; }
    return i;
}

std::string upper(std::string s) {
    for (char& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}

}  // namespace

bool OSD::ar_command(const char* cmd) {
    bool ok;
    {
        std::lock_guard<std::mutex> l(ar_mu_);
        ensure(ar_, settings_);
        // At the last picture's time: the pose is known up to it, not past it.
        std::string reply;
        const std::string before = ar_->s.course_id();
        ok = ar_->s.command(ar_->last_t, cmd, &reply);
        ar_reply_ = upper(reply);
        // The course raced, kept for the next start.
        if (ar_->s.course_id() != before && !ar_->s.recording())
            settings_.set(hud::setting::ar_course_id, ar_->s.course_id());
    }
    signal_render(prof::kWakeOther);   // takes no lock
    return ok;
}

void OSD::draw_ar(Frame& f) {
    g_ar_gates.store(ar_gates_, std::memory_order_relaxed);   // the air unit polls for them (base/ar_request.hpp)
    if (!ar_gates_ || !hud_connected_ || !f.v_width || !f.v_height || !dev) return;
    // Released before signal_render, which takes osd_mutex: the AR page's keys take the
    // two the other way round (osd_mutex, then ar_command's ar_mu_).
    std::unique_lock<std::mutex> l(ar_mu_);
    ensure(ar_, settings_);
    ArState& a = *ar_;

    // The lens: the picture's size, the camera's field of view; its tilt as learned.
    if (a.lens_w != (int)f.v_width || a.lens_h != (int)f.v_height) {
        a.lens_w = (int)f.v_width;
        a.lens_h = (int)f.v_height;
        a.s.set_lens(ar::Lens::fisheye_hfov(a.lens_w, a.lens_h, a.fov));
    }
    a.s.set_tilt(msp_osd.cam_tilt_deg());

    // The picture on the screen: its capture, on the air unit's clock and on ours.
    std::shared_ptr<DecodedUnit> pic = dev->shown_picture();
    uint64_t gcap = 0, acap = 0;
    if (pic && pic->slices) {
        gcap = pic->slices->frame_cap_us;
        acap = pic->slices->air_cap_us;
    }
    motion::ImuStream& imu = motion::ImuStream::get();
    const motion::ImuStream::Status st = imu.status();
    const bool air = st.live && gcap && acap;
    const uint64_t now = get_time_us();
    // A picture stamped well before the last (the radio's clock being found again): the
    // newest time held, and nothing from it - not its gyro, not its clocks' difference,
    // which times the flight controller's answers.
    double held_t = 0;
    const bool stale = air && !a.pclock.take((double)acap * 1e-6, (double)now * 1e-6, &held_t);
    if (air && !stale) a.air_minus_ground = (int64_t)acap - (int64_t)gcap;
    if ((air ? 1 : 0) != a.clock) {   // another clock: what is known of the pose is not on it
        a.s.reset_pose();
        a.clock = air ? 1 : 0;
    }
    const double t = stale ? held_t : air ? (double)acap * 1e-6 : (double)(gcap ? gcap : now) * 1e-6;
    a.last_t = t;
    auto at = [&](uint64_t ground_us) {
        return (double)((int64_t)ground_us + (air ? a.air_minus_ground : 0)) * 1e-6;
    };
    if (air && !stale) {
        if (st.resets != a.imu_resets) {   // the gyro started over
            a.imu_resets = st.resets;
            a.s.gyro_reset(t);
        }
        motion::Quat q;
        if (imu.orientation_at((int64_t)acap, &q)) {
            a.s.gyro(t, q);
            double u[3], n = 0, g2 = 0;
            if (imu.velocity_at((int64_t)acap, u, &n, &g2)) a.s.accel(t, ar::Vec3{ u[0], u[1], u[2] }, n, g2);
            // The eye: a whole picture (not one shown early, part decoded), when it is time
            // and the eye is free. Its buffer is held only until the eye has read it.
            const bool whole = !pic->early && (!pic->slices || pic->slices->complete.load());
            if (t < a.vsent_t) a.vsent_t = -1e9;   // the air clock started over
            if (a.vision_on && whole && t - a.vsent_t >= a.vision_period * 0.9) {
                std::shared_ptr<void> keep = pic->frame_ref ? pic->frame_ref : (pic->hold && pic->buf ? pic->hold(pic->buf) : nullptr);
                if (a.vision.submit(pic, std::move(keep), t, q, a.fov)) a.vsent_t = t;
            }
        }
        if (a.record_imu) {
            imu.take_raw(&a.rawq);
            for (const motion::ImuStream::Raw& r : a.rawq) a.s.imu_raw((double)r.t * 1e-6, r.w, r.a);
        }
        a.vision.drain(&a.vread);
        for (const ArVision::Reading& r : a.vread) a.s.travel(r.t1, r.t2, r.dir, r.used, r.parallax90_deg);
    }

    // The flight controller's answers that came since the last frame.
    uint64_t us[MspOsd::kTelemGroups];
    const MspTelemState m = msp_osd.polled(us);
    auto came = [&](unsigned g) {
        const int i = bit(g);
        if (!us[i] || us[i] == a.fed[i]) return false;
        a.fed[i] = us[i];
        return true;
    };
    if (came(MspTelem::G_ATT) && m.have_att)
        a.s.fc_attitude(at(us[bit(MspTelem::G_ATT)]), m.roll_deg, m.pitch_deg, m.heading_deg);
    if (came(MspTelem::G_GPS) && m.have_gps)   // Betaflight's fix byte is a flag: anything but 0 is a fix
    {
        a.s.gps(at(us[bit(MspTelem::G_GPS)]), m.lat, m.lon, m.fix ? 2 : 0, m.sats, m.gps_speed_kmh / 3.6, m.course_deg);
        if (m.fix && m.sats >= 6) a.s.gps_alt(at(us[bit(MspTelem::G_GPS)]), m.gps_alt_m);
    }
    // The flight controller's IMU, recorded (on the picture's clock as the rest).
    msp_osd.take_fc_imu(&a.fcq);
    // The same answers as the air unit stamped them, from the video's SEI (its clock).
    base::fc_answers_take(&a.seiq);
    // Always fed: Betaflight's accelerometer among them is the Kalman filter's velocity
    // (Session::fc_answer records them only while recording).
    if (air) for (const base::FcAnswer& q : a.seiq) a.s.fc_answer((double)q.t_us * 1e-6, q.cmd, q.p, q.n);
    if (a.rec) for (const MspOsd::FcImuAnswer& q : a.fcq) a.s.fc_imu(at(q.us), q.acc, q.gyro);
    // Armed or not, and a compass or not, before the height they change.
    if (m.have_arm) a.s.set_armed(t, m.armed);
    if (m.have_sensors) a.s.set_compass(t, m.compass);
    if (came(MspTelem::G_ALT) && m.have_alt)
        a.s.height(at(us[bit(MspTelem::G_ALT)]), m.alt_m, m.vario_ms);
    if (a.rec && now - a.rec_flush_us > 1000000) {   // a second lost at most if the power goes
        std::fflush(a.rec);
        a.rec_flush_us = now;
    }

    // Arriving with no course out: one near here, said once.
    if (!a.noticed && m.have_gps && m.fix && m.sats >= 6 && a.s.course_id().empty() && !a.s.recording()) {
        a.noticed = true;
        const std::vector<ar::CourseInfo> near = a.s.library().nearby(m.lat, m.lon, 300);
        if (!near.empty()) a.s.notify("course nearby: " + near[0].name, t);
    }

    // The pilot's switches: what they did since the last frame.
    auto run = [&](const char* cmd) {
        std::string reply;
        a.s.command(t, cmd, &reply);
        ar_reply_ = upper(reply);
    };
    const uint64_t modes_us = us[bit(MspTelem::G_MODES)];
    if (!m.have_user || !modes_us || now - modes_us > 2000000) {
        a.user_known = false;   // seen again, they are taken as they are then: no press
    } else if (!a.user_known) {
        a.user_known = true;
        a.user1 = m.user1;
        a.user1_held = m.user1;
    } else {
        if (m.user1 && !a.user1) {
            a.user1_down_us = now;
            a.user1_held = false;
        }
        if (m.user1 && !a.user1_held && now - a.user1_down_us >= 2000000) {
            a.user1_held = true;   // held: the course is finished, once
            run("finish");
        }
        if (!m.user1 && a.user1 && !a.user1_held) run("drop");
        a.user1 = m.user1;
    }

    // The scene, in the theme's colours.
    const HudTheme& th = hud_theme_current();
    ar::Palette pal;
    pal.next = rgb(th.accent);
    pal.after = rgb(th.data);
    pal.other = rgb(th.quiet);
    pal.ground = rgb(th.ground);
    pal.text = rgb(th.text);
    a.s.set_look(pal, true, true, true);
    a.s.set_add_alpha(a.glow_alpha);
    // Drawn for the picture this frame will go up with, not the one shown now (HudLead).
    double lead = 0;
    if (air && !stale) {
        uint64_t gen = 0, cap = 0;
        if (dev->hud_with_picture(&gen, &cap)) a.lead.lit(gen, (double)cap * 1e-6);
        a.lead.drawn(dev->last_osd_gen() + 1, t);
        lead = a.lead.lead();
        if (now - a.lead_log_us > 10000000) {
            a.lead_log_us = now;
            printf("ar: the HUD goes up with pictures %.1f ms after the one it is drawn for\n", lead * 1e3);
        }
    }
    a.s.frame(t + lead, &a.scene);
    // ar_test_patches: four squares in a row, two thirds down the picture (see the setting).
    if (a.patches) {
        const float s = a.lens_h * 0.11f, y0 = a.lens_h * 0.6f, gap = s * 0.5f;
        const float x0 = a.lens_w * 0.5f - 2 * s - 1.5f * gap;
        const float al[4] = { 0.0f, 0.5f, 1.0f, 0.0f };
        for (int k = 0; k < 4; k++) {
            const float* c = k == 3 ? th.data : th.accent;
            const float x = x0 + k * (s + gap);
            const float q[6][2] = { { x, y0 }, { x + s, y0 }, { x + s, y0 + s }, { x, y0 }, { x + s, y0 + s }, { x, y0 + s } };
            for (const auto& v : q) a.scene.mesh.vertex(v[0], v[1], c[0], c[1], c[2], al[k]);
        }
    }

    // Onto the screen: the picture's pixels into picture_rect.
    const int W = f.screen_w, H = f.screen_h;
    int px, py, pw, ph;
    dev->picture_rect(W, H, px, py, pw, ph);
    const float top = (float)(H - py - ph);
    const float sx = (float)pw / (float)a.lens_w, sy = (float)ph / (float)a.lens_h;
    px_begin(W, H, 0, 0, 1.0f, 1.0f);
    const std::vector<float>& v = a.scene.mesh.v;
    a.buf.resize(v.size());
    for (size_t i = 0; i + 6 <= v.size(); i += 6) {
        a.buf[i] = (float)px + v[i] * sx;
        a.buf[i + 1] = (float)H - (top + v[i + 1] * sy);   // GL's y, up
        a.buf[i + 2] = v[i + 2];
        a.buf[i + 3] = v[i + 3];
        a.buf[i + 4] = v[i + 4];
        a.buf[i + 5] = v[i + 5];
    }
    if (!a.buf.empty()) canvas_->triangles(a.buf.data(), (int)(a.buf.size() / 6), px_mvp_);

    // The next two gates' numbers, on plates of the theme's ground.
    for (const ar::Plate& p : a.scene.plates) {
        const float x = (float)px + p.x * sx, y = top + p.y * sy, s = p.size * sy;
        const float c[3] = { p.colour.r, p.colour.g, p.colour.b };
        px_fill(x - s * 0.5f, y - s * 0.5f, s, s, th.ground, 0.78f * p.alpha);
        px_text(std::to_string(p.number).c_str(), x, y + s * 0.3f, s * 0.8f, 1, c, p.alpha);
    }

    if (a.patches) {
        const float s = a.lens_h * 0.11f, y0 = a.lens_h * 0.6f, gap = s * 0.5f;
        const float x0 = a.lens_w * 0.5f - 2 * s - 1.5f * gap;
        for (int k = 0; k < 4; k++) {
            const std::string n = std::to_string(k + 1);
            px_text(n.c_str(), (float)px + (x0 + k * (s + gap) + s / 2) * sx, top + (y0 + s * 1.45f) * sy, 40.0f * sy, 1, th.text, 1.0f);
        }
    }

    // The race, top centre under the strip: the lap and its time with how it goes against
    // the best (green ahead, amber behind - fixed colours, as the canopy's warnings), then
    // the course, the best, the next gate and how far.
    const ar::RaceText& r = a.scene.race;
    const float u = (float)ph / 1080.0f * f.s;
    const float cx = (float)px + pw * 0.5f;
    if (r.show && !r.summary.show) {
        static const float kAhead[3] = { 0.35f, 1.0f, 0.45f }, kBehind[3] = { 1.0f, 0.72f, 0.15f };
        char lap[48], sub[128], delta[16] = "";
        if (r.recording) {
            std::snprintf(lap, sizeof(lap), "RECORDING");
            std::snprintf(sub, sizeof(sub), "%d %s    HOLD TO FINISH", r.gates, r.gates == 1 ? "GATE" : "GATES");
        } else {
            if (r.in_lap) std::snprintf(lap, sizeof(lap), "LAP %d   %s", r.lap, ar::format_time(r.lap_s).c_str());
            else std::snprintf(lap, sizeof(lap), "GATE 1 TO START");
            if (r.in_lap && r.has_delta)   // U+2212 minus
                std::snprintf(delta, sizeof(delta), "%s%.2f", r.delta_s < 0 ? "\xE2\x88\x92" : "+", std::fabs(r.delta_s));
            const std::string name = r.course.empty() ? std::string() : upper(r.course) + "    ";
            if (r.dist_m < 0) std::snprintf(sub, sizeof(sub), "%sNO GPS", name.c_str());
            else if (r.no_heading) std::snprintf(sub, sizeof(sub), "%sNO HEADING YET: FLY FORWARD A FEW SECONDS", name.c_str());
            else std::snprintf(sub, sizeof(sub), "%sBEST %s    GATE %d/%d  %.0f M", name.c_str(),
                               r.best_s > 0 ? ar::format_time(r.best_s).c_str() : "--.--", r.gate, r.gates, r.dist_m);
        }
        const float y0 = top + 120.0f * u;
        const float wl = px_text_w(lap, 46.0f * u), wd = delta[0] ? px_text_w(delta, 30.0f * u) + 18.0f * u : 0.0f;
        const float w = std::max(wl + wd, px_text_w(sub, 18.0f * u)) + 64.0f * u;
        px_fill(cx - w * 0.5f, y0, w, 86.0f * u, th.ground, 0.62f);
        px_text(lap, cx - wd * 0.5f, y0 + 48.0f * u, 46.0f * u, 1, th.text, 1.0f);
        if (delta[0])
            px_text(delta, cx - wd * 0.5f + wl * 0.5f + 18.0f * u, y0 + 46.0f * u, 30.0f * u, 0,
                    r.delta_s < 0 ? kAhead : kBehind, 1.0f);
        const bool warn = !r.recording && (r.dist_m < 0 || r.no_heading);
        px_text(sub, cx, y0 + 76.0f * u, 18.0f * u, 1, warn ? kBehind : th.quiet, 0.95f);
    }
    // The lap counter, top right: the lap being flown (or how many are done), a block for
    // each lap of this flight - the best in the accent, as the HUD's meters - and the last.
    if (r.show && !r.recording && !r.summary.show && (r.in_lap || !r.laps.empty())) {
        const float w = 250.0f * u, h = 86.0f * u;
        const float x1 = (float)px + pw - 48.0f * u, x0 = x1 - w, y0 = top + 120.0f * u;
        px_fill(x0, y0, w, h, th.ground, 0.62f);
        px_fill(x0 + 14.0f * u, y0, w - 28.0f * u, 3.0f * u, th.accent, 0.9f);
        char b[32];
        px_text("LAP", x0 + 22.0f * u, y0 + 30.0f * u, 18.0f * u, 0, th.quiet, 0.95f);
        std::snprintf(b, sizeof(b), "%d", r.in_lap ? r.lap : (int)r.laps.size());
        px_text(b, x0 + 22.0f * u, y0 + 76.0f * u, 50.0f * u, 0, th.text, 1.0f);
        const int n = (int)r.laps.size();
        if (n) {
            std::snprintf(b, sizeof(b), "%d DONE", n);
            px_text(b, x1 - 22.0f * u, y0 + 30.0f * u, 18.0f * u, 2, th.quiet, 0.95f);
            const int best = (int)(std::min_element(r.laps.begin(), r.laps.end()) - r.laps.begin());
            const int shown = std::min(n, 10);
            const float bw = 12.0f * u, gap = 4.0f * u;
            for (int k = 0; k < shown; k++) {
                const int i = n - shown + k;
                const float bx = x1 - 22.0f * u - (shown - k) * (bw + gap) + gap;
                px_fill(bx, y0 + 42.0f * u, bw, 12.0f * u, i == best ? th.accent : th.quiet, i == best ? 1.0f : 0.7f);
            }
            std::snprintf(b, sizeof(b), "LAST %s", ar::format_time(r.laps.back()).c_str());
            px_text(b, x1 - 22.0f * u, y0 + 76.0f * u, 18.0f * u, 2, th.text, 0.95f);
        }
    }

    // Landed: the flight's race on a card - under the tricks' card when that one is up, at
    // the top while Betaflight's STATS page is - the best lap (NEW BEST if it beat the
    // course's before this flight), the laps, the average, the last, the time in all, and a
    // bar for each lap, as long as it took (the best in the accent).
    if (r.summary.show) {
        const ar::RaceText::Summary& m = r.summary;
        const float sn = (float)m.since;
        auto ramp = [](float x) { return x < 0 ? 0.0f : x > 1 ? 1.0f : x; };
        const float al = ramp(sn / 0.25f) * ramp(((float)ar::Session::kSummaryS - sn) / 0.6f);
        const float cw = 1180.0f * u, ch = 196.0f * u;
        const float x0 = cx - cw / 2;
        const bool stats = msp_osd.stats_page();
        const motion::TrickView tv = motion::Tricks::get().view((int64_t)get_time_ms());
        const bool tcard = motion::Tricks::get().mode() != motion::Tricks::kOff && tv.on && tv.summary;
        const float tricks_y = stats ? top + 34.0f * u : top + ph * 0.30f - 75.0f * u;
        const float y0 = tcard ? tricks_y + 150.0f * u + 18.0f * u : stats ? top + 34.0f * u : top + ph * 0.30f - ch / 2;
        px_fill(x0, y0, cw, ch, th.ground, 0.82f * al);
        px_frame(x0, y0, cw, ch, std::max(1.0f, 3.0f * u), th.accent, 0.55f * al);
        px_fill(x0 + 20.0f * u, y0, cw - 40.0f * u, 4.0f * u, th.accent, al);
        char b[96];
        std::snprintf(b, sizeof(b), "RACE%s%s", m.course.empty() ? "" : "  \xC2\xB7  ", upper(m.course).c_str());
        px_text(b, x0 + 40.0f * u, y0 + 52.0f * u, 22.0f * u, 0, th.quiet, al);
        px_text("BEST LAP", x0 + 40.0f * u, y0 + 84.0f * u, 18.0f * u, 0, th.quiet, al);
        px_text_fx(ar::format_time(m.best).c_str(), x0 + 40.0f * u, y0 + 160.0f * u, 74.0f * u, 0, th.text, al,
                   th.accent, m.new_best ? ramp((sn - 0.8f) / 0.3f) : 0.0f);
        if (m.new_best && m.before > 0 && sn > 0.8f) {
            const float ba = al * ramp((sn - 0.8f) / 0.2f);
            px_fill(x0 + 330.0f * u, y0 + 104.0f * u, 168.0f * u, 46.0f * u, th.accent, ba);
            static const float kInk[3] = { 0.02f, 0.05f, 0.08f };
            px_text("NEW BEST", x0 + 414.0f * u, y0 + 136.0f * u, 24.0f * u, 1, kInk, ba);
        } else if (m.before > 0) {
            std::snprintf(b, sizeof(b), "BEST BEFORE %s", ar::format_time(m.before).c_str());
            px_text(b, x0 + 330.0f * u, y0 + 136.0f * u, 20.0f * u, 0, th.quiet, al * ramp((sn - 0.8f) / 0.2f));
        }
        // The figures, one after the other.
        const float fx = x0 + 560.0f * u;
        const char* label[4] = { "LAPS", "AVERAGE", "LAST", "TOTAL" };
        std::string val[4] = { std::to_string(m.laps.size()), ar::format_time(m.avg), ar::format_time(m.last),
                               ar::format_time(m.total) };
        for (int k = 0; k < 4; k++) {
            const float fa = al * ramp((sn - 0.35f - 0.18f * k) / 0.3f);
            px_text(label[k], fx + 150.0f * u * k, y0 + 52.0f * u, 19.0f * u, 0, th.quiet, fa);
            px_text_fx(val[k].c_str(), fx + 150.0f * u * k, y0 + 96.0f * u, 32.0f * u, 0, th.text, fa);
        }
        // The laps as bars, from the bottom up, as long as each took against the slowest.
        const int n = (int)m.laps.size(), shown = std::min(n, 24);
        if (shown > 0) {
            double hi = 0, lo = 1e9;
            for (double l : m.laps) { hi = std::max(hi, l); lo = std::min(lo, l); }
            const int best = (int)(std::min_element(m.laps.begin(), m.laps.end()) - m.laps.begin());
            const float area = cw - (fx - x0) - 40.0f * u, gap = 6.0f * u;
            const float bw = std::min(34.0f * u, area / shown - gap), base = y0 + ch - 22.0f * u, full = 60.0f * u;
            for (int k = 0; k < shown; k++) {
                const int i = n - shown + k;
                const float rise = ramp((sn - 1.0f - 0.05f * k) / 0.25f);
                const double f0 = hi > lo ? 0.35 + 0.65 * (m.laps[i] - lo * 0.9) / (hi - lo * 0.9) : 1.0;
                const float bh = (float)std::min(1.0, f0) * full * rise;
                px_fill(fx + k * (bw + gap), base - bh, bw, bh, i == best ? th.accent : th.data, (i == best ? 1.0f : 0.75f) * al);
            }
        }
        // (moving: the wake at the end, after ar_mu_ is let go, keeps it drawn)
    }

    // A lap's time, or what a switch or the menu just did: with or without a course.
    if (!r.flash.empty())
        px_text(upper(r.flash).c_str(), cx, top + ph * 0.34f, (r.flash.size() > 18 ? 40.0f : 60.0f) * u, 1,
                r.flash_best ? th.accent : th.text, 1.0f);
    px_flush();
    canvas_->set_transform(f.mvp_hud_c);   // as draw_shade left it, for what draws next
    canvas_->set_fade(1.0f);
    // Gates on the live picture: a frame for every picture, else they stand still on every
    // other one at 100 Hz (the 12-10 21:27 flight: drawn 60 times a second, they shook).
    const bool every_picture = air && !a.scene.mesh.v.empty();
    l.unlock();
    if (every_picture) {
        ar_flips_.store(true, std::memory_order_relaxed);
        phase_lock_.store(true, std::memory_order_relaxed);
    }
    signal_render(prof::kWakeAnim);        // its rings and racing line move
}

// ---- HUD > AR Courses: the page ----------------------------------------------------
//
// What to race, before taking off: record a new course (then USER1 drops the gates), the
// courses near here - within 2 km, nearest first, by the GPS - to race, the one out put
// away. Left twice on a course deletes it. Picking anything closes the menu, to fly.

void OSD::arp_open() {
    arp_open_ = true;
    arp_sel_ = 0;
    arp_confirm_.clear();
    arp_refresh();
    printf("menu: AR courses open\n");
}

// Under osd_mutex.
void OSD::arp_refresh() {
    uint64_t us[MspOsd::kTelemGroups];
    const MspTelemState m = msp_osd.polled(us);
    const uint64_t gps_us = us[bit(MspTelem::G_GPS)];
    const bool fix = m.have_gps && m.fix && m.sats >= 6 && gps_us && get_time_us() - gps_us < 4000000;
    std::vector<ArRow> rows;
    {
        std::lock_guard<std::mutex> l(ar_mu_);
        ensure(ar_, settings_);
        const ar::Session& s = ar_->s;
        char d[128];
        if (s.recording()) {
            const int n = (int)s.gates().size();
            std::snprintf(d, sizeof(d), "%d %s SO FAR", n, n == 1 ? "GATE" : "GATES");
            rows.push_back({ ArRow::kFinish, "", "FINISH COURSE", d, false });
            rows.push_back({ ArRow::kCancel, "", "CANCEL RECORDING", "BACK TO THE COURSE BEFORE", false });
        } else {
            rows.push_back({ ArRow::kRecord, "", "RECORD NEW COURSE", "USER1: A GATE WHERE YOU ARE, HELD: FINISH", false });
            if (!s.course_id().empty())
                rows.push_back({ ArRow::kNone, "", "PUT AWAY " + upper(s.course_name()), "NO GATES IN THE PICTURE", false });
        }
        const std::vector<ar::CourseInfo> courses = fix ? s.library().nearby(m.lat, m.lon, 2000) : s.library().list();
        arp_title_ = fix ? "COURSES WITHIN 2 KM, NEAREST FIRST" : "NO GPS FIX YET: EVERY COURSE";
        for (const ar::CourseInfo& c : courses) {
            const std::string best = c.best_s > 0 ? "  BEST " + ar::format_time(c.best_s) : std::string();
            if (c.dist_m >= 0) std::snprintf(d, sizeof(d), "%d GATES  %.0f M LAP  %.0f M AWAY%s", c.gates, c.length_m, c.dist_m, best.c_str());
            else std::snprintf(d, sizeof(d), "%d GATES  %.0f M LAP%s", c.gates, c.length_m, best.c_str());
            rows.push_back({ ArRow::kCourse, c.id, upper(c.name), d, c.id == s.course_id() });
        }
        if (courses.empty()) rows.push_back({ ArRow::kNote, "", fix ? "NO COURSE NEAR HERE" : "NO COURSE YET", "", false });
    }
    arp_rows_ = rows;
    if (arp_sel_ >= (int)arp_rows_.size()) arp_sel_ = (int)arp_rows_.size() - 1;
    while (arp_sel_ > 0 && arp_rows_[arp_sel_].kind == ArRow::kNote) arp_sel_--;
}

// Under osd_mutex. Up and down choose; Enter does it; Left twice deletes a course; Back,
// or the menu key, leaves the page. The radio's sticks come as the arrow keys.
void OSD::arp_key(int key) {
    const bool up = key == 'w' || key == 'W' || key == KEY_UP || key == 0x101;
    const bool down = key == 's' || key == 'S' || key == KEY_DOWN || key == 0x102;
    const bool left = key == 'a' || key == 'A' || key == KEY_LEFT || key == 0x104;
    const bool enter = key == 13 || key == '\n';
    if (key == kKeyBack || key == 27 || key == 'm' || key == 'M') {
        arp_open_ = false;
        return;
    }
    const int n = (int)arp_rows_.size();
    if (!n) return;
    if (up || down) {
        arp_confirm_.clear();
        for (int k = 1; k <= n; k++) {
            const int i = (arp_sel_ + (up ? -k : k) % n + n * 2) % n;
            if (arp_rows_[i].kind != ArRow::kNote) { arp_sel_ = i; break; }
        }
        return;
    }
    const ArRow row = arp_rows_[std::max(0, std::min(n - 1, arp_sel_))];
    if (row.kind == ArRow::kCourse && (left || (enter && arp_confirm_ == row.id))) {
        if (arp_confirm_ != row.id) { arp_confirm_ = row.id; return; }   // the first Left: asked
        arp_confirm_.clear();
        ar_command(("delete " + row.id).c_str());
        arp_refresh();
        return;
    }
    arp_confirm_.clear();
    if (!enter) return;
    switch (row.kind) {
    case ArRow::kRecord: ar_command("record"); break;
    case ArRow::kFinish: ar_command("finish"); break;
    case ArRow::kCancel: ar_command("cancel"); break;
    case ArRow::kNone:   ar_command("none"); break;
    case ArRow::kCourse: ar_command(("select " + row.id).c_str()); break;
    case ArRow::kNote:   return;
    }
    // Done: out of the menu, to fly. AR Gates comes on with it.
    if (!ar_gates_) {
        ar_gates_ = true;
        settings_.set(hud::setting::ar_gates, true);
    }
    arp_open_ = false;
    menu_open = false;
}

void OSD::draw_ar_page(int W, int H, float x0, float y0, float pw, float ph, float t) {
    pthread_mutex_lock(&osd_mutex);
    const std::vector<ArRow> rows = arp_rows_;
    const int sel = arp_sel_;
    const std::string title = arp_title_, confirm = arp_confirm_;
    pthread_mutex_unlock(&osd_mutex);

    const HudTheme& th = hud_theme_current();
    static const float kAmber[3] = { 1.0f, 0.72f, 0.15f };
    const float u = ph / 1080.0f * std::clamp(osd_vars.ui_scale, 0.5f, 2.0f);
    px_begin_xf(W, H, PxXf(), 1.0f);
    px_fill(x0, y0, pw, ph, th.ground, 0.55f * t);   // the picture, dimmed under the page
    const float w = std::min(pw - 80.0f * u, 1100.0f * u), x = x0 + (pw - w) * 0.5f;
    const float row_h = 74.0f * u, head = 150.0f * u, foot = 60.0f * u;
    const int shown = std::max(1, (int)((ph - 160.0f * u - head - foot) / row_h));
    const int n = (int)rows.size();
    const int first = std::max(0, std::min(sel - shown / 2, n - shown));
    const float h = head + std::min(n, shown) * row_h + foot;
    const float y = y0 + (ph - h) * 0.5f;
    px_fill(x, y, w, h, th.ground, 0.9f * t);
    px_fill(x, y, w, 4.0f * u, th.accent, t);
    px_text("AR COURSES", x + 40.0f * u, y + 72.0f * u, 44.0f * u, 0, th.text, t);
    px_text(title.c_str(), x + 40.0f * u, y + 112.0f * u, 20.0f * u, 0, th.quiet, t);
    for (int i = first; i < n && i < first + shown; i++) {
        const ArRow& r = rows[i];
        const float ry = y + head + (i - first) * row_h;
        const bool on = i == sel && r.kind != ArRow::kNote;
        if (on) {
            px_fill(x + 24.0f * u, ry + 4.0f * u, w - 48.0f * u, row_h - 8.0f * u, th.accent, 0.14f * t);
            px_fill(x + 24.0f * u, ry + 4.0f * u, 6.0f * u, row_h - 8.0f * u, th.accent, t);
        }
        const float* c = r.kind == ArRow::kNote ? th.quiet : on ? th.accent : th.text;
        px_text(r.label.c_str(), x + 52.0f * u, ry + 34.0f * u, 28.0f * u, 0, c, t);
        const bool asking = r.kind == ArRow::kCourse && confirm == r.id;
        const std::string detail = asking ? "LEFT AGAIN TO DELETE" : r.detail;
        px_text(detail.c_str(), x + 52.0f * u, ry + 62.0f * u, 18.0f * u, 0, asking ? kAmber : th.quiet, t);
        if (r.current) px_text("RACING", x + w - 52.0f * u, ry + 34.0f * u, 20.0f * u, 2, th.data, t);
    }
    px_text("UP / DOWN  CHOOSE     ENTER  GO     LEFT TWICE  DELETE     BACK  LEAVE",
            x + w * 0.5f, y + h - 24.0f * u, 16.0f * u, 1, th.quiet, t);
    px_flush();
}
