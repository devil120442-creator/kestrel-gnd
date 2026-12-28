#ifndef MSP_OSD_HPP
#define MSP_OSD_HPP

#include <atomic>
#include <cstdint>
#include "system/flight_telemetry.hpp"
#include "system/stick_sample.hpp"
#include <vector>
#include <mutex>
#include "utils/math_utils.hpp"
#include <functional>
#include "msp/msp_telem.hpp"
#include "motion/cam_tilt.hpp"

// MSP DisplayPort Commands (0-based index in payload[0])
#define MSP_DP_HEARTBEAT 0
#define MSP_DP_RELEASE 1
#define MSP_DP_CLEAR_SCREEN 2
#define MSP_DP_WRITE_STRING 3
#define MSP_DP_DRAW_SCREEN 4
#define MSP_DP_SET_OPTIONS 5

// Values scraped back out of the DisplayPort character grid.
//
// We are receive-only on the telemetry socket - we tee off it and never
// transmit - so MSP_ALTITUDE, MSP_ANALOG and friends cannot be requested.
// Everything the HUD wants from the flight controller therefore has to be
// read out of the glyphs Betaflight already drew, which means a value only
// exists here if the pilot has that element enabled in their OSD.
// `have_*` false is the normal state, not an error: the HUD leaves the slot
// empty rather than printing a zero that looks like a measurement.


struct MspOsdCmd {
    uint8_t cmd;
    std::vector<uint8_t> payload;
};

class MspOsd {
    private:
        std::mutex mtx;
        std::function<void(uint16_t, const uint8_t*, size_t)> frame_tap_;
        
        // Parsing State
        int state = 0;
        uint8_t flags;
        uint16_t function;
        uint16_t payload_size;
        std::vector<uint8_t> payload_buf;
        uint8_t crc;
        // The frame being parsed, from its '$': looked at again from the
        // byte after it when it turns out bad (parse_byte).
        std::vector<uint8_t> raw_;
        bool step(uint8_t b);   // one byte through the parser; true: its frame is bad
        
        bool is_v2 = false;
        uint8_t checksum_v1 = 0;
        
        // Canvas State
        // 30x16 or 50x18 or 60x22 ?
        // Standard HD is usually 50x18 or 60x22.
        // We will store the characters and attributes in a grid.
        struct Cell {
            uint16_t char_idx; // 0-511
            uint8_t attr; // Blink, Invert, etc?
        };
        
        static const int GRID_W = 53;
        static const int GRID_H = 20;
        Cell grid[GRID_H][GRID_W];
        Cell pending_grid[GRID_H][GRID_W]; // Back buffer for Double Buffering
        // Which element each cell of grid belongs to (BfTelem::Elem, 0 = none), as the
        // last scrape found them: what draw_region can leave out.
        uint8_t elem_[GRID_H][GRID_W];
        
        // Double buffer?
        // MSP_DP_DRAW_SCREEN commits changes.
        
        // Bumped whenever something the HUD shows from the FC changes: the
        // character grid, arm state, pack voltage or current at display
        // resolution. The OSD loop redraws on a new version and not on every
        // MSP packet - the FC resends an unchanged screen continuously.
        std::atomic<uint32_t> content_ver_{0};
        // Cells Betaflight sent with its blink attribute (MSP DisplayPort attr
        // bit 6, 0x40): it leaves the blinking to the display, so they are
        // drawn only in the on half of a 400 ms cycle, as Betaflight's own.
        std::atomic<bool> has_blink_{false};
        bool hud_moving_ = false;   // spring not yet settled (update_physics)
        std::atomic<bool> motion_wanted_{false};   // reactive HUD on: attitude is news
        std::atomic<bool> stats_page_{false};      // Betaflight's post-flight STATS page is up
        std::atomic<bool> idle_{false};            // the idle screen is up (set_idle): nothing drawn

        // MSP_RAW_IMU (102): kestrel-air polls it 50 times a second when it has no IMU on
        // its camera (fc-imu, the Lite+, the P1 Air). Accelerometer: raw (512 a g, often).
        int16_t raw_acc_x = 0;
        int16_t raw_acc_y = 0;
        int16_t raw_acc_z = 2048;
        // Its gyro, in the firmware's units (fc_gyro_per_dps_), in Betaflight's axes: roll
        // (+ right side down), pitch (+ nose down), yaw (+ nose left), and when it came. The
        // reactive HUD's input when no camera IMU is sending (fc_rate_locked).
        int16_t  fc_gyro_[3] = {0, 0, 0};
        uint64_t fc_gyro_us_ = 0;
        // MSP_FC_VARIANT (2), polled once a second: the firmware's 4 letters ("BTFL", "INAV"),
        // and from them its gyro's units a deg/s (motion::FcImuFeed::gyro_per_dps).
        char     fc_variant_[5] = {0, 0, 0, 0, 0};
        double   fc_gyro_per_dps_ = 16.4;
        bool fc_rate_locked(double w[3]) const;

        // Pitch/roll in degrees, scraped from the FC's own "Pitch Angle" /
        // "Roll Angle" OSD text elements (glyph 0x15 / 0x14, a number reading
        // like "-01.4" immediately after). This is the primary attitude
        // source: DisplayPort crosses this link, MSP_RAW_IMU does not.
        float osd_pitch_deg = 0.0f;
        float osd_roll_deg = 0.0f;
        uint64_t osd_angles_us = 0;

        // Cell/pack voltage and flight mode, recovered the same
        // grid-independent way (scan_osd_values) - merged into get_telem()
        // with the same "structured/robust source wins" priority as
        // msp_analog_us_ below.
        bool raw_have_cell_v_ = false;  float raw_cell_v_ = 0.0f;
        bool raw_have_pack_v_ = false;  float raw_pack_v_ = 0.0f;
        bool raw_have_mode_   = false;  char  raw_mode_[8] = {0};
        uint64_t raw_values_us_ = 0;

        // Spring-damper HUD bounce state variables. bank is a rotation in the
        // view plane (radians), driven by roll - a banking aircraft tilts the
        // HUD rather than sliding it sideways, which reads as yaw.
        float hud_pos_x = 0.0f;
        float hud_pos_y = 0.0f;
        float hud_pos_bank = 0.0f;
        float hud_vel_x = 0.0f;
        float hud_vel_y = 0.0f;
        float hud_vel_bank = 0.0f;
        float reactivity_scale_ = 1.0f;   // set per call from get_hud_offset
        uint64_t last_physics_update_us = 0;

        void update_physics(float dt_sec);

        BfTelem telem;          // whatever the last screen's glyphs yielded
        bool    test_telem_on_ = false;   // test_set_telem()
        bool    test_telem_silent_ = false;   // test_silence_telem()
        BfTelem test_telem_;

        // Values from the structured MSP replies the air unit already polls
        // for. They are kept apart from the scraped ones because they arrive
        // on their own schedule, not with a screen refresh, and get_telem()
        // merges the two - a scrape must not wipe them.
        int      msp_arm_          = -1;
        uint64_t msp_armed_since_  = 0;
        uint64_t msp_status_us_    = 0;
        bool     msp_have_rssi_    = false;  int   msp_rssi_pct_ = 0;
        bool     msp_have_pack_v_  = false;  float msp_pack_v_   = 0.0f;
        bool     msp_have_amps_    = false;  float msp_amps_     = 0.0f;
        uint64_t msp_analog_us_    = 0;
        // The radio's sticks (sticks()): MSP_RC's roll, pitch, yaw, throttle -
        // Betaflight's order, whatever the radio's map; MSP_STATUS' word on its
        // own menu; MSP_MODE_RANGES' on an arm
        // switch, and with the AUX channels on STICK COMMANDS DISABLE.
        int      rc_[4]            = {1500, 1500, 1500, 1500};
        std::vector<uint16_t> aux_;                 // MSP_RC past the sticks
        struct ModeRange { uint8_t aux, start, end; };
        std::vector<ModeRange> commands_off_;       // STICK COMMANDS DISABLE's
        uint64_t rc_us_            = 0;
        bool     fc_menu_          = true;
        bool     arm_switch_       = false;
        uint64_t mode_ranges_us_   = 0;

        // Arm state fell back to watching the flight timer advance when
        // nothing else said; kept for links that carry no MSP_STATUS.
        int      last_timer_s   = -1;
        uint64_t timer_moved_us = 0;
        // Polled values (msp_telem.hpp), each group stamped when it last came.
        MspTelem mt_;
        uint64_t mt_us_[6] = {0, 0, 0, 0, 0, 0};    // by MspTelem::Group, bit 0 first
        uint64_t msp_frame_us_ = 0;
        std::atomic<uint32_t> n_msp_{0}, n_msp_bytes_{0};
        void apply_polled_locked(unsigned groups);
        // The camera's tilt on the airframe, taken each time the aircraft is armed (cam_tilt.hpp).
        CamTilt tilt_;
        bool tilt_save_ = false;
        void scrape_locked();
        void handle_status(const uint8_t* p, size_t n);
        void handle_analog(const uint8_t* p, size_t n);
        void handle_sticks(uint16_t function, const uint8_t* p, size_t n);

    private:
        void clear_internal();
        void note_blink_locked();
        void trace_screen_locked(const char* kind, int seq, int recs, bool complete, size_t size);
        void trace_note(const char* what);
        void write_string_locked(uint8_t row, uint8_t col, const uint8_t* str, size_t len, uint8_t attr = 0);
        float m_scale = 1.0f;
        // Absolute cell size in frustum units. The panel layout and the
        // full-screen canvas need different sizes, so the owner sets it per
        // frame instead of both sides re-deriving it from m_scale.
        float m_cell_w = 0.03375f;
        float m_cell_h = 0.045f;

    public:
        // See content_ver_: changes whenever the HUD has something new to show.
        // Whether attitude changes are worth a redraw (the reactive HUD is
        // showing them). Set by the OSD every frame.
        void set_motion_wanted(bool on) { motion_wanted_ = on; }
        // Also what the camera's IMU says (the reactive HUD's input): any turning is news. Polled
        // here, from the OSD thread's own loop.
        uint32_t content_version();
        // The camera's saved tilt, degrees up (settings), and the tilt to save when arming has changed it.
        void set_cam_tilt(int deg);
        bool take_cam_tilt_to_save(int* deg);
        MspOsd();
        void parse_byte(uint8_t b);
        void parse_bytes(const uint8_t* p, size_t size);
        
        void handle_msp_frame(uint16_t function, const uint8_t* payload, size_t size);
        // Every MSP frame the FC relays, as it is (the recording's raw MSP,
        // the unified recording's JSON track): on the thread that feeds this.
        // Set before the bytes start.
        void set_frame_tap(std::function<void(uint16_t function, const uint8_t* payload, size_t size)> tap) {
            frame_tap_ = std::move(tap);
        }
        BfTelem get_telem();
        // The radio's sticks as of now, and whether they may work the menu.
        StickSample sticks();
        // Tools only (tools/test/hud_shot): get_telem() gives t, stamped now,
        // whatever the flight controller said; nullptr back to its own.
        void test_set_telem(const BfTelem* t);
        // The test telemetry stops arriving: its values stay, last heard now,
        // and age from there as a link's do when it is lost.
        void test_freeze_telem();
        // No flight controller ever heard: get_telem() gives an empty reading
        // (arm unknown, stamp 0) whatever this end's screen scrape still holds
        // from earlier - a tool's scene with no air unit, as after a boot.
        void test_silence_telem();
        // Betaflight's post-flight STATS page is on screen (the HUD keeps its own cards off it).
        bool stats_page() const { return stats_page_.load(std::memory_order_relaxed); }
        // What this end has received and understood, for AIR UNIT > SERIAL: MSP frames
        // and their bytes, and whether one came in the last 3 s.
        struct MspCounts { uint32_t frames = 0, bytes = 0; bool active = false; uint64_t last_us = 0; };   // last_us: the last frame (get_time_us), 0 none yet
        MspCounts msp_counts();
        
        void draw(math::Mat4& projection, math::Mat4& view, std::function<void(float x, float y, const std::vector<uint16_t>& span)> draw_span_cb);
        // hide: BfTelem::Elem bits whose cells are drawn as blank.
        void draw_region(int r_start, int c_start, int r_cnt, int c_cnt, float x, float y, std::function<void(float x, float y, const std::vector<uint16_t>& span)> draw_span_cb, unsigned hide = 0);
        void set_scale(float scale) { m_scale = scale; }
        void set_cell_size(float w, float h) { m_cell_w = w; m_cell_h = h; }
        void get_cell_size(float& w, float& h) { w = m_cell_w; h = m_cell_h; }
        static int grid_w() { return GRID_W; }
        static int grid_h() { return GRID_H; }
        
        // Retrieve dynamic bounce displacement offsets
        // dx/dy are a translation, bank_rad a view-plane rotation (from roll).
        // scale multiplies the whole effect (the HUD > Reactive HUD setting:
        // SMALL/MEDIUM/EXTREME); 1.0 is the tuned default.
        void get_hud_offset(float& dx, float& dy, float& bank_rad, float scale, bool& moving);
        // Drop the HUD back to centre and kill its momentum. For IDLE, where
        // the last attitude is meaningless - the aircraft is gone - and
        // leaving the panels parked at its offset reads as a stuck HUD.
        void reset_hud_motion();
        // Forget the whole screen and every reading taken off it. For a
        // CHANGE OF AIRCRAFT: the air unit only resends a row whose content
        // changed, so without this the previous drone's labels sit there
        // until each one happens to differ on the new one.
        void reset_screen();
        // The idle screen is up (no picture: the background and its wordmark),
        // or no longer. Entering it clears the canvas - both buffers - so the
        // last flight's characters are not laid over it, and do not come back
        // when the picture does before the flight controller has redrawn its
        // screen. While it is up nothing is drawn, even a screen that keeps
        // arriving (the link up, the picture stalled); what arrives is kept
        // and shown once the picture is back. The readings taken off the
        // screen stay (the canopy holds the last ones in IDLE). Called every
        // frame by each UI engine; only a change does anything.
        void set_idle(bool idle);
        bool idle() const { return idle_.load(std::memory_order_relaxed); }
        
        // Helper to update grid
        void write_string(uint8_t row, uint8_t col, const uint8_t* str, size_t len);
        static constexpr uint8_t kAttrBlink = 0x40;
        // Something on the canvas blinks: the HUD has to keep redrawing.
        bool has_blink() const { return has_blink_.load(std::memory_order_relaxed) && !idle(); }
        bool handle_batched_displayport(const uint8_t* payload, size_t size);
        void scan_osd_angles(const uint8_t* payload, size_t size);
        void scan_osd_values(const uint8_t* payload, size_t size);
        void clear();
        void simulate_startup();
};

#endif
