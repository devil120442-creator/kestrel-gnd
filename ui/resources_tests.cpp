// SYSTEM > Debug's figures (ui/resources.hpp): /proc read into readings, and the
// readout's words and colours.
#include "ui/resources.hpp"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <unistd.h>

using namespace kestrel_ui;
namespace {
void check(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
    std::printf("ok: %s\n", why.c_str());
}
std::string text(const ResourceLine& l) {
    std::string out;
    for (const auto& p : l) out += p.text;
    return out;
}
// Two cores; user nice system idle iowait irq softirq steal.
const char* kStat1 =
    "cpu  1000 0 1000 8000 0 0 0 0 0 0\n"
    "cpu0 500 0 500 4000 0 0 0 0 0 0\n"
    "cpu1 500 0 500 4000 0 0 0 0 0 0\n"
    "intr 12345 0 0 0\n"
    "ctxt 999\n";
// A second later: core 0 busy 95 of 100 ticks, core 1 25 of 100.
const char* kStat2 =
    "cpu  1120 0 1000 8080 0 0 0 0 0 0\n"
    "cpu0 595 0 500 4005 0 0 0 0 0 0\n"
    "cpu1 525 0 500 4075 0 0 0 0 0 0\n"
    "intr 12400 0 0 0\n";
const char* kMem =
    "MemTotal:         140288 kB\n"
    "MemFree:           20000 kB\n"
    "MemAvailable:      39936 kB\n"
    "Buffers:            1000 kB\n";
}  // namespace

int main() {
    try {
        CpuTimes t;
        check(parse_proc_stat(kStat1, t) && t.seen[0] && t.seen[1] && t.seen[2] && !t.seen[3],
              "/proc/stat: the whole and each core, stopping at the first other line");
        check(t.total[0] == 10000 && t.busy[0] == 2000 && t.total[1] == 5000 && t.busy[1] == 1000,
              "/proc/stat: busy = total less idle and iowait");
        check(parse_proc_stat("cpu  1 2 3 4 5 6 7 8\ncpu0 1 2", t) && t.seen[0] && !t.seen[1],
              "/proc/stat: a line cut short is left out");
        check(!parse_proc_stat("", t) && !parse_proc_stat("intr 1 2 3\n", t), "/proc/stat: nothing without the cpu line");

        long long total = 0, avail = 0;
        check(parse_meminfo(kMem, total, avail) && total == 140288 && avail == 39936, "meminfo: MemTotal and MemAvailable");
        check(!parse_meminfo("MemTotal: 100 kB\nMemFree: 50 kB\n", total, avail), "meminfo: nothing without MemAvailable");

        ResourceSampler s;
        Resources r = s.sample(kStat1, kMem, {600, 2, 100}, 1000000);
        check(r.cpu_pct == -1 && r.core_pct.empty(), "the first sample: no CPU yet (it needs two)");
        check(r.mem_total_mb == 137 && r.mem_used_mb == 98, "the first sample: memory at once, in MB (137 MB, 98 in use)");
        check(r.decoded_ps < 0 && r.encoded_ps < 0, "the first sample: no rates yet");
        r = s.sample(kStat2, kMem, {660, 5, 160}, 2000000);
        check(r.cpu_pct == 60, "CPU: the whole's busy against the last sample (120 of 200)");
        check((r.core_pct == std::vector<int>{95, 25}), "CPU: each core in order (95 and 25 of 100)");
        check(r.decoded_ps == 60 && r.dropped_ps == 3 && r.encoded_ps == 60, "rates: a second's counts");
        r = s.sample(kStat2, kMem, {10, 0, -1}, 2500000);
        check(r.decoded_ps < 0 && r.encoded_ps < 0, "rates: none when a count went back, or is not counted");
        r = s.sample(kStat2, kMem, {40, 0, -1}, 3000000);
        check(r.decoded_ps == 60, "rates: over the time between samples (30 in 0.5 s)");
        check(r.cpu_pct == 0 && (r.core_pct == std::vector<int>{0, 0}), "CPU: no ticks between samples reads 0");

        check(percent_alert(74) == 0 && percent_alert(75) == 1 && percent_alert(89) == 1 && percent_alert(90) == 2,
              "warnings: amber from 75%, red from 90%");

        Resources fig;
        fig.cpu_pct = 62; fig.core_pct = {96, 28}; fig.mem_used_mb = 98; fig.mem_total_mb = 137;
        fig.decoded_ps = 60; fig.dropped_ps = 0; fig.encoded_ps = 59.6f;
        auto lines = resource_lines("60 FPS  MAX 4.2 MS", fig, true);
        check(lines.size() == 2 && text(lines[0]) == "60 FPS  MAX 4.2 MS", "line 0: the UI's rate");
        check(text(lines[1]) == "CPU 96% 28%  MEM 98/137 MB  DEC 60/s  DROP 0/s  REC 60/s",
              "line 1: each core, memory, decoder and recording encoder");
        check(lines[1][0].text == "CPU" && lines[1][0].alert == 0 && lines[1][1].text == " 96%" && lines[1][1].alert == 2 &&
                  lines[1][2].text == " 28%" && lines[1][2].alert == 0 && lines[1][3].alert == 0,
              "each core in its own colour: 96% red, 28% plain; memory at 71% plain");
        check(text(resource_lines("", fig, false)[1]).find("REC") == std::string::npos,
              "the encoder's figure only while recording");
        lines = resource_lines("", Resources{}, true);
        check(lines.size() == 2 && lines[0].empty() && lines[1].empty(), "nothing read: both lines empty, kept");
        Resources vrx;   // the VRX Pro: no decoder or encoder counts
        vrx.cpu_pct = 40; vrx.core_pct = {77, 30, 20, 33}; vrx.mem_used_mb = 900; vrx.mem_total_mb = 1000;
        lines = resource_lines("30 FPS  MAX 9.0 MS", vrx, true);
        check(text(lines[1]) == "CPU 77% 30% 20% 33%  MEM 900/1000 MB" && lines[1][1].alert == 1 && lines[1][2].alert == 0 &&
                  lines[1][5].alert == 2,
              "four cores, as the VRX Pro; figures not counted are left out; 77% amber, MEM 90% red");
        Resources whole;   // a /proc/stat with no line per core: all of it
        whole.cpu_pct = 91;
        lines = resource_lines("", whole, false);
        check(text(lines[1]) == "CPU 91%" && lines[1][0].alert == 2, "no line per core: the whole CPU, red at 91%");

        // The monitor: off reads nothing; on, a reading of this machine's /proc
        // (where there is one) within its first second.
        ResourceMonitor mon([] { return VideoCounts{1, 0, -1}; });
        check(mon.latest() == Resources{}, "monitor: nothing before it is on");
        const auto v0 = mon.version();
        mon.set_enabled(true);
        for (int i = 0; i < 200 && mon.version() == v0; ++i) usleep(5000);
        check(mon.version() != v0, "monitor: a first reading once on");
        mon.set_enabled(false);
        check(mon.latest() == Resources{}, "monitor: nothing once off");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
    return 0;
}
