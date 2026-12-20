#include "platform/ascent_panel.hpp"
#include <pthread.h>
#include "platform/panel_beeper.hpp"
#include "bsp/bsp.hpp"
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <linux/gpio.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <mutex>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>

namespace platform {
namespace {
namespace board = bsp::ascent_panel;
using Clock = std::chrono::steady_clock;
uint64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}
struct Fd {
    int value = -1;
    ~Fd() {
        if (value >= 0)
            close(value);
    }
};
// Device-tree compatible list (NUL-separated); the panel is board wiring.
bool board_is(const char *compatible) {
    std::ifstream file("/proc/device-tree/compatible", std::ios::binary);
    const std::string list((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    for (size_t at = 0; at < list.size();) {
        const size_t end = list.find('\0', at);
        if (list.compare(at, (end == std::string::npos ? list.size() : end) - at, compatible) == 0)
            return true;
        if (end == std::string::npos)
            break;
        at = end + 1;
    }
    return false;
}
// The evdev node whose device name matches, opened read-only.
int open_evdev(const char *name) {
    for (unsigned i = 0; i < 32; ++i) {
        const int fd = open(("/dev/input/event" + std::to_string(i)).c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        char got[64]{};
        if (ioctl(fd, EVIOCGNAME(sizeof(got) - 1), got) >= 0 && std::string(got) == name)
            return fd;
        close(fd);
    }
    return -1;
}
bool key_down(const unsigned long *bits, unsigned code) {
    const unsigned width = 8 * sizeof(unsigned long);
    return (bits[code / width] >> (code % width)) & 1;
}
// A polled evdev board's keys, one at a time as the Gnd485's ADC reports its
// own: the first held in the board's order wins.
PanelKey gpio_keys_key(int fd, bool &ok, const board::Button *buttons, unsigned count) {
    unsigned long bits[(KEY_MAX + 8 * sizeof(unsigned long)) / (8 * sizeof(unsigned long))]{};
    ok = ioctl(fd, EVIOCGKEY(sizeof(bits)), bits) >= 0;
    if (!ok)
        return PanelKey::None;
    for (unsigned i = 0; i < count; ++i)
        if (key_down(bits, buttons[i].code))
            return buttons[i].key;
    return PanelKey::None;
}
} // namespace

struct AscentPanel::Impl {
    Fd adc, gpio, keys;
    const char *adc_path = nullptr; // retry open in poll (see there)
    uint16_t adc_address = 0;
    uint8_t adc_register = 0;
    board::Key (*decode)(uint16_t) = nullptr;
    const board::Button *keys_buttons = nullptr; // the polled board's key map
    unsigned keys_count = 0;
    std::unique_ptr<BoxBeeper> beeper;
    std::mutex mutex;
    std::condition_variable wake;
    bool stop = false;
    std::vector<PanelEvent> events;
    std::thread inputs;
    // The polled-GPIO boards: the device tree names the board, its block in
    // bsp/ascent_panel.hpp names the evdev device and the key map.
    void open_polled_keys(const char *label, const char *device, const board::Button *buttons, unsigned count) {
        keys.value = open_evdev(device);
        // Another kestrel-gnd holding the keys gets them, as with the ADC.
        if (keys.value >= 0 && flock(keys.value, LOCK_EX | LOCK_NB) != 0) {
            close(keys.value);
            keys.value = -1;
        }
        if (keys.value >= 0) {
            keys_buttons = buttons;
            keys_count = count;
        }
        printf("panel: %s keys=%s\n", label, keys.value >= 0 ? "ready" : "unavailable");
    }
    Impl() {
        if (board_is(board::steadydigital::compatible)) {
            open_polled_keys("SteadyDigital", board::steadydigital::keys_device, board::steadydigital::buttons,
                             std::size(board::steadydigital::buttons));
        } else if (board_is(board::draco::compatible)) {
            open_polled_keys("Draco", board::draco::keys_device, board::draco::buttons, std::size(board::draco::buttons));
        } else if (board_is(board::gnd485::compatible)) {
            open_gnd485();
        } else if (board_is(board::gnd401::compatible)) {
            open_gnd401();
        } else {
            printf("panel: no front panel known for this board\n");
        }
        try {
            inputs = std::thread([this] { pthread_setname_np(pthread_self(), "panel"); poll(); });
        } catch (...) {
            finish();
            throw;
        }
    }
    void open_adc(const char *path, uint16_t address, uint8_t reg, board::Key (*decode_fn)(uint16_t)) {
        adc_path = path;
        adc_address = address;
        adc_register = reg;
        decode = decode_fn;
        adc.value = open(path, O_RDWR | O_CLOEXEC);
        // Prevent another Kestrel instance consuming the same ADC presses.
        if (adc.value >= 0 && flock(adc.value, LOCK_EX | LOCK_NB) != 0) {
            close(adc.value);
            adc.value = -1;
        }
    }
    void open_gnd485() {
        open_adc(board::gnd485::adc_device, board::gnd485::adc_address, board::gnd485::adc_register,
                 board::gnd485::decode);
        for (unsigned i = 0; i < 64; ++i) {
            Fd chip{open(("/dev/gpiochip" + std::to_string(i)).c_str(), O_RDONLY | O_CLOEXEC)};
            gpiochip_info info{};
            if (chip.value < 0 || ioctl(chip.value, GPIO_GET_CHIPINFO_IOCTL, &info) < 0 ||
                std::string(info.label) != board::gnd485::gpio_label)
                continue;
            gpiohandle_request request{};
            request.lineoffsets[0] = board::gnd485::link_offset;
            request.flags = GPIOHANDLE_REQUEST_INPUT;
            request.lines = 1;
            strcpy(request.consumer_label, "kestrel-panel");
            if (ioctl(chip.value, GPIO_GET_LINEHANDLE_IOCTL, &request) == 0)
                gpio.value = request.fd;
            break;
        }
        // The beeper (bsp/ascent.cpp), driven by the run holding its lock
        // (platform/box_beeper.hpp).
        beeper = std::make_unique<BoxBeeper>(bsp::board().beeper);
        printf("panel: ADC=%s LINK=%s beeper=%s\n", adc.value >= 0 ? "ready" : "unavailable",
               gpio.value >= 0 ? "ready" : "unavailable", beeper->available() ? "ready" : "unavailable");
    }
    void open_gnd401() {
        open_adc(board::gnd401::adc_device, board::gnd401::adc_address, board::gnd401::adc_register,
                 board::gnd401::decode);
        // No LINK GPIO on this board: the ADC ladder's 1800 mV key is the
        // pairing key (Key::Link), and GPIO2 is VRX-only. The beeper is
        // the same BoxBeeper as the Gnd485's (bsp/ascent.cpp).
        beeper = std::make_unique<BoxBeeper>(bsp::board().beeper);
        printf("panel: ADC=%s LINK=n/a beeper=%s\n", adc.value >= 0 ? "ready" : "unavailable",
               beeper->available() ? "ready" : "unavailable");
    }
    ~Impl() { finish(); }
    void finish() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
        }
        wake.notify_all();
        // Sound stops independently, even if an I2C transaction is timing out.
        beeper.reset();
        if (inputs.joinable())
            inputs.join();
    }
    void poll() {
        PanelDebouncer adc_keys, link, gpio_keys;
        bool adc_failed = false, gpio_failed = false, keys_failed = false;
        int retry_tick = 0, retry_count = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(mutex);
                if (wake.wait_for(lock, std::chrono::milliseconds(20), [this] { return stop; }))
                    return;
            }
            // The ADC node (/dev/i2c-1) can register after this
            // process starts (deferred probe); a one-shot open failure used
            // to kill every front-panel key incl. REC for the whole session
            // (dead keys for the whole session). Retry the open every 200 ms (a 1 s retry added up to ~1 s after the node appeared).
            if (adc.value < 0 && adc_path) {
                if (++retry_tick >= 10) {
                    retry_tick = 0;
                    const int fd = open(adc_path, O_RDWR | O_CLOEXEC);
                    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0) {
                        adc.value = fd;
                        printf("panel: ADC recovered (%s)\n", adc_path);
                        fflush(stdout);
                    } else {
                        // Say why, about every 10 s. Open failing
                        // (node absent) and flock failing (another kestrel
                        // instance holds the panel, e.g. an S62 restart
                        // whose stop was incomplete) look identical from
                        // outside -- dead keys, no log -- but need opposite
                        // fixes.
                        const int why = errno; // open or flock errno, before close
                        if (fd >= 0)
                            close(fd);
                        if (++retry_count % 50 == 1)
                            printf("panel: ADC still unavailable (%s: %s%s)\n", adc_path,
                                   fd >= 0 ? "flock held by another instance: " : "open: ", strerror(why)),
                                fflush(stdout);
                    }
                }
            }
            if (adc.value >= 0) {
                uint8_t reg = adc_register, bytes[2]{};
                i2c_msg messages[] = {{adc_address, 0, 1, &reg}, {adc_address, I2C_M_RD, 2, bytes}};
                i2c_rdwr_ioctl_data transfer{messages, 2};
                const bool ok = ioctl(adc.value, I2C_RDWR, &transfer) == 2;
                report(ok, adc_failed, "ADC");
                push(adc_keys.sample(decode(uint16_t(bytes[0]) << 8 | bytes[1]), ok, now_ms()));
            }
            if (keys.value >= 0) {
                bool ok = false;
                const PanelKey key = gpio_keys_key(keys.value, ok, keys_buttons, keys_count);
                report(ok, keys_failed, "keys");
                push(gpio_keys.sample(key, ok, now_ms()));
            }
            if (gpio.value >= 0) {
                gpiohandle_data data{};
                const bool ok = ioctl(gpio.value, GPIOHANDLE_GET_LINE_VALUES_IOCTL, &data) == 0;
                report(ok, gpio_failed, "LINK");
                push(link.sample(data.values[0] ? PanelKey::None : PanelKey::Link, ok, now_ms()));
            }
        }
    }
    static void report(bool ok, bool &failed, const char *source) {
        if (failed == ok)
            fprintf(stderr, "panel: %s read %s\n", source, ok ? "recovered" : "failed");
        failed = !ok;
    }
    void push(std::optional<PanelEvent> event) {
        if (!event)
            return;
        std::lock_guard<std::mutex> lock(mutex);
        if (events.size() < 32)
            events.push_back(*event);
    }
};
AscentPanel::AscentPanel() : impl_(std::make_unique<Impl>()) {}
AscentPanel::~AscentPanel() = default;
std::vector<PanelEvent> AscentPanel::take() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    std::vector<PanelEvent> result;
    const auto now = now_ms();
    for (auto event : impl_->events)
        if (now - event.stamp_ms <= 250)
            result.push_back(event);
    impl_->events.clear();
    return result;
}
void AscentPanel::beep(PanelTone tone) {
    if (impl_->beeper) impl_->beeper->play(beeper_tone(tone));
}
void AscentPanel::follow_bind(int state) {
    if (impl_->beeper) impl_->beeper->follow_bind(state);
}
bool AscentPanel::has_buzzer() const { return impl_->beeper && impl_->beeper->available(); }
std::string AscentPanel::sources() const {
    return std::string(impl_->adc.value >= 0 ? ", panel ADC" : "") +
           (impl_->gpio.value >= 0 ? ", LINK GPIO" : "") + (impl_->keys.value >= 0 ? ", panel keys" : "");
}
} // namespace platform

namespace platform {
std::unique_ptr<NativePanel> make_native_panel() { return std::make_unique<AscentPanel>(); }
}
