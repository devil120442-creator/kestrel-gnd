#include "analog/receiver.hpp"

#include "system/gnd/analog_channels.hpp"
#include "analog/settings.hpp"
#include "hal/analog_view.hpp"
#include "base/bus.hpp"
#include "base/frame_mode.hpp"
#include "base/ltrace.hpp"
#include "base/time_util.h"
#include "third_party/analogascention/aa_engine.h"
#include "third_party/analogascention/arlink.h"

#include <drm/drm.h>
#include <fcntl.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <pthread.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <vector>

namespace analog {
namespace {

// Active picture rows: NTSC 240 from field line 20, PAL 286 from 22.
inline int first_active(int pal) { return pal ? 22 : 20; }
inline int visible(int pal) { return pal ? 286 : 240; }
// The rows the screen is given: PAL's 286 and two black rows below them. The
// display controller refuses a 720x286 NV12 plane (the commit fails with
// ENOSPC, then every flip after it); 288, a multiple of 16 like NTSC's 240, it
// takes. The two rows are never written, so they keep the buffers' black.
inline int shown(int pal) { return pal ? 288 : 240; }
// Lowest delay: a field handed over every this many rows (five times a field).
constexpr int kRowsPerPart = 48;

// An option's setting, by its row in the table.
Setting<int> opt_setting(int id) { return Setting<int>{gnd::kAnalogOpts[id].key, gnd::kAnalogOpts[id].def}; }
int clamp_opt(int id, int v) {
    const gnd::AnalogOptInfo& o = gnd::kAnalogOpts[id];
    return std::clamp(v, o.min, o.max);
}

// A .zip of stored entries (raw samples are noise to a compressor), enough
// for a bug report to carry the capture and the engine's state as one file.
uint32_t crc32_of(const uint8_t* p, size_t n) {
    static uint32_t table[256];
    static bool made = false;
    if (!made) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        made = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}
struct ZipEntry { std::string name; const uint8_t* data; size_t len; };
bool write_zip(const std::string& path, const std::vector<ZipEntry>& es) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    auto u16 = [&](uint32_t v) { fputc(v & 0xFF, f); fputc((v >> 8) & 0xFF, f); };
    auto u32 = [&](uint32_t v) { u16(v & 0xFFFF); u16(v >> 16); };
    const time_t t = time(nullptr);
    struct tm tm;
    localtime_r(&t, &tm);
    const uint32_t dtime = (uint32_t)(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2);
    const uint32_t ddate = (uint32_t)((tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday);
    std::vector<uint32_t> offs, crcs;
    for (const ZipEntry& e : es) {
        offs.push_back((uint32_t)ftell(f));
        crcs.push_back(crc32_of(e.data, e.len));
        u32(0x04034b50); u16(10); u16(0); u16(0); u16(dtime); u16(ddate);
        u32(crcs.back()); u32((uint32_t)e.len); u32((uint32_t)e.len);
        u16((uint32_t)e.name.size()); u16(0);
        fwrite(e.name.data(), 1, e.name.size(), f);
        fwrite(e.data, 1, e.len, f);
    }
    const uint32_t cd = (uint32_t)ftell(f);
    for (size_t i = 0; i < es.size(); i++) {
        const ZipEntry& e = es[i];
        u32(0x02014b50); u16(20); u16(10); u16(0); u16(0); u16(dtime); u16(ddate);
        u32(crcs[i]); u32((uint32_t)e.len); u32((uint32_t)e.len);
        u16((uint32_t)e.name.size()); u16(0); u16(0); u16(0); u16(0); u32(0); u32(offs[i]);
        fwrite(e.name.data(), 1, e.name.size(), f);
    }
    const uint32_t cd_len = (uint32_t)ftell(f) - cd;
    u32(0x06054b50); u16(0); u16(0); u16((uint32_t)es.size()); u16((uint32_t)es.size());
    u32(cd_len); u32(cd); u16(0);
    const bool ok = !ferror(f);
    return fclose(f) == 0 && ok;
}

Receiver* g_rx = nullptr;   // the engine is a singleton, so is its sink
void field_cb(void*, const uint8_t* luma, int lines, int pal, double line_us, int, uint64_t) {
    if (g_rx) g_rx->on_field(luma, lines, pal, line_us);
}
void line_cb(void*, int row, const uint8_t* px, int pal) {
    if (g_rx) g_rx->on_line(row, px, pal);
}

// The carrier-to-noise estimate as the HUD's 0..100 bar: a picture starts to
// lock around 6 dB and is clean from about 24.
int quality_of(double cn_db) {
    const double q = (cn_db - 6.0) / 18.0 * 100.0;
    return (int)std::clamp(q, 0.0, 100.0);
}

// The engine's own No Signal for DISPLAY > No Signal: SNOW its noise; LAST
// PICTURE its last picture held; IDLE SCREEN the HUD's - until it comes (a
// picture gone for kWithholdAfterUs, see withhold) the engine holds its last
// picture too, so a weak signal's dropouts do not blank it.
int engine_no_signal(int mode) { return mode == base::kNoSignalSnow ? 0 : 2; }
// No picture this long, with No Signal IDLE SCREEN: nothing to the screen
// (the HUD goes to its idle screen a little later, 1.5 s). Not at the first
// dropout: on a weak signal the lock flickers within a second, and the
// engine's last picture carries it over.
constexpr uint64_t kWithholdAfterUs = 1000000;

// This thread to normal scheduling on every core: the engine's threads are
// made from it and must not start real-time (the radio thread is SCHED_FIFO
// while the HD link runs), they set their own.
void ordinary_scheduling() {
    struct sched_param z = {};
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &z);
    cpu_set_t all;
    CPU_ZERO(&all);
    const long n = sysconf(_SC_NPROCESSORS_CONF);
    for (long i = 0; i < n && i < CPU_SETSIZE; i++) CPU_SET((int)i, &all);
    pthread_setaffinity_np(pthread_self(), sizeof all, &all);
}

}  // namespace

Receiver::Receiver(Settings& settings, const hal::Scanout* scanout, bool lowest_delay, SystemPaths paths)
    : settings_(settings), scanout_(scanout), lowest_delay_(lowest_delay), paths_(std::move(paths)) {
    st_.installed = installed(paths_);
    st_.can_fusion = fusion_installed(paths_);
    // The pair stream's quiet units (the radio's options, AA_FUSION_OPT=1), as
    // AnalogAscention's ctl sets them and every bench of it ran; a value given
    // in the environment wins. (Before any thread of the engine reads it.)
    setenv("AA_FUSION_OPT", "1", 0);
    st_.freq_mhz = settings_.get(setting::analog_freq_mhz);
    st_.ant_mode = settings_.get(setting::analog_antenna);
    st_.standard = settings_.get(setting::analog_standard);
    st_.sharpness = settings_.get(setting::analog_sharpness);
    st_.noise_reduction = settings_.get(setting::analog_noise_reduction) != 0;
    st_.colour = settings_.get(setting::analog_colour) != 0;
    no_signal_ = settings_.get(base::setting::no_signal);
    for (int i = 0; i < gnd::kAnalogOptCount; i++) st_.opt[i] = clamp_opt(i, settings_.get(opt_setting(i)));
    for (int n = 1; n <= gnd::kPresetCount; n++)
        if (settings_.get(setting::analog_preset_saved(n))) st_.presets_saved |= (uint8_t)(1u << (n - 1));
    flip_ = st_.opt[gnd::kOptFlip] != 0;
    low_delay_ = st_.opt[gnd::kOptDisplay] != 0;
    // The receiver the box was last set to: started in it (the radio thread
    // starts analog first when this is set). Without the analog radio image
    // the box is an HD receiver, whatever the setting says.
    want_ = st_.installed && settings_.get(setting::analog_receiver);
    // A kestrel-gnd before this one gone in ANALOG (a crash, a kill -9): the
    // box put back now, also when this one starts in HD; the radio left on
    // the analog image only when this one starts in ANALOG (enter() reloads
    // it anyway).
    recover(!want_, paths_);
}

Receiver::~Receiver() {
    if (diag_thread_.joinable()) diag_thread_.join();
    free_buffers();
}

gnd::AnalogState Receiver::state() const {
    std::lock_guard<std::mutex> l(m_);
    return st_;
}

void Receiver::publish(const std::function<void(gnd::AnalogState&)>& f) {
    {
        std::lock_guard<std::mutex> l(m_);
        f(st_);
    }
    version_++;
    if (waker_) waker_->poke();
}

void Receiver::set_analog(bool on) {
    if (on && !st_.installed) {
        publish([](gnd::AnalogState& s) { snprintf(s.error, sizeof s.error, "NOT INSTALLED"); });
        return;
    }
    if (on) publish([](gnd::AnalogState& s) { s.error[0] = 0; });
    // Kept: the next start is in this receiver too. (A switch that fails -
    // the radio or the engine - leaves the choice as it is: the next start
    // tries again.)
    settings_.set(setting::analog_receiver, on);
    want_ = on;
}

void Receiver::tune(int mhz) {
    settings_.set(setting::analog_freq_mhz, mhz);
    publish([mhz](gnd::AnalogState& s) { s.freq_mhz = mhz; });
    if (running_) aa_tune(mhz * 1000);
}
void Receiver::set_antenna(int mode) {
    publish([=](gnd::AnalogState& s) { s.ant_mode = mode; });
    settings_.set(setting::analog_antenna, mode);
    if (running_) aa_set_antenna(mode);
}
void Receiver::set_standard(int mode) {
    publish([=](gnd::AnalogState& s) { s.standard = mode; });
    settings_.set(setting::analog_standard, mode);
    if (running_) aa_set_standard(mode);
}
void Receiver::set_sharpness(int level) {
    publish([=](gnd::AnalogState& s) { s.sharpness = level; });
    settings_.set(setting::analog_sharpness, level);
    if (running_) aa_set_sharpness(level);
}
void Receiver::set_noise_reduction(bool on) {
    publish([=](gnd::AnalogState& s) { s.noise_reduction = on; });
    settings_.set(setting::analog_noise_reduction, on ? 1 : 0);
    if (running_) aa_set_noise_reduction(on);
}
void Receiver::set_colour(bool on) {
    publish([=](gnd::AnalogState& s) { s.colour = on; });
    settings_.set(setting::analog_colour, on ? 1 : 0);
    if (running_) aa_set_colour(on);
}
void Receiver::set_no_signal(int mode) {
    no_signal_ = mode;
    if (running_) aa_set_no_signal(engine_no_signal(mode));
}

void Receiver::search() {
    if (!running_) return;
    // Search Bands COMMON: the first six bands (A B E F R L), the table's
    // first 48 channels - their places in level[] are the same.
    const int bands = opt(gnd::kOptSearchBands) == 1 ? gnd::kAnalogCommonBands : gnd::kAnalogBandCount;
    int khz[gnd::kAnalogBandCount * 8];
    for (int b = 0; b < bands; b++)
        for (int c = 0; c < 8; c++) khz[b * 8 + c] = gnd::kAnalogBands[b].mhz[c] * 1000;
    aa_search_start(khz, bands * 8);
    publish([bands](gnd::AnalogState& s) {
        s.search_active = true;
        s.search_finished = false;
        s.search_done = 0;
        s.search_total = bands * 8;
        memset(s.level, 0, sizeof s.level);
        memset(s.picture, 0, sizeof s.picture);
    });
}
void Receiver::search_cancel() {
    if (running_) aa_search_cancel();
}

int Receiver::opt(int id) const {
    std::lock_guard<std::mutex> l(m_);
    return st_.opt[id];
}

void Receiver::set_option(int id, int value) {
    if (id < 0 || id >= gnd::kAnalogOptCount) return;
    const int v = clamp_opt(id, value);
    settings_.set(opt_setting(id), v);
    publish([=](gnd::AnalogState& s) { s.opt[id] = v; });
    apply_option(id);
}

// What an option does, now: to the engine while it runs (it is given them
// all again at its start, apply_settings), the rest here.
void Receiver::apply_option(int id) {
    const int v = opt(id);
    switch (id) {
    case gnd::kOptFlip: flip_ = v != 0; return;
    case gnd::kOptDisplay: low_delay_ = v != 0; return;   // (from the next field)
    case gnd::kOptAntennas: fusion_off_ = false; return;  // (run() switches; chosen again, FUSION is tried again)
    case gnd::kOptAspect: if (running_) hal::g_analog_aspect = v; return;
    default: break;
    }
    if (!running_) return;
    switch (id) {
    // The radio's LO sits 3 MHz below the channel; AUTO leaves it there.
    case gnd::kOptFineTune: aa_set_lo_offset(-3000 + (v == gnd::kFineTuneAuto ? 0 : v * 1000)); break;
    case gnd::kOptGain: aa_set_gain(v == 0 ? -1 : 16 + 4 * v); break;   // levels 1 .. 10: gain 20 .. 56
    // (kept by the engine and sent once a radio image that can switch per line runs)
    case gnd::kOptDiversity: aa_set_diversity(v); break;
    case gnd::kOptNarrow: aa_set_narrow(v); break;
    case gnd::kOptWeakAssist: aa_set_weak_assist(v); break;
    case gnd::kOptFadeHold: aa_set_fade_hold(v); break;
    case gnd::kOptBrightness: case gnd::kOptContrast: case gnd::kOptSaturation: case gnd::kOptHue:
    case gnd::kOptGamma: case gnd::kOptBlackLevel: case gnd::kOptWhiteLevel: case gnd::kOptHighlights:
    case gnd::kOptColourTemp: case gnd::kOptTint: case gnd::kOptLevelFix:
        apply_picture();
        break;
    default: break;
    }
}

void Receiver::apply_picture() {
    static const int kSetup[] = {-1, 0, 75};   // Black Level: the standard's, 0 IRE, 7.5 IRE (tenths)
    aa_picture_t p = {};
    p.mode = 0;   // STANDARD
    p.setup = kSetup[std::clamp(opt(gnd::kOptBlackLevel), 0, 2)];
    p.brightness = opt(gnd::kOptBrightness);
    p.contrast = opt(gnd::kOptContrast);
    p.saturation = opt(gnd::kOptSaturation);
    p.hue = opt(gnd::kOptHue);
    // Gamma -5 .. 5 is the exponent 2^(-g/10); the engine takes the gamma in
    // hundredths (out = in^(100/gamma)): the same curve.
    p.gamma = (int)std::lround(100.0 * std::pow(2.0, opt(gnd::kOptGamma) / 10.0));
    p.highlights = opt(gnd::kOptHighlights);
    p.white = opt(gnd::kOptWhiteLevel);   // IRE, as the engine takes it
    p.temp = opt(gnd::kOptColourTemp);
    p.tint = opt(gnd::kOptTint);
    p.levelfix = opt(gnd::kOptLevelFix);   // (the fast decoder's; the engine's own default is OFF)
    aa_set_picture(&p);
}

void Receiver::picture_reset() {
    for (int id : gnd::kPictureOpts) set_option(id, gnd::kAnalogOpts[id].def);
    set_sharpness(2);
    set_noise_reduction(true);
    set_colour(true);
}

// The presets: each option of kPresetOpts and the receiver's own three under
// keys of preset n's (analog_preset), the preset marked as holding one.
void Receiver::preset_save(int n) {
    if (n < 1 || n > gnd::kPresetCount) return;
    const gnd::AnalogState s = state();
    for (int id : gnd::kPresetOpts) settings_.set(setting::analog_preset(n, gnd::kAnalogOpts[id].key, 0), s.opt[id]);
    settings_.set(setting::analog_preset(n, setting::analog_sharpness.key, 0), s.sharpness);
    settings_.set(setting::analog_preset(n, setting::analog_noise_reduction.key, 0), s.noise_reduction ? 1 : 0);
    settings_.set(setting::analog_preset(n, setting::analog_colour.key, 0), s.colour ? 1 : 0);
    settings_.set(setting::analog_preset_saved(n), true);
    publish([n](gnd::AnalogState& st) { st.presets_saved |= (uint8_t)(1u << (n - 1)); });
}
bool Receiver::preset_load(int n) {
    if (n < 1 || n > gnd::kPresetCount || !settings_.get(setting::analog_preset_saved(n))) return false;
    // (each read with the setting's present value as its default: a key the
    // preset lacks leaves that row as it is)
    const gnd::AnalogState s = state();
    for (int id : gnd::kPresetOpts) set_option(id, settings_.get(setting::analog_preset(n, gnd::kAnalogOpts[id].key, s.opt[id])));
    set_sharpness(std::clamp(settings_.get(setting::analog_preset(n, setting::analog_sharpness.key, s.sharpness)), 0, 3));
    set_noise_reduction(settings_.get(setting::analog_preset(n, setting::analog_noise_reduction.key, s.noise_reduction ? 1 : 0)) != 0);
    set_colour(settings_.get(setting::analog_preset(n, setting::analog_colour.key, s.colour ? 1 : 0)) != 0);
    return true;
}

// ---- the diagnostic capture ----------------------------------------------
void Receiver::diag_capture() {
    if (!running_ || state().diag == 1) return;
    if (diag_thread_.joinable()) diag_thread_.join();
    publish([](gnd::AnalogState& s) { s.diag = 1; s.diag_file[0] = 0; });
    diag_thread_ = std::thread([this] { diag_run(); });
}

// One second of the stream as the radio sends it (the raw recording the
// engine's rxfile replays), and the engine's state before and after, in
// AnalogAscention_diag_<time>.zip in the recordings folder.
void Receiver::diag_run() {
    std::lock_guard<std::mutex> l(diag_m_);
    auto done = [this](int how, const std::string& what) {
        publish([&](gnd::AnalogState& s) { s.diag = how; snprintf(s.diag_file, sizeof s.diag_file, "%s", what.c_str()); });
        printf("analog: diagnostic capture: %s\n", what.c_str());
    };
    if (!running_) { done(3, "NOT RECEIVING"); return; }
    std::string info(65536, '\0');
    size_t o = (size_t)aa_diag_info(&info[0], info.size());
    const int frames = 2600;   // about a second
    if (aa_diag_start(frames) != 0) { done(3, "NOT ENOUGH MEMORY"); return; }
    const uint8_t* raw = nullptr;
    size_t nraw = 0;
    int r = 0;
    for (int t = 0; t < 100 + frames / 100 && running_ && (r = aa_diag_poll(&raw, &nraw)) == 0; t++) usleep(50000);
    if (r != 1) { aa_diag_release(); done(3, "NO SAMPLES FROM THE RADIO"); return; }
    if (o < info.size()) o += (size_t)snprintf(&info[o], info.size() - o, "\n--- after the capture (%zu bytes)\n", nraw);
    if (o < info.size()) o += (size_t)aa_diag_info(&info[o], info.size() - o);
    info.resize(std::min(o, info.size()));
    const time_t t = time(nullptr);
    struct tm tm;
    localtime_r(&t, &tm);
    char name[64];
    strftime(name, sizeof name, "AnalogAscention_diag_%Y%m%d_%H%M%S.zip", &tm);
    // (dvr::setting::dvr_dir by its key: the DVR is a layer above this one)
    const std::string path = settings_.get(Setting<std::string>{"dvr_dir", "/media/dvr"}) + "/" + name;
    const bool ok = write_zip(path, {{"capture.aar", raw, nraw},
                                     {"engine.txt", (const uint8_t*)info.data(), info.size()}});
    aa_diag_release();
    if (ok) done(2, name);
    else { unlink(path.c_str()); done(3, "COULD NOT WRITE THE CARD"); }
}

void Receiver::apply_settings() {
    aa_set_standard(settings_.get(setting::analog_standard));
    aa_set_sharpness(settings_.get(setting::analog_sharpness));
    aa_set_noise_reduction(settings_.get(setting::analog_noise_reduction));
    aa_set_colour(settings_.get(setting::analog_colour));
    // The colour gate (no colour beside sharp edges, against rainbows on them)
    // for a weak signal only, where it is the engine's default: on a clear one
    // it left skin and sky grey around the camera's OSD letters.
    aa_set_dma_chroma_gates(20, 35, 0, 0);
    aa_set_no_signal(engine_no_signal(no_signal_.load()));
    aa_set_antenna(settings_.get(setting::analog_antenna));
    aa_tune(settings_.get(setting::analog_freq_mhz) * 1000);
    apply_option(gnd::kOptFineTune);
    apply_option(gnd::kOptGain);
    for (int id : {gnd::kOptDiversity, gnd::kOptNarrow, gnd::kOptWeakAssist, gnd::kOptFadeHold}) apply_option(id);
    apply_option(gnd::kOptAspect);
    apply_picture();
}

// ---- the pictures --------------------------------------------------------
// NV12 dumb buffers made on the display's DRM file: mapped, exported as
// dma-bufs, and their GEM handle closed at once - the renderer imports the
// dma-buf on the same file, gets the same handle back, and closes it when it
// lets the picture go (as the decoder's buffers, hal/rockchip/vdec_rk.cpp).
// The mapping and the dma-buf keep the buffer alive.
bool Receiver::make_buffers() {
    if (bufs_[0].map) return true;
    const int fd = scanout_ ? scanout_->scanout_fd() : -1;
    if (fd < 0) return false;
    for (auto& b : bufs_) {
        struct drm_mode_create_dumb c = {};
        c.width = kCols;
        c.height = kRows * 3 / 2;
        c.bpp = 8;
        if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &c) != 0) {
            fprintf(stderr, "analog: picture buffer: %s\n", strerror(errno));
            free_buffers();
            return false;
        }
        // The driver pads each line (the RK3568: to 64 bytes, 768 for 720): the
        // buffers' own pitch, the same for all of them.
        if (&b == &bufs_[0]) pitch_ = c.pitch;
        else if (c.pitch != pitch_) {
            fprintf(stderr, "analog: picture buffers of different pitches (%u, %u)\n", pitch_, c.pitch);
            free_buffers();
            return false;
        }
        struct drm_mode_map_dumb mq = {};
        mq.handle = c.handle;
        struct drm_prime_handle ph = {};
        ph.handle = c.handle;
        ph.flags = DRM_CLOEXEC | DRM_RDWR;
        const bool ok = ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mq) == 0 && ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph) == 0;
        void* p = ok ? mmap(nullptr, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mq.offset) : MAP_FAILED;
        struct drm_gem_close gc = {};
        gc.handle = c.handle;
        ioctl(fd, DRM_IOCTL_GEM_CLOSE, &gc);
        if (p == MAP_FAILED) {
            if (ok) close(ph.fd);
            fprintf(stderr, "analog: picture buffer map: %s\n", strerror(errno));
            free_buffers();
            return false;
        }
        b.map = (uint8_t*)p;
        b.size = c.size;
        b.fd = ph.fd;
        b.token = std::make_shared<int>(0);
        memset(b.map, 16, (size_t)pitch_ * kRows);                       // black
        memset(b.map + (size_t)pitch_ * kRows, 128, (size_t)pitch_ * kRows / 2);
    }
    return true;
}

void Receiver::free_buffers() {
    for (auto& b : bufs_) {
        if (b.map) munmap(b.map, b.size);
        if (b.fd >= 0) close(b.fd);
        b = Buffer();
    }
}

// A buffer no picture on its way to the screen, or on it, is made from.
int Receiver::free_buffer() const {
    for (int i = 0; i < kBuffers; i++)
        if (i != last_queued_ && bufs_[i].token.use_count() == 1) return i;
    return -1;
}

uint64_t Receiver::queue(int b, int vis, bool complete, uint64_t pts, bool early, uint64_t rows_in_us) {
    auto du = std::make_shared<DecodedUnit>();
    const uint64_t now = get_time_us();
    du->pts = pts ? pts : ++seq_;
    du->width = kCols;
    du->height = (uint32_t)vis;
    du->recv_ts = du->dec_start_ts = du->dec_end_ts = now;
    if (rows_in_us) du->dec_end_ts = rows_in_us;
    du->tx_encode_delay_us = 0;
    du->tx_processing_delay_us = kAirUnknown;
    du->is_keyframe = true;              // every field stands alone (and the HUD's reveal waits for one)
    du->frame_ref = bufs_[b].token;
    du->drm_pixel_format = DRM_FORMAT_NV12;
    du->pitches[0] = du->pitches[1] = pitch_;
    du->offsets[1] = pitch_ * kRows;
    du->has_prime_fd = true;
    du->prime_fd = bufs_[b].fd;
    du->buf_epoch = 0xA0A0u;
    du->early = early;   // (lowest delay's parts are shown as they are: the renderer copies them, FrontBuffer)
    if (early || rows_in_us) {
        // LOW DELAY: rows as they come, the last one in at bottom_eta_us
        // (kept current by rows_line).
        du->row_us = line_us_;
        du->bottom_eta_us = rows_eta_;
    }
    memset(du->data, 0, sizeof du->data);
    memset(du->linesize, 0, sizeof du->linesize);
    du->data[0] = bufs_[b].map;
    du->data[1] = bufs_[b].map + (size_t)pitch_ * kRows;
    du->linesize[0] = du->linesize[1] = (int)pitch_;
    if (complete && ltrace::on()) {
        // The latency trace (base/ltrace.hpp, tools/ltrace.py): the field's
        // first row handed over by the engine (kCap; there is no air unit
        // here) and its last (kDecOut). Its flip: kRender / kFlipDone.
        ltrace::rec(ltrace::kCap, row0_us_, (uint32_t)du->pts, row0_us_);
        ltrace::rec(ltrace::kDecOut, du->dec_end_ts, (uint32_t)du->pts, 0);
    }
    if (complete) {
        // The display's lock times the screen to the fields: each one's
        // completion is its capture stamp (display/display_lock.cpp).
        auto st = std::make_shared<SliceTimes>();
        st->height = (uint32_t)vis;
        st->frame_cap_us = now;
        st->key = true;
        st->complete = true;
        du->slices = st;
    }
    last_queued_ = b;
    const uint64_t n = du->pts;
    sink_->queue_frame(du);
    return n;
}

// No picture, and nothing goes to the screen. IDLE SCREEN: from a second
// without one - the HUD shows its idle screen (OSD::analog_ready_screen), and
// the first picture after it brings the HUD's warp back into it. LAST
// PICTURE: at once, so the last picture locked stays - the engine's fields go
// on after the lock is lost (it tracks the noise a while as if it were a
// picture), and they put the snow on screen. SNOW: never.
bool Receiver::withhold() const {
    const int mode = no_signal_.load(std::memory_order_relaxed);
    if (mode == base::kNoSignalSnow) return false;
    const uint64_t since = unlocked_since_us_.load(std::memory_order_relaxed);
    return since && (mode == base::kNoSignalLast || get_time_us() >= since + kWithholdAfterUs);
}

// Called on the engine's tracking thread: copy, hand over, return.
void Receiver::on_field(const uint8_t* l, int lines, int pal, double line_us) {
    const int fa = first_active(pal), vis = visible(pal);
    if (line_us > 50 && line_us < 80) line_us_ = line_us;
    if (rows_buf_ >= 0) {
        // LOW DELAY: its rows are in already (rows_line). Those that never
        // came (a field handed over early, on a weak signal) from the engine's
        // buffer - the previous field's there - as the copy below takes them;
        // black only past the lines it has.
        const int b = rows_buf_;
        rows_buf_ = -1;
        uint8_t* y = bufs_[b].map;
        uint8_t* uv = y + (size_t)pitch_ * kRows;
        for (int r = rows_last_ + 1; r < vis; r++) {
            uint8_t* d = y + (size_t)r * pitch_;
            if (fa + r < lines) memcpy(d, l + (size_t)(fa + r) * kCols, kCols);
            else memset(d, 16, kCols);
        }
        const uint8_t* ch = aa_field_chroma();
        for (int j = (rows_last_ + 2) / 2; j < vis / 2; j++) {
            const int s0 = fa + 2 * j;
            uint8_t* d = uv + (size_t)j * pitch_;
            if (s0 < lines) memcpy(d, ch + (size_t)(s0 & ~1) * kCols, kCols);
            else memset(d, 128, kCols);
        }
        queue(b, shown(pal), true, rows_pts_, false, rows_last_us_ ? rows_last_us_ : get_time_us());
        return;
    }
    if (lowest_delay_ ? withheld_ : withhold()) { rows_since_ = 0; return; }
    if (lowest_delay_) {
        // The lines are in already (on_line): the rest of the field's rows.
        queue(line_buf_, shown(pal), true);
        rows_since_ = 0;
        return;
    }
    const int b = free_buffer();
    if (b < 0) return;   // every buffer still on its way: this field is dropped
    uint8_t* y = bufs_[b].map;
    uint8_t* uv = y + (size_t)pitch_ * kRows;
    const uint8_t* ch = aa_field_chroma();
    // Flip: each row into the one it has upside down - as it is copied, not
    // swapped afterwards: the buffers are the display's, uncached, and
    // reading them back is slow enough to lose fields.
    const bool flip = flip_.load(std::memory_order_relaxed);
    for (int r = 0; r < vis; r++) {
        const int src = fa + r;
        uint8_t* d = y + (size_t)(flip ? vis - 1 - r : r) * pitch_;
        if (src < lines) memcpy(d, l + (size_t)src * kCols, kCols);
        else memset(d, 16, kCols);
    }
    for (int j = 0; j < vis / 2; j++) {   // chroma is made on the even rows
        const int s0 = fa + 2 * j;
        uint8_t* d = uv + (size_t)(flip ? vis / 2 - 1 - j : j) * pitch_;
        if (s0 < lines) memcpy(d, ch + (size_t)(s0 & ~1) * kCols, kCols);
        else memset(d, 128, kCols);
    }
    queue(b, shown(pal), true);
}

// Lowest delay: each line into the one buffer as it comes; the renderer
// copies the whole buffer into the screen's, so what is not written yet is the
// previous field's - as on any screen scanned without a sync.
void Receiver::on_line(int row, const uint8_t* px, int pal) {
    const int r = row - first_active(pal), vis = visible(pal);
    if (r < 0 || r >= vis) return;
    if (r == 0 && ltrace::on()) row0_us_ = get_time_us();
    if (!lowest_delay_) { rows_line(r, row, px, pal); return; }
    if (r == 0) withheld_ = withhold();   // (decided at each field's top)
    if (withheld_) return;
    uint8_t* y = bufs_[line_buf_].map;
    // Flip: each line into the row it has upside down.
    const bool flip = flip_.load(std::memory_order_relaxed);
    memcpy(y + (size_t)(flip ? vis - 1 - r : r) * pitch_, px, kCols);
    if (!(r & 1)) {   // the colour of a row pair is made on its even row
        uint8_t* uv = y + (size_t)pitch_ * kRows;
        memcpy(uv + (size_t)(flip ? vis / 2 - 1 - r / 2 : r / 2) * pitch_,
               aa_field_chroma() + (size_t)(row & ~1) * kCols, kCols);
    }
    if (++rows_since_ >= kRowsPerPart && r + 1 < vis) {
        rows_since_ = 0;
        queue(line_buf_, shown(pal), false);
    }
}

// LOW DELAY: each row into this field's own buffer as it comes; at its first
// row the field goes to the renderer as an early picture, which puts it up
// before its last row is in where every row will be in before the scan-out
// reaches it (display/rows_race.hpp) - and only while Refresh Sync holds the
// screen to the fields; else its whole one goes up at its end (on_field), as
// with WHOLE FIELDS. Not with Flip (the first rows would be the screen's
// last) and not on a field held back for No Signal: copied whole at its end.
void Receiver::rows_line(int r, int row, const uint8_t* px, int pal) {
    const uint64_t now = get_time_us();
    if (r == 0) {
        rows_buf_ = -1;
        if (!rows_wanted() || withhold()) return;
        rows_buf_ = free_buffer();
        if (rows_buf_ < 0) return;   // every buffer still on its way: copied at its end, or dropped there
        rows_last_ = -1;
        rows_last_us_ = 0;
    }
    if (rows_buf_ < 0 || r <= rows_last_) return;
    uint8_t* y = bufs_[rows_buf_].map;
    memcpy(y + (size_t)r * pitch_, px, kCols);
    if (!(r & 1))   // the colour of a row pair is made on its even row
        memcpy(y + (size_t)pitch_ * kRows + (size_t)(r / 2) * pitch_, aa_field_chroma() + (size_t)(row & ~1) * kCols, kCols);
    rows_last_ = r;
    rows_last_us_ = now;
    // When the last row shown will be in, from this one at the line's pace.
    const uint64_t eta = now + (uint64_t)((shown(pal) - 1 - r) * line_us_);
    if (r == 0) {
        rows_eta_ = std::make_shared<std::atomic<uint64_t>>(eta);
        rows_pts_ = queue(rows_buf_, shown(pal), false, 0, true);
    } else if (r % kRowsPerPart == 0) {
        rows_eta_->store(eta, std::memory_order_relaxed);
    }
}

// ---- the session ---------------------------------------------------------
void Receiver::poll_engine() {
    aa_status_t s;
    aa_get_status(&s);
    aa_search_t q;
    aa_search_get(&q);
    // The lock as everything below and the HUD take it: noise the engine locks
    // to for a moment on an empty channel is no picture (picture_seen.hpp).
    if (const int khz = aa_tuned_khz(); khz > 0 && !q.active && std::abs(khz / 1000 - seen_mhz_) > 4) {
        seen_mhz_ = khz / 1000;   // (more than Fine Tune moves it: another channel)
        seen_.reset();
    }
    const bool locked = seen_.update(s.locked != 0, s.cn_db, get_time_us());
    // Since when there has been no picture, for No Signal (withhold).
    if (locked) unlocked_since_us_.store(0, std::memory_order_relaxed);
    else if (!unlocked_since_us_.load(std::memory_order_relaxed)) unlocked_since_us_.store(get_time_us(), std::memory_order_relaxed);
    const bool can_hold = aa_can_force_antenna() != 0;
    const bool can_div = aa_can_diversity_scheme() != 0;
    // Steadiness: the line locks the engine lost a second (its sync slipping
    // on a weak or broken-up signal), over about 2 s (a poll is 50 ms).
    {
        const double d = loss_seen_ && s.lock_losses >= loss_seen_ ? (double)(s.lock_losses - loss_seen_) : 0.0;
        loss_seen_ = s.lock_losses;
        loss_rate_ += (d / 0.05 - loss_rate_) / 40.0;
    }
    // Antenna A's share, over the last few seconds of a picture (a poll is
    // 50 ms: a time constant of about 3 s).
    if (locked) ant_a_ = ant_a_ < 0 ? (s.antenna == 0 ? 1.0f : 0.0f) : ant_a_ + ((s.antenna == 0 ? 1.0f : 0.0f) - ant_a_) / 64.0f;
    // The display lock and the screen mode follow the camera's rate.
    if (locked) {
        g_camera_lines.store(visible(s.pal), std::memory_order_relaxed);
        g_camera_rows_race.store(rows_wanted() ? 1 : 0, std::memory_order_relaxed);
        g_camera_fps.store(s.pal ? 50 : 60, std::memory_order_release);
    }
    // The state as it is now; published only when something the HUD shows
    // changed - each publish wakes the HUD for a frame. The signal figures
    // (they move at every poll) at most twice a second.
    gnd::AnalogState a = state();
    const gnd::AnalogState was = a;
    a.locked = locked;
    a.pal = s.pal != 0;
    a.antenna = s.antenna;
    a.can_hold_antenna = can_hold;
    a.can_diversity = can_div;
    a.freq_mhz = aa_tuned_khz() > 0 && !q.active ? (aa_tuned_khz() + 500) / 1000 : a.freq_mhz;
    a.search_active = q.active != 0;
    a.search_finished = q.finished != 0;
    a.search_done = q.done;
    a.search_total = q.total;
    memcpy(a.level, q.level, std::min(sizeof a.level, sizeof q.level));
    memset(a.picture, 0, sizeof a.picture);
    for (int i = 0; i < q.n_hits; i++)
        if (q.hit[i].index >= 0 && q.hit[i].index < gnd::kAnalogSearchMax && q.hit[i].has_picture)
            a.picture[q.hit[i].index] = 1;
    const bool changed = a.locked != was.locked || a.pal != was.pal || a.antenna != was.antenna ||
                         a.can_hold_antenna != was.can_hold_antenna || a.can_diversity != was.can_diversity ||
                         a.freq_mhz != was.freq_mhz ||
                         a.search_active != was.search_active || a.search_finished != was.search_finished ||
                         a.search_done != was.search_done || memcmp(a.level, was.level, sizeof a.level) != 0 ||
                         memcmp(a.picture, was.picture, sizeof a.picture) != 0;
    const uint64_t now = get_time_us();
    if (!changed && now - signal_published_us_ < 500000) return;
    signal_published_us_ = now;
    a.cn_db = (float)s.cn_db;
    a.quality = locked ? quality_of(s.cn_db) : 0;
    a.lock_losses = s.lock_losses;
    a.blocks_dropped = s.blocks_dropped;
    a.frames_lost = s.frames_lost;
    a.gain_now = s.gain;
    a.ant_a_pct = ant_a_ < 0 ? -1 : (int)(ant_a_ * 100.0f + 0.5f);
    // Full with no line lock lost lately, half at 4 a second; none without a picture.
    a.steady_pct = locked ? (int)(100.0 / (1.0 + loss_rate_ / 4.0) + 0.5) : 0;
    {
        aa_colour_info_t ci = {};
        aa_colour_info(&ci);
        a.burst_locked = locked && ci.burst_locked;
        const double nominal = s.pal ? 4433618.75 : 3579545.45;   // the standards' subcarriers
        a.sc_off_hz = ci.sc_hz > 0 ? (float)(ci.sc_hz - nominal) : 0.0f;
    }
    publish([&](gnd::AnalogState& st) {
        // (only the receiver's own figures: a setting changed meanwhile stays)
        st.locked = a.locked; st.pal = a.pal; st.antenna = a.antenna; st.can_hold_antenna = a.can_hold_antenna;
        st.can_diversity = a.can_diversity;
        st.freq_mhz = a.freq_mhz; st.search_active = a.search_active; st.search_finished = a.search_finished;
        st.search_done = a.search_done; st.search_total = a.search_total;
        memcpy(st.level, a.level, sizeof st.level); memcpy(st.picture, a.picture, sizeof st.picture);
        st.cn_db = a.cn_db; st.quality = a.quality; st.lock_losses = a.lock_losses; st.blocks_dropped = a.blocks_dropped;
        st.frames_lost = a.frames_lost; st.gain_now = a.gain_now; st.ant_a_pct = a.ant_a_pct;
        st.steady_pct = a.steady_pct;
        st.burst_locked = a.burst_locked; st.sc_off_hz = a.sc_off_hz;
    });
}

// RADIO > Antennas FUSION, and the pair stream's image there.
bool Receiver::fusion_wanted() const {
    std::lock_guard<std::mutex> l(m_);
    return st_.can_fusion && st_.opt[gnd::kOptAntennas] == 1;
}
// The pair stream did not start: SELECT until the row is set again or the
// next session.
void Receiver::fusion_failed(const std::string& why) {
    fprintf(stderr, "analog: Antennas FUSION: %s: SELECT (the DMA stream's image)\n", why.c_str());
    fusion_off_ = true;
    publish([](gnd::AnalogState& s) { snprintf(s.error, sizeof s.error, "FUSION DID NOT START: SELECT"); });
}

void Receiver::run(const std::atomic<bool>& stop) {
    ordinary_scheduling();
    // Leaving analog: the screen's mode back to what the HD link's camera gets
    // (DrmDevice::check_follow_camera; g_camera_rows_race).
    struct NoRace { ~NoRace() { g_camera_rows_race.store(0, std::memory_order_relaxed); } } no_race;
    fusion_off_ = false;
    publish([this](gnd::AnalogState& s) { s.can_fusion = fusion_installed(paths_); s.fusion = false; });
    auto fail = [this](const std::string& why) {
        fprintf(stderr, "analog: %s: staying in HD\n", why.c_str());
        want_ = false;
        publish([&](gnd::AnalogState& s) {
            s.mode = gnd::ANALOG_OFF;
            snprintf(s.error, sizeof s.error, "%s", why.c_str());
        });
    };
    publish([](gnd::AnalogState& s) { s.mode = gnd::ANALOG_ENTERING; s.error[0] = 0; });
    printf("analog: entering analog mode (%d MHz)\n", settings_.get(setting::analog_freq_mhz));
    if (!sink_ || !make_buffers()) { fail("no picture buffers"); return; }
    // RADIO > Antennas FUSION: the pair stream's image; where it does not come
    // up, the DMA stream's (SELECT) - as AnalogAscention's ctl does.
    bool fuse = fusion_wanted();
    std::string image = fuse ? paths_.image_fuse : radio_image(paths_);
    std::string why = enter(sys_, settings_.get(setting::analog_freq_mhz) * 1000, paths_, image);
    if (!why.empty() && fuse) {
        fusion_failed(why);
        fuse = false;
        image = radio_image(paths_);
        why = enter(sys_, settings_.get(setting::analog_freq_mhz) * 1000, paths_, image);
    }
    if (!why.empty()) { fail(why); return; }
    aa_config_t cfg;
    aa_config_default(&cfg);
    // The DMA stream where its radio image is installed (enter() loaded it):
    // the engine's fast decoder, as AnalogAscention's own receiver runs.
    cfg.sample_path = dma_stream(paths_) ? 1 : 0;
    g_rx = this;
    // (the lines as they come: lowest delay's parts, LOW DELAY's rows)
    const aa_sink_t sink = {field_cb, line_cb, nullptr};
    // The engine on the image loaded. The pair stream: told by
    // AA_FUSION_LOADED (the engine's switch for it, read by aa_start); where
    // it does not start, the radio reloaded with the DMA stream's image and
    // the engine started again, SELECT.
    // The radio's interrupt follows the image that streams (radio_irq_for).
    auto start = [&](bool pair) {
        setenv("AA_FUSION_LOADED", pair ? "1" : "0", 1);
        if (aa_start(&cfg, &sink) != 0) return false;
        if (!pair || aa_fusion_active()) {
            radio_irq_for(sys_, pair ? paths_.image_fuse : radio_image(paths_), paths_);
            return true;
        }
        aa_stop();
        fusion_failed("the pair stream did not start");
        setenv("AA_FUSION_LOADED", "0", 1);
        const bool ok = reload(radio_image(paths_), paths_).empty() && aa_start(&cfg, &sink) == 0;
        if (ok) radio_irq_for(sys_, radio_image(paths_), paths_);
        return ok;
    };
    if (!start(fuse)) {
        g_rx = nullptr;
        arlink_set_heartbeat(120);
        leave(sys_, paths_);
        fail("the receiver did not start");
        return;
    }
    running_ = true;
    apply_settings();
    publish([](gnd::AnalogState& s) { s.mode = gnd::ANALOG_ON; s.fusion = aa_fusion_active() != 0; });
    printf("analog: receiving (%s, %s)\n", lowest_delay_ ? "lowest delay: lines as they come"
                                         : low_delay_ ? "LOW DELAY: fields up as their rows come where Refresh Sync holds, else whole"
                                                      : "whole fields",
           aa_fusion_active() ? "DMA stream, the two-antenna pair stream (Antennas FUSION)"
                              : cfg.sample_path ? "DMA stream" : "CPU path");
    uint64_t asked_us = 0;   // RADIO > Antennas changed then (0: as running)
    bool switch_failed = false;
    while (want_ && !stop) {
        usleep(50000);
        poll_engine();
        // Antennas changed: once the row has been left alone a second, the
        // engine stopped, the radio reloaded with the other image (no HD in
        // between) and the engine started again.
        const bool want_pair = fusion_wanted(), pair = aa_fusion_active() != 0;
        if (want_pair == pair || (want_pair && fusion_off_)) { asked_us = 0; continue; }
        const uint64_t now = get_time_us();
        if (!asked_us) asked_us = now;
        if (now - asked_us < 1000000) continue;
        asked_us = 0;
        printf("analog: Antennas %s - the radio restarts\n", want_pair ? "FUSION" : "SELECT");
        publish([](gnd::AnalogState& s) { s.mode = gnd::ANALOG_ENTERING; s.locked = false; s.quality = 0; });
        running_ = false;
        { std::lock_guard<std::mutex> wait_for_capture(diag_m_); }
        aa_stop();
        std::string r = reload(want_pair ? paths_.image_fuse : radio_image(paths_), paths_);
        bool ok = r.empty() && start(want_pair);
        if (!r.empty() && want_pair) {
            fusion_failed(r);
            ok = reload(radio_image(paths_), paths_).empty() && start(false);
        }
        if (!ok) {
            fprintf(stderr, "analog: the receiver did not start again after the Antennas change\n");
            switch_failed = true;
            break;   // (left below)
        }
        running_ = true;
        apply_settings();
        publish([](gnd::AnalogState& s) { s.mode = gnd::ANALOG_ON; s.fusion = aa_fusion_active() != 0; });
        printf("analog: receiving again (%s)\n", aa_fusion_active() ? "the two-antenna pair stream" : "DMA stream");
    }
    publish([](gnd::AnalogState& s) { s.mode = gnd::ANALOG_LEAVING; s.locked = false; s.quality = 0; });
    printf("analog: leaving analog mode\n");
    hal::g_analog_aspect = -1;   // the HD picture has the whole rectangle
    running_ = false;
    { std::lock_guard<std::mutex> wait_for_capture(diag_m_); }   // a capture under way stops at running_, then lets go
    aa_stop();
    g_rx = nullptr;
    // The engine turned the client's heartbeat off (its echoes cost stream
    // time); the HD link that comes next needs it.
    arlink_set_heartbeat(120);
    sink_->request_flush();   // the pictures in flight let go of our buffers
    // kestrel-gnd stopping (S70kestrel stop: SIGINT, kill -9 6 s later): the
    // system put back now, the radio's reload (bb_only.sh, seconds) left to
    // finish on its own - the rest of the shutdown (the recording closed, the
    // settings written) must not wait for it.
    const bool stopping = stop;
    const std::string back = leave(sys_, paths_, !stopping);
    if (!back.empty()) fprintf(stderr, "analog: %s\n", back.c_str());
    else if (stopping) printf("analog: stopping - the radio is reloaded with its normal firmware in the background\n");
    want_ = false;
    publish([&](gnd::AnalogState& s) {
        s.mode = gnd::ANALOG_OFF;
        s.search_active = false;
        s.fusion = false;
        if (!back.empty()) snprintf(s.error, sizeof s.error, "RADIO DID NOT COME BACK");
        else if (switch_failed) snprintf(s.error, sizeof s.error, "ANTENNAS: THE RECEIVER DID NOT RESTART");
    });
}

}  // namespace analog
