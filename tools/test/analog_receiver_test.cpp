// Unit test of the analog receiver's side of the box (analog/analog_system.cpp)
// and of RADIO > Receiver kept across restarts (analog/receiver.cpp), on a
// stand-in system in a temporary directory: no radio, no /sys, no /proc.
//
// - The radio config made for analog: the HD config with its one "freq" list
//   replaced by the start frequency, nothing else; refused when the list is
//   missing, twice there, not numbers, or the result too large.
// - installed(): the image, the HD config and the bring-up script there;
//   radio_image(): the DMA stream's image preferred where it is installed.
// - enter(): the radio brought up with the analog image and that config (the
//   firmware loader pointed at it), the governors at performance and the busy
//   interrupts moved off core 0; leave(): all of it as it was and the radio
//   brought up with its normal firmware. A radio that does not come up with
//   the image: everything put back, the normal firmware again. A kestrel-gnd
//   gone in ANALOG without leave(): the next one puts back the values from
//   before (saved in the state directory), not the box as it was left, as it
//   starts (the Receiver made), whether in HD (the radio reloaded with its
//   normal firmware) or in ANALOG (the radio left for enter()).
//   Leaving as kestrel-gnd stops: everything put back at once, the radio's
//   reload not waited for.
// - The Receiver starts in the receiver it was last set to, only when the
//   analog image is there; a switch is saved; a switch to analog without the
//   image is refused and saves nothing.
// - RADIO's reception rows and VIDEO's newer picture rows start at
//   AnalogAscention's defaults and are kept; a preset keeps the picture
//   (not Flip or Aspect Ratio) and gives it back after a restart, and one
//   that holds none gives nothing. Level Colour Fix starts ON, also with a
//   settings file from before it (no key of its own), and a preset and Reset
//   Picture take it too. Display starts LOW DELAY; WHOLE FIELDS is kept, and
//   neither Reset Picture nor a preset touches it.
// - RADIO > Antennas: offered only where the pair stream's image is installed
//   with the DMA stream's; enter() loads the image asked for, reload() swaps
//   the analog image with no HD in between and says when the radio did not
//   take it; Antennas starts SELECT and FUSION is kept.
//   cmake -DKESTREL_TESTS=ON ... && ctest
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <cstring>
#include <string>
#include <vector>

#include "analog/analog_system.hpp"
#include "analog/receiver.hpp"
#include "analog/settings.hpp"
#include "base/settings.hpp"

// The engine's colour, ours here (the linker's --wrap, CMakeLists.txt).
static uint8_t g_chroma[312 * 720];
extern "C" const uint8_t* __wrap_aa_field_chroma(void) { return g_chroma; }

namespace analog {
// Fields given to a Receiver with no engine and no screen: its buffers in
// ordinary memory.
struct ReceiverTest {
    struct Sink : hal::FrameSink {
        std::vector<std::shared_ptr<DecodedUnit>> got;
        void queue_frame(std::shared_ptr<DecodedUnit> du) override { got.push_back(du); }
        void request_flush() override {}
    };
    std::shared_ptr<Sink> sink = std::make_shared<Sink>();
    explicit ReceiverTest(Receiver& r) : r_(r) {
        for (auto& b : r.bufs_) {
            b.size = 720 * 288 * 3 / 2;
            b.map = (uint8_t*)mmap(nullptr, b.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            b.token = std::make_shared<int>(0);
        }
        r.unlocked_since_us_ = 0;   // a picture
        r.set_sink(sink);
    }
    bool rows_wanted() const { return r_.rows_wanted(); }
    // came rows as lines, then the field with lines of them: the luma rows
    // and the chroma rows of its whole picture that are not the engine's.
    std::pair<int, int> wrong(int came, int lines) {
        static uint8_t l[312 * 720];
        for (int i = 0; i < 312; i++) {
            memset(l + i * 720, 20 + i % 200, 720);
            memset(g_chroma + i * 720, 30 + i % 90, 720);
        }
        sink->got.clear();
        for (int i = 0; i < came; i++) r_.on_line(22 + i, l + (22 + i) * 720, 1);
        r_.on_field(l, lines, 1, 64);
        int y = 0, c = 0;
        const auto du = sink->got.back();
        for (int i = 0; i < 286; i++) y += du->data[0][(size_t)i * 720 + 5] != l[(size_t)(22 + i) * 720];
        for (int i = 0; i < 143; i++) c += du->data[1][(size_t)i * 720 + 5] != g_chroma[(size_t)(22 + 2 * i) * 720];
        const bool whole = !du->early;
        sink->got.clear();
        return whole ? std::make_pair(y, c) : std::make_pair(-1, -1);
    }
    Receiver& r_;
};
}  // namespace analog

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static std::string slurp(const std::string& path) {
    std::ifstream f(path);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}
static void put(const std::string& path, const std::string& text) {
    std::ofstream f(path);
    f << text;
}
static bool exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }
static std::string trimmed(const std::string& path) {
    std::string s = slurp(path);
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

// An HD radio config in the shape of fpvOS's (bb_config_gnd_open8030.json).
static const char* kHdConfig =
    "{\n"
    "  \"role\": \"dev\",\n"
    "  \"rf\": {\"bw\": 4, \"power\": [20, 20],\n"
    "         \"freq\": [5745000, 5765000, 5785000,\n"
    "                  5805000]},\n"
    "  \"mac\": \"00:11:22:33:44:55\"\n"
    "}\n";

int main() {
    char tmpl[] = "/tmp/analog_receiver_test_XXXXXX";
    const std::string d = mkdtemp(tmpl);

    // ---- the radio config
    {
        const std::string src = d + "/hd.json", dst = d + "/analog.json";
        put(src, kHdConfig);
        CHECK(analog::make_radio_config(src, dst, 5725000).empty());
        const std::string out = slurp(dst);
        CHECK(out.find("\"freq\": [5725000]") != std::string::npos);
        CHECK(out.find("5745000") == std::string::npos && out.find("5805000") == std::string::npos);
        // the rest exactly as it was
        std::string want = kHdConfig;
        const size_t a = want.find("\"freq\""), b = want.find(']', a);
        want.replace(a, b + 1 - a, "\"freq\": [5725000]");
        CHECK(out == want);
        CHECK(!exists(dst + ".tmp"));

        // refused: nothing written
        unlink(dst.c_str());
        put(src, "{\"rf\": {\"bw\": 4}}");
        CHECK(analog::make_radio_config(src, dst, 5725000).find("no \"freq\"") != std::string::npos);
        put(src, "{\"freq\": [1], \"b\": {\"freq\": [2]}}");
        CHECK(analog::make_radio_config(src, dst, 5725000).find("more than one") != std::string::npos);
        put(src, "{\"freq\": [\"5745000\"]}");
        CHECK(analog::make_radio_config(src, dst, 5725000).find("not a list of numbers") != std::string::npos);
        put(src, "{\"freq\": [5745000], \"pad\": \"" + std::string(17000, 'x') + "\"}");
        CHECK(analog::make_radio_config(src, dst, 5725000).find("16 KiB") != std::string::npos);
        CHECK(!analog::make_radio_config(d + "/none.json", dst, 5725000).empty());
        CHECK(!exists(dst));
    }

    // ---- a stand-in system
    analog::SystemPaths p;
    p.bringup = d + "/bb_only.sh";
    p.image = "analog-test.img";
    p.firmware_dir = d + "/firmware";
    p.hd_config = d + "/hd.json";
    p.state_dir = d + "/state";
    p.config_name = "analog.json";
    p.radio_log = d + "/radio.log";
    p.fw_path = d + "/fw_path";
    p.fw_name = d + "/fw_name";
    p.cpufreq = d + "/cpufreq";
    p.interrupts = d + "/interrupts";
    p.irq_dir = d + "/irq";
    put(p.hd_config, kHdConfig);

    // installed()
    {
        mkdir(p.firmware_dir.c_str(), 0755);
        CHECK(!analog::installed(p));                 // no image
        put(p.firmware_dir + "/analog-test.img", "image");
        CHECK(!analog::installed(p));                 // no bring-up script
        put(p.bringup, "#!/bin/sh\nexit 0\n");
        CHECK(!analog::installed(p));                 // not executable
        chmod(p.bringup.c_str(), 0755);
        CHECK(analog::installed(p));
        unlink(p.hd_config.c_str());
        CHECK(!analog::installed(p));                 // no HD config
        put(p.hd_config, kHdConfig);
        CHECK(analog::installed(p));
    }

    // radio_image(): the DMA stream's image where it is installed, alone too.
    {
        p.image_dma = "analog-dma.img";
        CHECK(analog::radio_image(p) == p.image && !analog::dma_stream(p));
        put(p.firmware_dir + "/analog-dma.img", "image");
        CHECK(analog::radio_image(p) == p.image_dma && analog::dma_stream(p));
        unlink((p.firmware_dir + "/analog-test.img").c_str());
        CHECK(analog::installed(p));
        put(p.firmware_dir + "/analog-test.img", "image");
        unlink((p.firmware_dir + "/analog-dma.img").c_str());
        CHECK(analog::radio_image(p) == p.image);
    }

    // The radio: notes each bring-up (the image and config it was given, the
    // firmware loader's directory then) and comes up with the image it was
    // given - or, when told to fail, with the normal one.
    const std::string calls = d + "/calls", seen = d + "/seen.json", fail = d + "/fail";
    const std::string saved = p.state_dir + "/" + p.saved_name, slow = d + "/slow";
    put(p.bringup,
        "#!/bin/sh\n"
        "[ -e " + slow + " ] && sleep 2\n"
        "echo \"fw=${BB_FW:-} cfg=${BB_CFG:-} path=$(cat " + p.fw_path + ")\" >> " + calls + "\n"
        "[ -n \"${BB_CFG:-}\" ] && cp \"" + p.state_dir + "/$BB_CFG\" " + seen + "\n"
        "if [ -n \"${BB_FW:-}\" ] && [ ! -e " + fail + " ]; then echo \"$BB_FW\" > " + p.fw_name + ";"
        " else echo normal.img > " + p.fw_name + "; fi\n"
        "exit 0\n");
    chmod(p.bringup.c_str(), 0755);
    put(p.fw_path, "\n");
    mkdir(p.cpufreq.c_str(), 0755);
    mkdir((p.cpufreq + "/policy0").c_str(), 0755);
    mkdir((p.cpufreq + "/policy4").c_str(), 0755);
    mkdir((p.cpufreq + "/stats").c_str(), 0755);
    put(p.cpufreq + "/policy0/scaling_governor", "schedutil\n");
    put(p.cpufreq + "/policy4/scaling_governor", "ondemand\n");
    put(p.cpufreq + "/stats/scaling_governor", "untouched\n");
    put(p.interrupts,
        "           CPU0       CPU1       CPU2       CPU3\n"
        " 23:     100000          0          0          0     GICv3 102 Level     dwc3\n"
        " 45:        500          0          0          0     GICv3  65 Level     dw-mci\n"
        " 46:         20          0          0          0     GICv3  66 Level     fdf80200.rkvdec\n"
        " 50:        900          0          0          0     GICv3  27 Level     eth0\n"
        " 51:          1          0          0          0     GICv3  28 Level     rga2\n"
        "IPI0:      1000       1000       1000       1000     Rescheduling interrupts\n");
    mkdir(p.irq_dir.c_str(), 0755);
    for (const char* n : {"23", "45", "46", "50"}) {   // (51: no affinity file - left alone)
        mkdir((p.irq_dir + "/" + n).c_str(), 0755);
        put(p.irq_dir + "/" + n + "/smp_affinity", "f\n");
    }
    auto aff = [&](const char* n) { return trimmed(p.irq_dir + "/" + n + "/smp_affinity"); };

    // ---- enter() and leave()
    {
        analog::SystemState st;
        CHECK(analog::enter(st, 5725000, p).empty());
        CHECK(slurp(calls) == "fw=" + p.image + " cfg=analog.json path=" + p.state_dir + "\n");
        CHECK(slurp(seen).find("\"freq\": [5725000]") != std::string::npos);
        CHECK(trimmed(p.fw_name) == p.image);
        CHECK(trimmed(p.cpufreq + "/policy0/scaling_governor") == "performance");
        CHECK(trimmed(p.cpufreq + "/policy4/scaling_governor") == "performance");
        CHECK(trimmed(p.cpufreq + "/stats/scaling_governor") == "untouched");
        CHECK(aff("23") == "8");      // the radio's USB: core 3
        CHECK(aff("45") == "2");      // the card: core 1
        CHECK(aff("46") == "2");      // the video decoder: core 1
        CHECK(aff("50") == "f");      // not one of them
        CHECK(exists(saved));         // the values from before, on disk too

        CHECK(analog::leave(st, p).empty());
        CHECK(slurp(calls) == "fw=" + p.image + " cfg=analog.json path=" + p.state_dir + "\n"
                              "fw= cfg= path=\n");
        CHECK(trimmed(p.fw_name) == "normal.img");
        CHECK(trimmed(p.fw_path).empty());
        CHECK(trimmed(p.cpufreq + "/policy0/scaling_governor") == "schedutil");
        CHECK(trimmed(p.cpufreq + "/policy4/scaling_governor") == "ondemand");
        CHECK(aff("23") == "f" && aff("45") == "f" && aff("46") == "f" && aff("50") == "f");
        CHECK(!exists(p.state_dir + "/" + p.config_name));
        CHECK(!exists(saved));
        CHECK(st.governors.empty() && st.irqs.empty() && !st.fwpath_saved);
    }
    // Gone in ANALOG without leave() (a crash, a kill): the next kestrel-gnd's
    // enter() takes the values to put back from the file, not from the box as
    // the last one left it; so does a leave() with nothing in memory.
    {
        auto as_before = [&] {
            return trimmed(p.fw_path).empty() && trimmed(p.cpufreq + "/policy0/scaling_governor") == "schedutil" &&
                   trimmed(p.cpufreq + "/policy4/scaling_governor") == "ondemand" && aff("23") == "f" &&
                   aff("45") == "f" && aff("46") == "f" && !exists(saved);
        };
        {
            analog::SystemState gone;
            CHECK(analog::enter(gone, 5725000, p).empty());
        }
        CHECK(trimmed(p.cpufreq + "/policy0/scaling_governor") == "performance" && aff("23") == "8");
        analog::SystemState st;
        CHECK(analog::enter(st, 5740000, p).empty());
        CHECK(st.fwpath_saved && st.fwpath.empty());
        CHECK(analog::leave(st, p).empty());
        CHECK(as_before());
        {
            analog::SystemState gone;
            CHECK(analog::enter(gone, 5725000, p).empty());
        }
        analog::SystemState empty;
        CHECK(analog::leave(empty, p).empty());
        CHECK(as_before());
    }
    // Gone in ANALOG, and the next kestrel-gnd starts: put back as it starts.
    // In HD the radio is reloaded with its normal firmware too; in ANALOG it
    // is left on the image for enter(), which then saves the box as it is.
    {
        const std::string file = d + "/start.yaml";
        auto as_before = [&] {
            return trimmed(p.fw_path).empty() && trimmed(p.cpufreq + "/policy0/scaling_governor") == "schedutil" &&
                   trimmed(p.cpufreq + "/policy4/scaling_governor") == "ondemand" && aff("23") == "f" &&
                   aff("45") == "f" && aff("46") == "f" && !exists(saved) &&
                   !exists(p.state_dir + "/" + p.config_name);
        };
        auto gone_in_analog = [&] {
            analog::SystemState gone;
            CHECK(analog::enter(gone, 5725000, p).empty());
            CHECK(exists(saved) && trimmed(p.fw_name) == p.image && aff("23") == "8" &&
                  trimmed(p.cpufreq + "/policy0/scaling_governor") == "performance");
            unlink(calls.c_str());
        };
        gone_in_analog();
        {
            put(file, "analog_receiver: false\n");
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);      // HD
            CHECK(!r.wants_analog());
        }
        CHECK(as_before());
        CHECK(slurp(calls) == "fw= cfg= path=\n");
        CHECK(trimmed(p.fw_name) == "normal.img");
        gone_in_analog();
        {
            put(file, "analog_receiver: true\n");
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);      // ANALOG
            CHECK(r.wants_analog());
        }
        CHECK(as_before());
        CHECK(!exists(calls) && trimmed(p.fw_name) == p.image);
        analog::SystemState st;
        CHECK(analog::enter(st, 5740000, p).empty());
        CHECK(st.fwpath_saved && st.fwpath.empty() && exists(saved));
        CHECK(analog::leave(st, p).empty());
        CHECK(as_before() && trimmed(p.fw_name) == "normal.img");
        unlink(calls.c_str());
        CHECK(!analog::recover(true, p));                   // nothing saved: nothing done
        CHECK(!exists(calls));
    }
    // Leaving as kestrel-gnd stops: the system put back at once, the radio's
    // reload (here 2 s) not waited for, but done.
    {
        analog::SystemState st;
        CHECK(analog::enter(st, 5725000, p).empty());
        unlink(calls.c_str());
        put(slow, "1");
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(analog::leave(st, p, false).empty());
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1));
        CHECK(trimmed(p.fw_path).empty() && trimmed(p.cpufreq + "/policy0/scaling_governor") == "schedutil" &&
              aff("23") == "f" && !exists(saved));
        for (int i = 0; i < 100 && slurp(calls).empty(); i++) usleep(50000);
        CHECK(slurp(calls) == "fw= cfg= path=\n");
        unlink(slow.c_str());
    }
    // The radio does not come up with the image: put back at once.
    {
        unlink(calls.c_str());
        put(fail, "1");
        analog::SystemState st;
        const std::string why = analog::enter(st, 5740000, p);
        CHECK(why.find("did not come up") != std::string::npos);
        CHECK(slurp(calls) == "fw=" + p.image + " cfg=analog.json path=" + p.state_dir + "\n"
                              "fw= cfg= path=\n");
        CHECK(trimmed(p.fw_path).empty());
        CHECK(trimmed(p.cpufreq + "/policy0/scaling_governor") == "schedutil");
        CHECK(aff("23") == "f");
        CHECK(!exists(p.state_dir + "/" + p.config_name));
        CHECK(!exists(saved));
        unlink(fail.c_str());
    }
    // Not installed: nothing run.
    {
        unlink(calls.c_str());
        analog::SystemPaths none = p;
        none.image = "missing.img";
        analog::SystemState st;
        CHECK(!analog::enter(st, 5740000, none).empty());
        CHECK(!exists(calls));
    }

    // ---- RADIO > Receiver, kept
    {
        const std::string file = d + "/kestrel-gnd.yaml";
        put(file, "analog_receiver: true\n");
        analog::SystemPaths none = p;
        none.image = "missing.img";
        {
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, none);   // the image is not there: HD
            CHECK(!r.state().installed && !r.wants_analog());
            r.set_analog(true);
            CHECK(!r.wants_analog() && std::string(r.state().error) == "NOT INSTALLED");
            CHECK(s.get(analog::setting::analog_receiver));   // the choice as it was
        }
        {
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);      // installed: started in ANALOG
            CHECK(r.state().installed && r.wants_analog());
            r.set_analog(false);
            CHECK(!r.wants_analog() && !s.get(analog::setting::analog_receiver));
            s.flush();
        }
        {
            Settings s;
            s.load(file);
            CHECK(!s.get(analog::setting::analog_receiver));   // on disk
            analog::Receiver r(s, nullptr, false, p);
            CHECK(!r.wants_analog());
            r.set_analog(true);
            CHECK(r.wants_analog() && s.get(analog::setting::analog_receiver));
            s.flush();
        }
        {
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);
            CHECK(r.wants_analog());
        }
        {
            put(file, "");
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);      // never set: HD
            CHECK(!r.wants_analog());
        }
    }

    // ---- RADIO > Antennas: the pair stream's image
    {
        p.image_dma = "analog-dma.img";
        p.image_fuse = "analog-fuse.img";
        CHECK(!analog::fusion_installed(p));            // neither
        put(p.firmware_dir + "/analog-fuse.img", "image");
        CHECK(!analog::fusion_installed(p));            // not without the DMA stream's to fall back to
        put(p.firmware_dir + "/analog-dma.img", "image");
        CHECK(analog::fusion_installed(p));
        CHECK(analog::radio_image(p) == p.image_dma);   // never by itself
        unlink(calls.c_str());
        analog::SystemState st;
        CHECK(analog::enter(st, 5740000, p, p.image_fuse).empty());
        CHECK(trimmed(p.fw_name) == p.image_fuse);
        CHECK(aff("23") == "1" && aff("45") == "2");     // the pair stream: the radio's USB on core 0
        CHECK(analog::reload(p.image_dma, p).empty());   // SELECT: the same config, no HD in between
        CHECK(trimmed(p.fw_name) == p.image_dma);
        analog::radio_irq_for(st, p.image_dma, p);
        CHECK(aff("23") == "4" && aff("45") == "2");     // the DMA stream: core 2
        CHECK(slurp(calls) == "fw=" + p.image_fuse + " cfg=analog.json path=" + p.state_dir + "\n"
                              "fw=" + p.image_dma + " cfg=analog.json path=" + p.state_dir + "\n");
        put(fail, "");
        CHECK(analog::reload(p.image_fuse, p).find("did not come up with " + p.image_fuse) != std::string::npos);
        unlink(fail.c_str());
        CHECK(analog::reload(p.image_dma, p).empty());
        CHECK(analog::leave(st, p).empty());
        CHECK(trimmed(p.fw_name) == "normal.img" && !exists(saved));
        CHECK(aff("23") == "f" && aff("45") == "f");     // as before
        // the row: SELECT by default, FUSION kept; offered with the image only
        const std::string file = d + "/antennas.yaml";
        put(file, "");
        {
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);
            CHECK(r.state().can_fusion && !r.state().fusion);
            CHECK(r.state().opt[gnd::kOptAntennas] == 0);   // SELECT
            r.set_option(gnd::kOptAntennas, 1);
            s.flush();
        }
        {
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);
            CHECK(r.state().opt[gnd::kOptAntennas] == 1);   // FUSION, kept
            CHECK(s.all_text().find("analog_antennas: 1\n") != std::string::npos);
        }
        unlink((p.firmware_dir + "/analog-fuse.img").c_str());
        {
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);
            CHECK(!r.state().can_fusion);                   // the image gone: not offered
        }
        unlink((p.firmware_dir + "/analog-dma.img").c_str());
    }

    // ---- the reception's rows, the newer picture rows and the presets
    {
        const std::string file = d + "/presets.yaml";
        put(file, "");
        {
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);
            const gnd::AnalogState a = r.state();
            CHECK(a.opt[gnd::kOptDiversity] == 2 && a.opt[gnd::kOptNarrow] == 1);
            CHECK(a.opt[gnd::kOptWeakAssist] == 1 && a.opt[gnd::kOptFadeHold] == 1000);
            CHECK(a.opt[gnd::kOptWhiteLevel] == 100 && a.opt[gnd::kOptColourTemp] == 0 && a.opt[gnd::kOptTint] == 0);
            CHECK(a.opt[gnd::kOptPreset] == 1 && a.presets_saved == 0);
            CHECK(a.opt[gnd::kOptLevelFix] == 1);
            CHECK(a.opt[gnd::kOptDisplay] == 1);    // LOW DELAY
            r.set_option(gnd::kOptDisplay, 0);
            r.set_option(gnd::kOptNarrow, 2);
            r.set_option(gnd::kOptFadeHold, 0);
            r.set_option(gnd::kOptWhiteLevel, 110);
            r.set_option(gnd::kOptTint, -60);       // clamped to its range
            CHECK(r.state().opt[gnd::kOptTint] == -50);
            CHECK(!r.preset_load(2));               // holds none
            r.set_option(gnd::kOptBrightness, 10);
            r.set_sharpness(3);
            r.set_colour(false);
            r.set_option(gnd::kOptLevelFix, 0);
            r.preset_save(2);
            CHECK(r.state().presets_saved == 2);
            r.picture_reset();
            CHECK(r.state().opt[gnd::kOptWhiteLevel] == 100 && r.state().opt[gnd::kOptTint] == 0);
            CHECK(r.state().opt[gnd::kOptLevelFix] == 1);
            CHECK(r.state().opt[gnd::kOptBrightness] == 0 && r.state().colour && r.state().sharpness == 2);
            CHECK(r.state().opt[gnd::kOptDisplay] == 0);   // not a picture's: Reset Picture leaves it
            r.set_option(gnd::kOptFlip, 1);
            s.flush();
        }
        {
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);
            gnd::AnalogState a = r.state();
            CHECK(a.opt[gnd::kOptNarrow] == 2 && a.opt[gnd::kOptFadeHold] == 0 && a.presets_saved == 2);
            CHECK(a.opt[gnd::kOptWhiteLevel] == 100 && a.opt[gnd::kOptFlip] == 1);
            CHECK(!r.preset_load(1) && !r.preset_load(4));
            CHECK(r.preset_load(2));
            a = r.state();
            CHECK(a.opt[gnd::kOptBrightness] == 10 && a.opt[gnd::kOptWhiteLevel] == 110 && a.opt[gnd::kOptTint] == -50);
            CHECK(a.opt[gnd::kOptLevelFix] == 0);
            CHECK(a.sharpness == 3 && !a.colour && a.noise_reduction);
            CHECK(a.opt[gnd::kOptFlip] == 1 && a.opt[gnd::kOptNarrow] == 2);   // not a preset's
            CHECK(a.opt[gnd::kOptDisplay] == 0);            // WHOLE FIELDS, kept; not a preset's
            CHECK(s.all_text().find("analog_display: 0\n") != std::string::npos);
            CHECK(s.all_text().find("analog_preset2_display") == std::string::npos);
            CHECK(s.all_text().find("analog_preset2_brightness: 10\n") != std::string::npos);
            CHECK(s.all_text().find("analog_preset2_saved: true\n") != std::string::npos);
            CHECK(s.all_text().find("analog_preset2_level_fix: 0\n") != std::string::npos);
            r.set_option(gnd::kOptLevelFix, 0);
            s.flush();
        }
        {
            Settings s;
            s.load(file);
            analog::Receiver r(s, nullptr, false, p);
            CHECK(r.state().opt[gnd::kOptLevelFix] == 0);   // OFF, kept
        }
    }
    // ---- Level Colour Fix with a settings file from before it: ON
    {
        const std::string file = d + "/before.yaml";
        put(file, "analog_tint: 5\nanalog_white_level: 110\nanalog_preset1_tint: 5\nanalog_preset1_saved: true\n");
        Settings s;
        s.load(file);
        analog::Receiver r(s, nullptr, false, p);
        CHECK(r.state().opt[gnd::kOptLevelFix] == 1 && r.state().opt[gnd::kOptTint] == 5);
        r.set_option(gnd::kOptLevelFix, 0);
        CHECK(r.preset_load(1));                        // a preset from before it leaves the row as it is
        CHECK(r.state().opt[gnd::kOptLevelFix] == 0 && r.state().opt[gnd::kOptTint] == 5);
    }

    // ---- LOW DELAY's rows: a field handed over before its last row (a weak
    // signal) is filled from the engine's buffer, as with WHOLE FIELDS; black
    // only past the lines it has. And where LOW DELAY applies at all.
    {
        Settings s;
        s.load(d + "/rows.yaml");
        analog::SystemPaths none;
        none.firmware_dir = d + "/none";
        const std::pair<int, int> right(0, 0);
        for (int low : {1, 0}) {
            analog::Receiver r(s, nullptr, false, none);
            analog::ReceiverTest t(r);
            r.set_option(gnd::kOptDisplay, low);
            CHECK(t.rows_wanted() == (low == 1));
            CHECK(t.wrong(286, 312) == right);
            CHECK(t.wrong(150, 312) == right);
            CHECK(t.wrong(151, 312) == right);
            CHECK(t.wrong(1, 312) == right);
            CHECK(t.wrong(150, 212) == std::make_pair(96, 48));   // rows 190 on: past its lines
            r.set_option(gnd::kOptFlip, 1);
            CHECK(!t.rows_wanted());
            r.set_option(gnd::kOptFlip, 0);
        }
        analog::Receiver front(s, nullptr, true, none);           // FrontBuffer
        front.set_option(gnd::kOptDisplay, 1);
        CHECK(!analog::ReceiverTest(front).rows_wanted());
    }

    std::system(("rm -rf '" + d + "'").c_str());
    if (fails) { std::printf("%d failure(s)\n", fails); return 1; }
    std::printf("analog_receiver_test: ok\n");
    return 0;
}
