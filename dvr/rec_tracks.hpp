#pragma once
// The unified recording's data tracks (docs: fpvOS "kestrel-mp4-format",
// unified recording draft v1), what goes into them - no file I/O here:
//
//   track 2  'meta'/'gpmd'  GPMF gyro + accelerometer, one sample per second
//            of video, from the air unit's IMU SEI (kestrel-air-IMU1), which
//            leaves the pictures (strip_imu_sei);
//   track 4  'meta'/'mett'  application/vnd.fpvos.meta+json: a header at
//            t = 0, then the readings that changed and the FC's raw MSP
//            responses, at most 10 samples a second.
//
// All times are on the MP4's timeline, 90 kHz, the first picture at 0.
// dvr/camera_track.cpp drives these for both receivers' recorders.
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace media { struct TelemetrySample; }

namespace dvr::rec {

constexpr const char kImuUuid[17] = "kestrel-air-IMU1";
constexpr const char kMetaMime[] = "application/vnd.fpvos.meta+json";
constexpr const char kOverlayMime[] = "application/vnd.fpvos.overlay";
constexpr int kGyroScal = 939;    // GYRO int16 / 939 = rad/s (the air unit's 16.4 LSB per deg/s fits)
constexpr int kAccelScal = 104;   // ACCL int16 / 104 = m/s^2 (+-32 g fits)

// One kestrel-air-IMU1 message (radio/air_imu.hpp has its layout).
struct ImuMsg {
    uint64_t pts_us = 0;         // the picture's capture time, air clock
    uint64_t t0_us = 0;          // its first sample's time, air clock
    double gyro_lsb = 0;         // LSB per deg/s
    double accel_lsb = 0;        // LSB per g
    struct Sample { uint16_t dt_us; int16_t g[3], a[3]; };
    std::vector<Sample> s;
};

// The IMU messages of one SEI NAL (2-byte header first, no start code);
// false if it holds none (another SEI, or one this does not know).
bool parse_imu_sei(const uint8_t* nal, size_t len, std::vector<ImuMsg>& out);

// An access unit (Annex-B) without its kestrel-air-IMU1 SEI NALs, which are
// parsed into msgs; every other NAL unit stays, in order. false: none was
// there (out is left empty - use the input as it is).
bool strip_imu_sei(const uint8_t* au, size_t n, std::vector<uint8_t>& out, std::vector<ImuMsg>& msgs);
// The same where the IMU SEI is the access unit's last NAL unit(s) - as the
// receiver's own recordings append it (dvr/strips_recording) - without a copy:
// n is cut to the picture before it. False (n untouched) when the last NAL
// unit is not one: strip_imu_sei then looks through the whole of it.
bool strip_trailing_imu_sei(const uint8_t* au, size_t& n, std::vector<ImuMsg>& msgs);

// One GPMF payload (DEVC: DVID, DVNM, a gyro STRM and an accel STRM), as the
// format and docs-notes/ref/kestrel_remux.py's gpmf_sample write it.
std::vector<uint8_t> gpmf_sample(uint64_t stmp_us, uint32_t tsmp_g, uint32_t tsmp_a,
                                 const std::vector<std::array<int16_t, 3>>& gyro,
                                 const std::vector<std::array<int16_t, 3>>& accel);

// Track 2: the IMU samples on the MP4's timeline, in the camera's axes
// (OpenCV: x right, y down, z forward - motion/imu_stream.cpp's turn of the
// chip's, and with camera angle 180 x and y turned too), raw (bias kept).
// The air clock goes to the MP4 time by a least-squares line through
// (capture pts, picture's MP4 time), fitted again every second over the last
// ~10 s: the receiver's arrival jitter does not move the samples.
class GyroTrack {
public:
    void set_camera_angle(int deg) { angle_ = deg == 180 ? 180 : 0; }
    int camera_angle() const { return angle_; }
    // A picture at MP4 time pic_t (90 kHz) and the IMU messages it brought.
    void add(const std::vector<ImuMsg>& msgs, uint64_t pic_t);
    // The next whole second's sample, once the video is half a second past
    // its end (late samples have come): its payload, start and duration.
    // final: the video ends at video_t - what is left, up to there.
    bool take(uint64_t video_t, bool final, std::vector<uint8_t>& out, uint64_t& start, int& dur);
    bool any() const { return seen_; }    // an IMU message came
    uint64_t samples() const { return tsmp_; }
    // The fit in use: MP4 us = offset + scale * air us.
    double scale() const { return b_; }
    double offset_us() const { return a_ - b_ * x0_; }
    void reset();
private:
    void refit();
    double map_us(uint64_t t_air) const;
    struct Raw { uint64_t t_air; double g[3], a[3]; };
    int angle_ = 0;
    bool seen_ = false;
    std::deque<std::pair<uint64_t, double>> pairs_;   // (capture pts, picture MP4 us)
    std::vector<Raw> pending_;                         // not in a sample yet
    double a_ = 0, b_ = 1, x0_ = 0;
    bool fit_ = false;
    double refit_at_us_ = 0;
    uint64_t next_start_ = 0;     // 90 kHz: the next sample's start
    uint64_t tsmp_ = 0;
};

// Track 4: change-only JSON readings. The header is sample 0; then, at most
// every 100 ms, the readings that changed since the last sample ("key":
// value, "text":{...}) and "msp": [[t_us, cmd, "hex"], ...], the FC's raw MSP
// responses since then (t_us on the MP4 timeline).
class MetaJson {
public:
    static constexpr uint64_t kMinGap = 9000;   // 100 ms at 90 kHz
    // A snapshot of the readings at MP4 time t (TelemetrySample: values,
    // text). imu.* and motion.* stay out (the gyro track has the IMU).
    void readings(uint64_t t, const media::TelemetrySample& s);
    // The same from plain maps (tests, other sources).
    void readings(uint64_t t, const std::map<std::string, double>& values,
                  const std::map<std::string, std::string>& text);
    void msp(uint64_t t_us, uint16_t cmd, const uint8_t* p, size_t n);
    // A sample due before MP4 time now (readings at its own time are in
    // it): its JSON and its time - no later than
    // limit (the video's end, at close), however soon after the last.
    bool take(uint64_t now, std::string& out, uint64_t& t, uint64_t limit = UINT64_MAX);
    uint64_t msp_dropped() const { return msp_dropped_; }
    // The header went in at 0: the first readings come 100 ms on at the soonest.
    void header_written() { emitted_ = true; last_emit_ = 0; }
    void reset();
private:
    std::map<std::string, double> values_;
    std::map<std::string, std::string> text_;
    std::map<std::string, double> changed_values_;
    std::map<std::string, std::string> changed_text_;
    std::string msp_;            // the "msp" array's entries, comma-separated
    size_t msp_n_ = 0;
    uint64_t msp_dropped_ = 0;
    bool pending_ = false;
    uint64_t first_change_ = 0;
    uint64_t last_emit_ = 0;
    bool emitted_ = false;
};

}  // namespace dvr::rec
