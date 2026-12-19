#include "platform/pwm_beeper.hpp"
#include <pthread.h>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <unistd.h>
#include <vector>

namespace platform {
namespace {
// 0, or the errno of the failed open/write.
int write_error(const std::string &path, unsigned value) {
    // O_TRUNC as a shell's > has it: sysfs ignores it; a test's plain file
    // keeps only the value written.
    const int fd = open(path.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0) return errno;
    const auto text = std::to_string(value);
    const ssize_t n = write(fd, text.data(), text.size());
    const int err = n == ssize_t(text.size()) ? 0 : n < 0 ? errno : EIO;
    close(fd);
    return err;
}
bool write_value(const std::string &path, unsigned value) { return write_error(path, value) == 0; }

unsigned env_duty(unsigned fallback) {
    const char *text = getenv("KESTREL_BEEP_DUTY");
    if (!text || !*text) return fallback;
    char *end = nullptr;
    const long value = strtol(text, &end, 10);
    if (*end || value < 0) return fallback;
    return value > 50 ? 50 : unsigned(value);
}

// The pin millivolts on a variant-selecting ADC channel, or -1.
int variant_mv(const bsp::AdcChannel &adc, const std::string &sysfs) {
    if (!*adc.path || adc.full_raw <= 0) return -1;
    std::string path(adc.path);
    if (sysfs != "/sys" && path.rfind("/sys/", 0) == 0) path = sysfs + path.substr(4);
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return -1;
    int raw = -1;
    const bool ok = fscanf(f, "%d", &raw) == 1;
    fclose(f);
    return ok && raw >= 0 ? bsp::adc_mv(adc, raw) : -1;
}
}  // namespace

PwmBeeper::PwmBeeper(const bsp::Beeper &beeper, bool reclaim, std::string sysfs) : sysfs_(std::move(sysfs)) {
    const char *startup = getenv("KESTREL_BEEP_STARTUP");
    startup_stock_ = startup && std::string(startup) == "stock";
    const char *battery = getenv("KESTREL_BEEP_BATTERY");
    battery_enabled_ = !(battery && std::string(battery) == "0");
    // The variant's beeper where the BSP has one and this unit is that variant.
    const bsp::BeeperPwm *pwm = &beeper.pwm;
    const int mv = variant_mv(beeper.variant_adc, sysfs_);
    if (mv >= 0 && *beeper.variant_pwm.controller && mv >= beeper.variant_min_mv && mv < beeper.variant_max_mv)
        pwm = &beeper.variant_pwm;
    // Which board the reading named, so a wrong pick shows in the log, not as silence.
    if (*beeper.variant_adc.path)
        printf("panel: board variant %s (%s: %d mV, %d-%d mV is the variant)\n",
               pwm == &beeper.variant_pwm ? "yes" : "no", beeper.variant_adc.path, mv,
               beeper.variant_min_mv, beeper.variant_max_mv);
    if (!*pwm->controller) return;   // no beeper on this box
    duty_pct_ = env_duty(pwm->duty_pct);
    ready_ = duty_pct_ && start(*pwm, reclaim);
    printf("panel: beeper=%s %s duty=%u%%\n", ready_ ? "ready" : "unavailable", pwm->controller, duty_pct_);
    if (ready_) thread_ = std::thread([this] { run(); });
}

PwmBeeper::~PwmBeeper() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
    if (owned_) {
        off();
        write_value(chip_ + "/unexport", channel_);
    }
}

bool PwmBeeper::available() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ready_;
}

bool PwmBeeper::off() { return write_value(channel_path_ + "/enable", 0); }

bool PwmBeeper::set_period(unsigned period_ns) {
    if (current_period_ns_ == period_ns) return true;
    const bool ok = off() && write_value(channel_path_ + "/duty_cycle", 0) &&
                    write_value(channel_path_ + "/period", period_ns) &&
                    write_value(channel_path_ + "/duty_cycle", period_ns * duty_pct_ / 100);
    if (ok) current_period_ns_ = period_ns;
    return ok;
}

// The controller is found by its device's name (/sys/class/pwm/pwmchipN/device
// -> .../1002000.pwm): pwmchip numbers follow probe order, not the board.
bool PwmBeeper::start(const bsp::BeeperPwm &pwm, bool reclaim) {
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(sysfs_ + "/class/pwm", ec)) {
        const auto device = std::filesystem::canonical(entry.path() / "device", ec);
        if (ec || device.filename() != pwm.controller) continue;
        chip_ = entry.path();
        channel_ = pwm.channel;
        channel_path_ = chip_ + "/pwm" + std::to_string(channel_);
        period_ns_ = pwm.period_ns;
        alert_period_ns_ = pwm.alert_period_ns ? pwm.alert_period_ns : pwm.period_ns;
        // An export already there is someone else's - unless this process
        // holds the panel, when it is a dead kestrel-gnd's (a crash or a
        // SIGKILL leaves it exported with nobody to unexport it).
        const int err = write_error(chip_ + "/export", channel_);
        if (err == EBUSY && reclaim && std::filesystem::is_directory(channel_path_, ec))
            fprintf(stderr, "panel: reclaiming the beeper PWM an earlier run left exported\n");
        else if (err)
            return false;
        owned_ = true;
        controller_ = pwm.controller;
        return set_period(period_ns_);
    }
    return false;
}

void PwmBeeper::play(Tone tone) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ready_ || stop_) return;
    if (tone == Tone::LowBattery || tone == Tone::CriticalBattery) {
        if (!battery_enabled_) return;
        // Binding and its success are not talked over.
        const auto pairing = [](std::optional<Tone> t) { return t && (*t == Tone::Binding || *t == Tone::Success); };
        if (pairing(tone_) || pairing(playing_)) return;
    }
    // Notifications preempt clicks; a click during a notification is dropped.
    if (tone == Tone::Click && (tone_ || (playing_ && *playing_ != Tone::Click))) return;
    tone_ = tone;
    wake_.notify_all();
}

void PwmBeeper::quiet() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (tone_ == Tone::Binding) tone_.reset();
    if (playing_ == Tone::Binding) cancel_ = true;
    wake_.notify_all();
}

std::vector<PwmBeeper::Step> PwmBeeper::pattern(Tone tone) const {
    const auto repeat = [](int count, int on_ms, int off_ms) {
        std::vector<Step> p(count, Step{on_ms, off_ms});
        p.back().off_ms = 0;
        return p;
    };
    switch (tone) {
    case Tone::Click: return repeat(1, 100, 0);
    case Tone::Binding: return repeat(120, 100, 430);
    case Tone::Success: return repeat(1, 1500, 0);
    case Tone::Failure: return repeat(3, 200, 100);
    case Tone::LowBattery: return repeat(1, 200, 0);
    case Tone::CriticalBattery: return repeat(3, 200, 100);
    case Tone::RecordStart: return repeat(1, 150, 0);
    case Tone::RecordStop: return repeat(2, 150, 120);
    case Tone::Startup:
        if (startup_stock_) return repeat(1, 1500, 0);
        // "Lock-on": two pings searching, then a rising chirp as the link
        // locks, landing on the box's own pitch (its transducer's loudest).
        return {{40, 70, -12}, {40, 180, -12}, {55, 20, -9}, {55, 20, -5}, {55, 40, -2}, {300, 0, 0}};
    }
    return repeat(1, 100, 0);
}

unsigned PwmBeeper::step_period(unsigned base_ns, int semitones) {
    return semitones ? unsigned(std::lround(base_ns / std::exp2(semitones / 12.0))) : base_ns;
}

void PwmBeeper::run() {
    pthread_setname_np(pthread_self(), "beeper");
    std::unique_lock<std::mutex> lock(mutex_);
    const auto preempted = [this] { return stop_ || cancel_ || (tone_ && *tone_ != Tone::Click); };
    while (!stop_) {
        wake_.wait(lock, [this] { return stop_ || tone_.has_value(); });
        if (stop_) break;
        playing_ = tone_;
        cancel_ = false;
        const auto steps = pattern(*tone_);
        tone_.reset();
        const unsigned base = *playing_ == Tone::CriticalBattery ? alert_period_ns_ : period_ns_;
        if (!set_period(base)) { fail(); return; }
        for (const auto &step : steps) {
            if (stop_) break;
            if (!set_period(step_period(base, step.semitones))) { fail(); return; }
            if (!write_value(channel_path_ + "/enable", 1)) { fail(); return; }
            const bool interrupted = wake_.wait_for(lock, std::chrono::milliseconds(step.on_ms), preempted);
            if (!off()) { fail(); return; }
            if (interrupted) break;
            if (step.off_ms > 0 && wake_.wait_for(lock, std::chrono::milliseconds(step.off_ms), preempted)) break;
        }
        playing_.reset();
    }
    off();
}

void PwmBeeper::fail() {
    fprintf(stderr, "panel: beeper PWM write failed; beeper off\n");
    off();
    ready_ = false;
    tone_.reset();
    playing_.reset();
}

}  // namespace platform
