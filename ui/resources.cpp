#include "ui/resources.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include "ui/clock.hpp"

namespace kestrel_ui {

bool parse_proc_stat(const char* text, CpuTimes& out) {
    out = CpuTimes();
    for (const char* line = text; line && *line;) {
        const char* end = std::strchr(line, '\n');
        if (std::strncmp(line, "cpu", 3) != 0) break;   // the cpu lines come first
        if (!end) break;                               // cut short: not a whole line
        int k = 0;   // 0: all of them, 1 + n: core n
        const char* p = line + 3;
        if (*p != ' ') {
            k = 1 + std::atoi(p);
            while (*p && *p != ' ' && *p != '\n') ++p;
        }
        unsigned long long v[8] = {};
        if (k <= CpuTimes::kCores &&
            std::sscanf(p, "%llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
                        &v[6], &v[7]) >= 4) {
            unsigned long long total = 0;
            for (unsigned long long x : v) total += x;
            out.total[k] = total;
            out.busy[k] = total - v[3] - v[4];   // less idle and iowait
            out.seen[k] = true;
        }
        line = end + 1;
    }
    return out.seen[0];
}

bool parse_meminfo(const char* text, long long& total_kb, long long& avail_kb) {
    total_kb = avail_kb = -1;
    for (const char* line = text; line && *line;) {
        long long v;
        if (std::sscanf(line, "MemTotal: %lld", &v) == 1) total_kb = v;
        else if (std::sscanf(line, "MemAvailable: %lld", &v) == 1) avail_kb = v;
        if (total_kb >= 0 && avail_kb >= 0) return true;
        line = std::strchr(line, '\n');
        if (line) ++line;
    }
    return false;
}

Resources ResourceSampler::sample(const char* proc_stat, const char* meminfo, const VideoCounts& video,
                                  uint64_t now_us) {
    Resources r;
    CpuTimes now;
    if (proc_stat && parse_proc_stat(proc_stat, now)) {
        if (have_prev_) {
            auto pct = [&](int k) {
                const unsigned long long t = now.total[k] - prev_.total[k], b = now.busy[k] - prev_.busy[k];
                return t && b <= t ? int(100 * b / t) : 0;
            };
            r.cpu_pct = pct(0);
            for (int k = 1; k <= CpuTimes::kCores; ++k)
                if (now.seen[k] && prev_.seen[k]) r.core_pct.push_back(pct(k));
        }
        prev_ = now;
        have_prev_ = true;
    }
    long long total_kb, avail_kb;
    if (meminfo && parse_meminfo(meminfo, total_kb, avail_kb) && total_kb > 0) {
        r.mem_total_mb = int((total_kb + 512) / 1024);
        r.mem_used_mb = int((total_kb - std::min(avail_kb, total_kb) + 512) / 1024);
    }
    // A count that went back (a counter restarted) gives nothing this once.
    const double s = prev_us_ && now_us > prev_us_ ? (now_us - prev_us_) / 1e6 : 0;
    auto rate = [&](long long cur, long long prev) {
        return s > 0 && cur >= 0 && prev >= 0 && cur >= prev ? float((cur - prev) / s) : -1.0f;
    };
    r.decoded_ps = rate(video.decoded, prev_video_.decoded);
    r.dropped_ps = rate(video.dropped, prev_video_.dropped);
    r.encoded_ps = rate(video.encoded, prev_video_.encoded);
    prev_video_ = video;
    prev_us_ = now_us;
    return r;
}

namespace {
// The file's start, at most size - 1 bytes, in one read ("" when it cannot).
const char* read_start(const char* path, char* buf, size_t size) {
    buf[0] = 0;
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return buf;
    const ssize_t n = ::read(fd, buf, size - 1);
    ::close(fd);
    buf[n > 0 ? n : 0] = 0;
    return buf;
}
}  // namespace

Resources ResourceSampler::read(const VideoCounts& video, uint64_t now_us) {
    // The cpu lines lead /proc/stat (about 80 bytes each); MemAvailable is
    // meminfo's third line.
    char stat[4096], mem[512];
    return sample(read_start("/proc/stat", stat, sizeof(stat)), read_start("/proc/meminfo", mem, sizeof(mem)),
                  video, now_us);
}

ResourceMonitor::~ResourceMonitor() {
    {
        std::lock_guard<std::mutex> lk(m_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void ResourceMonitor::set_enabled(bool on) {
    std::lock_guard<std::mutex> lk(m_);
    if (on == enabled_) return;
    enabled_ = on;
    if (!on) {
        latest_ = Resources();
        version_.fetch_add(1, std::memory_order_release);
    }
    if (on && !thread_.joinable()) thread_ = std::thread([this] { run(); });
    cv_.notify_all();
}

Resources ResourceMonitor::latest() const {
    std::lock_guard<std::mutex> lk(m_);
    return latest_;
}

void ResourceMonitor::run() {
    ResourceSampler sampler;
    std::unique_lock<std::mutex> lk(m_);
    while (!quit_) {
        if (!enabled_) {
            sampler.reset();
            cv_.wait(lk, [&] { return quit_ || enabled_; });
            continue;
        }
        lk.unlock();
        const Resources r = sampler.read(video_ ? video_() : VideoCounts(), monotonic_us());
        lk.lock();
        if (enabled_) {
            latest_ = r;
            version_.fetch_add(1, std::memory_order_release);
        }
        cv_.wait_for(lk, std::chrono::seconds(1), [&] { return quit_ || !enabled_; });
    }
}

std::vector<ResourceLine> resource_lines(const std::string& ui_rate, const Resources& r, bool recording) {
    std::vector<ResourceLine> lines(2);
    if (!ui_rate.empty()) lines[0].push_back({ui_rate, 0});
    auto& l = lines[1];
    char buf[48];
    auto add = [&](int alert) {
        // Two spaces between figures, as the rate's line has.
        l.push_back({(l.empty() ? std::string() : std::string("  ")) + buf, alert});
    };
    if (!r.core_pct.empty()) {
        // "CPU", then each core's figure in its own colour: CPU 96% 28%.
        std::snprintf(buf, sizeof(buf), "CPU");
        add(0);
        for (int pct : r.core_pct) {
            std::snprintf(buf, sizeof(buf), " %d%%", pct);
            l.push_back({buf, percent_alert(pct)});
        }
    } else if (r.cpu_pct >= 0) {   // no line per core: all of it
        std::snprintf(buf, sizeof(buf), "CPU %d%%", r.cpu_pct);
        add(percent_alert(r.cpu_pct));
    }
    if (r.mem_total_mb > 0 && r.mem_used_mb >= 0) {
        std::snprintf(buf, sizeof(buf), "MEM %d/%d MB", r.mem_used_mb, r.mem_total_mb);
        add(percent_alert(int(100LL * r.mem_used_mb / r.mem_total_mb)));
    }
    if (r.decoded_ps >= 0) {
        std::snprintf(buf, sizeof(buf), "DEC %.0f/s", double(r.decoded_ps));
        add(0);
    }
    if (r.dropped_ps >= 0) {
        std::snprintf(buf, sizeof(buf), "DROP %.0f/s", double(r.dropped_ps));
        add(0);
    }
    if (recording && r.encoded_ps >= 0) {
        std::snprintf(buf, sizeof(buf), "REC %.0f/s", double(r.encoded_ps));
        add(0);
    }
    return lines;
}

}  // namespace kestrel_ui
