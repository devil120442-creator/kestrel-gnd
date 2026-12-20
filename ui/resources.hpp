#pragma once
// SYSTEM > Debug's figures (its setting still the FPS Counter's key, fps_counter):
// what this receiver is spending, in the top left corner, once a second -
//
//   60 FPS  MAX 4.2 MS
//   CPU 96% 28%  MEM 98/137 MB  DEC 60/s  DROP 0/s  REC 60/s
//
// the UI's rate (ui/frame_rate.hpp), each core busy in turn (two on the
// AR9311s, four on the VRX Pro: an average of them hides the one a real-time
// thread starves on), memory in use (MemTotal - MemAvailable) against all of
// it, and where the receiver counts them, its decoder's pictures and drops a
// second and, while recording, its recording encoder's pictures a second.
// Each core and memory go amber from 75% and red from 90%.
//
// The figures are read here, from /proc, on a thread of its own
// (ResourceMonitor): never on the UI's frame. The decoder's and encoder's
// counts are the receiver's (the AR9311s': hal/video_counts.hpp), handed in
// as a function. No graphics: both engines draw resource_lines() at
// resources_layout's place, the VRX Pro's GLES HUD (hud/hud_strip.cpp) and
// the AR9311s' LVGL one (ui_lvgl/view.cpp).
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kestrel_ui {

// The CPU's time from /proc/stat, in ticks: the whole (0) and core n's (1 + n).
struct CpuTimes {
    static constexpr int kCores = 16;
    unsigned long long busy[kCores + 1] = {}, total[kCores + 1] = {};
    bool seen[kCores + 1] = {};
};
// /proc/stat's "cpu" lines (the rest of it ignored); false without the whole's.
bool parse_proc_stat(const char* text, CpuTimes& out);
// /proc/meminfo's MemTotal and MemAvailable, kB; false without both.
bool parse_meminfo(const char* text, long long& total_kb, long long& avail_kb);

// What the receiver counted since it started; -1: it counts no such thing.
struct VideoCounts {
    long long decoded = -1, dropped = -1;   // its decoder's pictures out, and pictures lost before or in it
    long long encoded = -1;                 // its recording encoder's pictures
};

// One reading. -1: none (not yet two samples, or nothing counts it here).
struct Resources {
    int cpu_pct = -1;               // all the cores together
    std::vector<int> core_pct;      // each core's, in order (empty: none yet)
    int mem_used_mb = -1, mem_total_mb = -1;
    float decoded_ps = -1, dropped_ps = -1, encoded_ps = -1;
    bool operator==(const Resources& o) const {
        return cpu_pct == o.cpu_pct && core_pct == o.core_pct && mem_used_mb == o.mem_used_mb &&
               mem_total_mb == o.mem_total_mb && decoded_ps == o.decoded_ps && dropped_ps == o.dropped_ps &&
               encoded_ps == o.encoded_ps;
    }
    bool operator!=(const Resources& o) const { return !(*this == o); }
};

// Readings from samples: each against the one before it.
class ResourceSampler {
public:
    // From the files' text (the test's), at now_us.
    Resources sample(const char* proc_stat, const char* meminfo, const VideoCounts& video, uint64_t now_us);
    // From /proc.
    Resources read(const VideoCounts& video, uint64_t now_us);
    void reset() { *this = ResourceSampler(); }

private:
    CpuTimes prev_;
    bool have_prev_ = false;
    VideoCounts prev_video_;
    uint64_t prev_us_ = 0;
};

// Samples once a second on its own thread while enabled; started at the
// first enable. latest() is the last reading (all -1 while off).
class ResourceMonitor {
public:
    explicit ResourceMonitor(std::function<VideoCounts()> video = {}) : video_(std::move(video)) {}
    ~ResourceMonitor();
    ResourceMonitor(const ResourceMonitor&) = delete;
    ResourceMonitor& operator=(const ResourceMonitor&) = delete;
    void set_enabled(bool on);
    Resources latest() const;
    // Moves with each reading: a new one to draw.
    uint64_t version() const { return version_.load(std::memory_order_acquire); }

private:
    void run();
    std::function<VideoCounts()> video_;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::thread thread_;
    bool enabled_ = false, quit_ = false;
    Resources latest_;
    std::atomic<uint64_t> version_{0};
};

// 0, 1 (amber) from 75%, 2 (red) from 90%; ui/canopy.hpp's alert_rgb colours them.
inline int percent_alert(int pct) { return pct >= 90 ? 2 : pct >= 75 ? 1 : 0; }

// The readout's words, a line at a time, each line in pieces of one colour
// (alert as percent_alert's), drawn end to end. Line 0: the UI's rate
// (ui_rate, "" none); line 1: the rest. A line with nothing is empty: the
// lines keep their places. The encoder's figure only while recording.
struct ResourcePiece {
    std::string text;
    int alert = 0;
    bool operator==(const ResourcePiece& o) const { return text == o.text && alert == o.alert; }
};
using ResourceLine = std::vector<ResourcePiece>;
std::vector<ResourceLine> resource_lines(const std::string& ui_rate, const Resources& r, bool recording);

// Where both engines draw it, in pixels of a 1080-line screen at UI scale 1
// (scaled with the screen and the scale): the left edge, line 0's baseline,
// the text's size, line to line, and the corner's width (at most the
// screen's): a line wider than it less a margin each side is made smaller.
namespace resources_layout {
constexpr float kLeft = 18.0f, kBaseline = 32.0f, kSize = 20.0f, kLineStep = 26.0f, kWidth = 760.0f;
}

}  // namespace kestrel_ui
