#pragma once
// DVR > Format, the same on every receiver: what the card is (checked when
// the DVR tab is looked at), a first OK that checks it again and arms it for
// kArmMs, a second - no sooner than kGapMs, so a double press is not a second
// answer - that starts the format. Leaving the row takes the first press
// back. Where the format keeps the receiver running, how it went is read
// twice a second; where it restarts it, at the next start.
//
// Card is what does it (dvr::format_card::Card, the firmware's helper; a
// test's own): static check(), start() -> {bool ok; std::string text},
// take_result() -> std::string, and arm_ms, gap_ms. The UI is not built on
// the recorder, so it is handed in. on_card(false) is called before the format
// starts (the receiver closes its files on the card: the SD log - one left
// open and the card cannot be unmounted), on_card(true) once it has ended.
#include "ui/backend_state.hpp"

#include <cstdio>

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>

namespace kestrel_ui {
template <class Card>
class FormatCardFlow {
public:
    std::function<void(bool)> on_card;

    // How a format that restarted the receiver went, read once at the start.
    // What the card is is read when the DVR tab is first looked at, not here:
    // it runs a script, and the start is not held up for it.
    FormatCardFlow() : result_(Card::take_result()) {}
    const std::string& result() const { return result_; }
    bool formatting() const { return formatting_; }
    bool armed(uint64_t now_us) const { return now_us < armed_until_us_; }

    // Each pass: whether the DVR tab is shown and Format is the row selected.
    // True once a format the receiver kept running through has ended
    // (result() says how): the recordings' list is new.
    bool update(bool tab_shown, bool row_selected, uint64_t now_us) {
        if (tab_shown && (!tab_was_ || !checked_) && !formatting_) { info_ = Card::check(); checked_ = true; }
        tab_was_ = tab_shown;
        if (!row_selected) armed_until_us_ = 0;
        if (!formatting_ || now_us < poll_us_) return false;
        poll_us_ = now_us + 500000;
        const std::string said = Card::take_result();
        if (said.empty()) return false;
        formatting_ = false;
        result_ = said;
        info_ = Card::check();
        if (on_card) on_card(true);
        return true;
    }

    // OK on the row. `busy`: why it cannot be now (recording, armed), or "".
    std::string enter(uint64_t now_us, const std::string& busy) {
        if (formatting_) throw std::runtime_error("Formatting; the receiver restarts when it is done");
        if (!busy.empty()) { armed_until_us_ = 0; result_ = busy; throw std::runtime_error(busy); }
        result_.clear();
        const std::string ask = "Erases everything on the " + info_.text + ". Press OK again within 5 seconds.";
        if (now_us >= armed_until_us_) {
            info_ = Card::check();
            checked_ = true;
            if (!info_.ok) throw std::runtime_error(info_.text);
            armed_at_us_ = now_us;
            armed_until_us_ = now_us + uint64_t(Card::arm_ms) * 1000;
            return "Erases everything on the " + info_.text + ". Press OK again within 5 seconds.";
        }
        if (now_us < armed_at_us_ + uint64_t(Card::gap_ms) * 1000) return ask;
        armed_until_us_ = 0;
        if (on_card) on_card(false);
        const auto started = Card::start();
        if (!started.ok) {
            if (on_card) on_card(true);
            info_ = started;
            throw std::runtime_error(started.text);
        }
        formatting_ = true;
        printf("menu: DVR > Format: %s\n", started.text.c_str());
        return started.text + ".";
    }

    // The row: what OK does now, and what the card is or how it went.
    void control(BackendState& b, uint64_t now_us) const {
        ReceiverControl& c = b.controls["format_card"];
        c = {};
        c.known = c.action = true;
        const bool ok = !checked_ || info_.ok;   // not looked at yet: OK checks it
        c.enabled = ok && !formatting_;
        const bool arm = armed(now_us);
        c.hint = formatting_ || !ok ? "" : arm ? "ENTER: ERASE ALL" : "ENTER: FORMAT";
        c.text = formatting_ ? "FORMATTING" : c.hint;
        c.reason = formatting_ ? "Formatting."
                 : !checked_ ? result_
                 : arm ? "Erases everything on the " + info_.text + ". Press OK again within 5 seconds."
                 : !result_.empty() ? result_
                 : info_.ok ? "This card: " + info_.text + "." : info_.text + ".";
    }

private:
    std::string result_;
    decltype(Card::check()) info_{};
    bool formatting_ = false, tab_was_ = false, checked_ = false;
    uint64_t armed_until_us_ = 0, armed_at_us_ = 0, poll_us_ = 0;
};
}  // namespace kestrel_ui
