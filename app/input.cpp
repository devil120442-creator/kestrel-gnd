#include "ui/beeps.hpp"
#include "app/input.hpp"

#include <errno.h>
#include <poll.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "app/signals.hpp"
#include "app/term.h"
#include "base/prof.hpp"
#include "base/restart.hpp"
#include "base/scheduling_helper.hpp"
#include "base/time_util.h"
#include "bsp/bsp.hpp"
#include "dvr/dvr.hpp"
#include "hud/osd.hpp"
#include "platform/native_panel.hpp"
#include "platform/rc_buttons.hpp"
#include "ui/clock.hpp"
#include "ui/keys.hpp"
#include "ui/model.hpp"
#include "system/gnd/radio.hpp"
// After the OSD: <linux/input.h> defines KEY_UP and the like as macros,
// which its own key names are.
#include "app/input_reader.hpp"

// Our radio, made in main() before the button threads start: the BIND button
// opens its pairing window.
static gnd::Radio* g_radio = nullptr;

void input_set_radio(gnd::Radio* r) { g_radio = r; }

// The BIND button, whichever thread heard it: the pairing window, opened or
// closed. Not opened while the quad is armed (ui/bind_guard.hpp) - the window
// holds the link off, and the button works with the menu shut. False: refused.
static bool request_bind(OSD* osd, const char* who) {
	if (osd && osd->bind_refused()) {
		printf("%s: bind refused - the quad is armed\n", who);
		fflush(stdout);
		return false;
	}
	printf("%s: bind -> requesting bind\n", who);
	fflush(stdout);
	if (g_radio) g_radio->bind();
	return true;
}

// The channel a radio's keys come in on (app::setting::rc_buttons_channel),
// set before the threads start; 0 is none.
static int g_rc_buttons_channel = 0;

void input_set_rc_buttons(int channel) { g_rc_buttons_channel = channel; }

// The box's front panel (platform/native_panel.hpp), owned by the front
// buttons' thread: its keys, and its beeper - the keys click, REC clicks (or
// sounds a failure when a recording would not start), and the pairing window
// plays what every target plays for it, whichever BIND button opened it. A
// box without them (the PC) has no keys and plays nothing.
namespace {

// The radio's keys, while the button thread has them: the beeps go to it too,
// as haptics (platform/rc_buttons.hpp). Only that thread beeps.
static platform::RcButtonSource* g_radio_haptics = nullptr;

// A sound of kind (ui/beeps.hpp), where ALERTS has it on; with no OSD
// (--no-osd), as the defaults have them. The radio buzzes for it too.
void beep(platform::NativePanel& panel, OSD* osd, int kind, platform::PanelTone tone = platform::PanelTone::Click) {
	if (!(osd ? osd->beep_on(kind) : kestrel_ui::beep_on(kestrel_ui::kBeepDefault, kind))) return;
	panel.beep(tone);
	if (g_radio_haptics) g_radio_haptics->buzz(int(tone));
}

// REC: one beep as a recording starts, two as it ends, the failure tone when
// one was asked for and none started.
// quiet_failure: a start that fails plays nothing (Record on Arm's repeats).
void toggle_recording(platform::NativePanel& panel, const char* who, OSD* osd, bool quiet_failure = false) {
	const bool was = DvrRecorder::instance().is_recording();
	const bool on = DvrRecorder::instance().toggle();
	printf("%s: rec -> %s\n", who, on ? "RECORDING" : "stopped");
	fflush(stdout);
	if (on || was || !quiet_failure)
		beep(panel, osd, kestrel_ui::kBeepRecording, on ? platform::PanelTone::RecordStart
		                                                 : was ? platform::PanelTone::RecordStop : platform::PanelTone::Failure);
	if (osd) osd->signal_render(prof::kWakeInput);
}

}  // namespace

// The front panel's keys as every receiver takes them (platform::PanelEvent,
// then the UI's keys, kestrel_ui::Key):
//   up/down, left/right  the menu's
//   ok                   apply; on the live picture, open the menu
//   back                 on the live picture, open the gallery; in the menu, back out
//   rec                  starts or stops a recording (DvrRecorder), not a key
//   link (BIND)          opens the radio's pairing window, menu or not
//   back held 8 s        the HDMI output to 720p60, or 1080p60 from there
// Each press clicks on the beeper; a held direction's repeats do not. The
// low-battery alarm plays on it too.
//
// A radio's keys (platform/rc_buttons.hpp: PPM, CRSF or SBUS on the box's RX pin)
// are the same keys, taken the same way: a second panel. Its beeps go back to
// the radio as haptics.
void* vrx_button_thread_func(void* arg) {
	OSD* osd = (OSD*)arg;
	SchedulingHelper::set_thread_params_max_realtime("VRX_BTN", 10);
	const std::unique_ptr<platform::NativePanel> panel = platform::make_native_panel();
	if (osd) osd->set_has_beeper(panel->has_buzzer());   // ALERTS' sounds
	// The start-up tone, where ALERTS > Startup Tone has it (on with no OSD).
	if (!osd || osd->startup_beep()) panel->beep(platform::PanelTone::Startup);
	const bsp::RemotePort& rp = bsp::board().remote;
	platform::RcButtonSource rc_buttons(
	    {rp.uart, rp.uart_device, rp.uart_driver, rp.gpiochip, rp.gpio_line, rp.gpio_tx_line}, g_rc_buttons_channel);
	g_radio_haptics = &rc_buttons;
	printf("rc buttons: %s\n", rc_buttons.describe().c_str());
	fflush(stdout);
	auto handle = [&](const platform::PanelEvent& e, const char* who) {
		if (std::strcmp(who, "radio") == 0) {   // the radio's keys are rare: each one in the log
			printf("radio: key %s\n", bsp::ascent_panel::name(e.key));
			fflush(stdout);
		}
		if (e.key == platform::PanelKey::Rec) {
			if (!e.repeat) toggle_recording(*panel, who, osd);
			return;
		}
		if (e.key == platform::PanelKey::Link || e.key == platform::PanelKey::Upgrade) {
			// Binding is not a menu action: it has to work with the menu
			// shut, which is the state anyone reaching for this button is in.
			if (request_bind(osd, who)) beep(*panel, osd, kestrel_ui::kBeepKeys);
			else beep(*panel, osd, kestrel_ui::kBeepPairing, platform::PanelTone::Failure);
			if (osd) osd->signal_render(prof::kWakeInput);
			return;
		}
		if (e.key == platform::PanelKey::Screen) {
			// Back held 8 s: 720p60 and 1080p60 in turn, for a screen that
			// shows nothing (display/screen_rescue.hpp). A beep for 720p60,
			// two for 1080p60, whatever ALERTS says: all there is to go by.
			const int lines = osd ? osd->screen_rescue() : 0;
			panel->beep(!lines ? platform::PanelTone::Failure
			                   : lines == 720 ? platform::PanelTone::RecordStart : platform::PanelTone::RecordStop);
			if (lines) {
				usleep(500000);   // heard before the restart takes the beeper
				kestrel_request_restart();
			}
			return;
		}
		kestrel_ui::Key key;
		if (!kestrel_ui::parse_key(bsp::ascent_panel::name(e.key), key)) return;
		if (!e.repeat) beep(*panel, osd, kestrel_ui::kBeepKeys);
		if (osd) osd->handle_key(key);   // no OSD (--no-osd): only REC and BIND
	};
	int bind_heard = -1;   // the bind state the beeper last followed
	uint32_t radio_version = 0;
	int alarm_tick = 0;
	while (!signal_stop) {
		// The signal handler only sets a flag: DvrRecorder::toggle() takes a
		// lock and opens files, none of which is safe inside a signal.
		// kill -USR1 is how the DVR is driven over ssh.
		if (signals_take_rec_toggle()) toggle_recording(*panel, "SIGUSR1", osd);
		// DVR > Record on Arm: as REC, beeps and all - a start only if nothing
		// records, a stop only of the file the arming opened.
		if (osd) {
			std::string file;
			const int ask = osd->take_rec_on_arm(file);
			DvrRecorder& r = DvrRecorder::instance();
			if ((ask == 1 || ask == 3) && !r.is_recording()) toggle_recording(*panel, "armed", osd, ask == 3);
			else if (ask == 2 && r.is_recording() && r.current_file() == file) toggle_recording(*panel, "disarmed", osd);
		}
		if (g_radio && g_radio->version() != radio_version) {
			radio_version = g_radio->version();
			// ALERTS > Pairing Tones off: the pairing window plays nothing.
			const int st = g_radio->state().bind_state;
			const int heard = !osd || osd->beep_on(kestrel_ui::kBeepPairing) ? st : 0;   // gnd::BIND_IDLE
			if (heard != bind_heard) { bind_heard = heard; panel->follow_bind(heard); }
		}
		// Both batteries, as every receiver sounds them (ui/battery_alarm.hpp), ten times a second.
		if (osd && ++alarm_tick >= 5) {
			alarm_tick = 0;
			const int tone = osd->battery_alarm(kestrel_ui::monotonic_us());
			if (tone >= 2) beep(*panel, osd, kestrel_ui::kBeepBatteries, platform::PanelTone::Critical);
			else if (tone == 1) beep(*panel, osd, kestrel_ui::kBeepBatteries, platform::PanelTone::Warning);
		}
		// Calibrate Screen's beeps: always, whatever ALERTS says - they are
		// how a screen gone black is answered, so the radio buzzes them too.
		if (osd) {
			const int t = osd->take_cal_tone();
			if (t >= 0) {
				panel->beep((platform::PanelTone)t);
				if (g_radio_haptics) g_radio_haptics->buzz(t);
			}
		}
		for (const platform::PanelEvent& e : panel->take()) handle(e, "panel");
		if (rc_buttons.available())
			for (const platform::PanelEvent& e : rc_buttons.take(get_time_ms())) handle(e, "radio");
		// SYSTEM > RC Stick control: the sticks, through the flight controller.
		if (osd) {
			kestrel_ui::Key key;
			bool repeat = false;
			if (osd->take_stick_key(key, repeat)) {
				if (!repeat) {
					printf("sticks: key %s\n", kestrel_ui::key_name(key));
					fflush(stdout);
					beep(*panel, osd, kestrel_ui::kBeepKeys);
				}
				osd->handle_key(key);
			}
		}
		usleep(20000);   // 50 Hz, as the debouncing takes it (and stock polls)
	}
	g_radio_haptics = nullptr;   // rc_buttons goes with this frame
	return nullptr;
}

void* kb_thread_func(void* arg) {
    OSD* osd = (OSD*)arg;
    SchedulingHelper::set_thread_params_max_realtime("KB_THREAD", 10); // Low RT priority
    // Only treat stdin as a key source when it's an interactive terminal.
    // Under systemd (StandardInput=null) stdin is /dev/null, which polls as
    // always-readable and reads as EOF — polling it would spin this thread at
    // 100% CPU. As a service we rely solely on the evdev devices below.
    bool stdin_is_tty = isatty(STDIN_FILENO);
    if (stdin_is_tty) set_terminal_mode(1);

    InputReader input_reader;
    // The terminal's keys and the input devices', as every receiver reads
    // them (ui/keys.hpp).
    kestrel_ui::TerminalDecoder terminal;
    const kestrel_ui::KeySink to_osd = [osd](kestrel_ui::Key k, bool) { osd->handle_key(k); };
    int rescan_tick = 0;

    while (!signal_stop) {
        // Pick up input devices that appear at runtime (SSH menu bridge, USB
        // keyboard hotplug) — the startup scan alone would miss them.
        if (++rescan_tick >= 20) {   // every ~2s at the 100ms poll cadence
            rescan_tick = 0;
            input_reader.rescan();
        }

        std::vector<struct pollfd> pfds;
        int stdin_idx = -1;
        if (stdin_is_tty) {
            stdin_idx = (int)pfds.size();
            pfds.push_back({ STDIN_FILENO, POLLIN, 0 });
        }
        size_t evdev_start = pfds.size();
        for (int fd : input_reader.get_fds()) {
            pfds.push_back({ fd, POLLIN, 0 });
        }

        if (pfds.empty()) {
            // No input sources (service with no evdev keyboard attached) —
            // sleep instead of spinning on a zero-fd poll.
            usleep(100000); // 100ms, matches the poll timeout below
            continue;
        }

        int ret = poll(pfds.data(), pfds.size(), 100); // 100ms timeout
        if (ret < 0 && errno == EINTR) continue;
        if (ret <= 0) {
            terminal.expire(kestrel_ui::monotonic_us(), to_osd);   // a lone Esc: Back
            continue;
        }

        // 1. Check STDIN (Normal terminal)
        if (stdin_idx >= 0 && (pfds[stdin_idx].revents & POLLIN)) {
            char buf[16];
            const int n = read(STDIN_FILENO, buf, sizeof(buf));
            if (n > 0) terminal.feed(buf, (size_t)n, kestrel_ui::monotonic_us(), to_osd);
        }

        // 2. Check Evdev devices (Raw USB Keyboard/HID, even if service)
        std::vector<int> dead_fds;
        for (size_t i = evdev_start; i < pfds.size(); i++) {
            if (pfds[i].revents & (POLLERR | POLLHUP)) {
                dead_fds.push_back(pfds[i].fd);   // device node went away
                continue;
            }
            if (pfds[i].revents & POLLIN) {
                struct input_event ev;
                while (read(pfds[i].fd, &ev, sizeof(ev)) > 0) {
                    if (ev.type == EV_KEY) {
                        printf("[main-evdev] Event: code=%d, value=%d\n", ev.code, ev.value);
                        fflush(stdout);
                    }
                    if (ev.type == EV_KEY && ev.value == 1) { // Key Down
                        // The VRX Pro's BIND button. It is not on the front
                        // panel's SARADC ladder (see bsp/vrx_buttons.hpp) but
                        // on the separate "adc-keys" input device, SARADC
                        // channel 0 - and the device tree labels that node's
                        // keys "volume up/down/menu/back", a stock RK3568 node
                        // Caddx reused rather than renamed. This goggle has no
                        // volume control, so KEY_VOLUMEUP is the bind button
                        // and nothing else. Verified by capture: press drives
                        // channel 0 from 1023 to ~10 and emits code 115.
                        //
                        // Handled here rather than through handle_key() because
                        // binding is not a menu action - it has to work with
                        // the menu shut, which is the state anyone reaching for
                        // this button is already in.
                        if (ev.code == KEY_VOLUMEUP) {
                            request_bind(osd, "[main-evdev] BIND button");
                            if (osd) osd->signal_render(prof::kWakeInput);
                            continue;
                        }
                        // The adc-keys node's other labels (menu, back) are
                        // not this goggle's keys: never taken for them.
                        if (ev.code == KEY_MENU || ev.code == KEY_BACK) continue;
                        kestrel_ui::Key key;
                        if (kestrel_ui::evdev_key(ev.code, key)) {
                            printf("[main-evdev] Handling key %d\n", ev.code);
                            fflush(stdout);
                            osd->handle_key(key);
                        }
                    }
                }
            }
        }
        for (int fd : dead_fds) input_reader.remove(fd);
    }
    if (stdin_is_tty) set_terminal_mode(0);
    return NULL;
}

