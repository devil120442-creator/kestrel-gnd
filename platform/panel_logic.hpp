#pragma once
#include "bsp/ascent_panel.hpp"
#include <algorithm>
#include <optional>
#include <vector>

namespace platform {
using PanelKey = bsp::ascent_panel::Key;
struct PanelEvent {
    PanelKey key;
    bool repeat;
    uint64_t stamp_ms;
};
// Sample at 50 Hz. Arm only after stable idle, including after I/O errors.
// A different voltage while held cannot become another press before release.
// LINK acts on release; OkBack is OK on a release before 500 ms, else Back
// at 500 ms held - and Back again while it stays held, after another 500 ms
// and then every 400 ms, to walk back out of nested pages without letting go. Only a board whose key map names OkBack gets that
// (bsp/ascent_panel.hpp: the SteadyDigital); every other key acts on the press.
// Either Back key held 8 s is Screen, once (display/screen_rescue.hpp): the Back
// its press or its hold already gave costs nothing on a screen gone black.
class PanelDebouncer {
  public:
    std::optional<PanelEvent> sample(PanelKey raw, bool valid, uint64_t now) {
        if (!valid) {
            reset();
            return {};
        }
        // A stall lets go of the key - but a Back still held after one goes on
        // being held: what its own press did (the gallery opened, on the VRX
        // Pro by the thread that reads the keys) must not end the 8 s.
        const bool back_on = raw == held_ && (raw == PanelKey::Back || raw == PanelKey::OkBack);
        if (have_ && now - last_sample_ > (back_on ? 2000 : 100))
            reset();
        if (!have_ || raw != pending_) {
            pending_ = raw;
            since_ = now;
            have_ = true;
        }
        last_sample_ = now;
        if (now - since_ < 40)
            return {};
        if (raw == PanelKey::None) {
            std::optional<PanelEvent> event;
            if (held_ == PanelKey::Link)
                event =
                    PanelEvent{since_ - pressed_ >= 8000 ? PanelKey::Upgrade : PanelKey::Link, false, now};
            // Whichever the hold did not fire: a release right at 500 ms,
            // between two samples, is still one of the two.
            else if (held_ == PanelKey::OkBack && !held_fired_)
                event = PanelEvent{PanelKey::Ok, false, now};
            held_ = PanelKey::None;
            armed_ = true;
            return event;
        }
        if (armed_) {
            armed_ = false;
            held_ = raw;
            held_fired_ = screen_fired_ = false;
            pressed_ = since_;
            next_ = now + 450;
            if (raw != PanelKey::Link && raw != PanelKey::OkBack)
                return PanelEvent{raw, false, now};
        } else if (raw == held_ && (raw == PanelKey::Back || raw == PanelKey::OkBack) &&
                   now - pressed_ >= screen_ms) {
            if (!screen_fired_) {
                screen_fired_ = true;
                return PanelEvent{PanelKey::Screen, false, now};
            }
        } else if (raw == held_ && raw == PanelKey::OkBack && now - pressed_ >= hold_ms) {
            // Each a Back of its own (not a repeat: the UI repeats arrows only).
            if (!held_fired_) {
                held_fired_ = true;
                next_back_ = now + back_again_ms;
                return PanelEvent{PanelKey::Back, false, now};
            }
            if (now >= next_back_) {
                next_back_ = now + back_every_ms;
                return PanelEvent{PanelKey::Back, false, now};
            }
        } else if (raw == held_ && bsp::ascent_panel::direction(raw) && now >= next_) {
            next_ = now + 140;
            return PanelEvent{raw, true, now};
        }
        return {};
    }
    void reset() {
        have_ = armed_ = false;
        held_ = PanelKey::None;
    }

  private:
    static constexpr uint64_t hold_ms = 500, back_again_ms = 500, back_every_ms = 400, screen_ms = 8000;
    uint64_t next_back_ = 0;
    bool held_fired_ = false, screen_fired_ = false;
    PanelKey pending_ = PanelKey::None, held_ = PanelKey::None;
    bool have_ = false, armed_ = false;
    uint64_t since_ = 0, pressed_ = 0, next_ = 0, last_sample_ = 0;
};
// For a keypad whose driver timestamps its key events (evdev), read once per
// main loop iteration. The debouncer wants a sample every 20 ms and lets go of
// a key it has seen no sample of for 100 ms, so an iteration longer than that
// (a heavy software redraw: HUD > Stats with a live link once took seconds)
// lost every press, even a held one. Here the key changes read since the last
// call are played back to it in 20 ms steps over the gap (the last 2 s of it
// at most), as if it had been sampled all along; what the driver says is down
// now stays the truth for the sample at `now`. A gap of under 20 ms - the
// usual iteration - is one sample at `now`, as before.
class PanelReplay {
  public:
    struct Change {
        uint64_t ms;
        PanelKey key;
        bool down;
    };
    static constexpr unsigned bit(PanelKey key) { return 1u << unsigned(key); }
    // changes: in the order read, their times on the clock of `now`; timed:
    // false when they cannot be trusted (unknown clock, events dropped).
    // held: the keys down now, as bit()s.
    std::vector<PanelEvent> take(const std::vector<Change>& changes, bool timed, unsigned held, bool valid,
                                 uint64_t now) {
        std::vector<PanelEvent> out;
        auto feed = [&](unsigned keys, bool ok, uint64_t at) {
            PanelKey key = PanelKey::None;
            if (keys) {
                // Two keys at once are none, and need a release.
                if (keys & (keys - 1)) {
                    debounce_.reset();
                    return;
                }
                key = PanelKey(__builtin_ctz(keys));
            }
            auto e = debounce_.sample(key, ok, at);
            if (!e)
                return;
            // A held arrow's repeats piled up over the gap come out as one.
            if (e->repeat && !out.empty() && out.back().repeat && out.back().key == e->key)
                out.back() = *e;
            else
                out.push_back(*e);
        };
        if (timed && sampled_ && now > sampled_) {
            size_t next = 0;
            const uint64_t from = std::max(sampled_, now > replay_ms ? now - replay_ms : 0);
            for (uint64_t at = from + step_ms; at < now; at += step_ms) {
                for (; next < changes.size() && changes[next].ms <= at; ++next)
                    replayed_ = changes[next].down ? replayed_ | bit(changes[next].key)
                                                   : replayed_ & ~bit(changes[next].key);
                feed(replayed_, true, at);
            }
        }
        feed(held, valid, now);
        replayed_ = valid ? held : 0;
        sampled_ = now;
        return out;
    }

  private:
    static constexpr uint64_t step_ms = 20, replay_ms = 2000;
    PanelDebouncer debounce_;
    unsigned replayed_ = 0;
    uint64_t sampled_ = 0;
};
} // namespace platform
