#pragma once
// DISPLAY > Calibrate Screen, as a list of steps: each mode to try, then
// Refresh Sync FOLLOW, each answered by whoever wears the screen - Enter if
// the picture shows (stays steady, for FOLLOW), Back if not, no answer in
// kAnswerMs a no (a black screen cannot be answered from). The modes the
// screen lists first, the others - the ones likelier to upset it - after.
// After each no, a check: the mode it was in before (home), asked about
// too. Some screens stay black after a mode they cannot take, whatever comes
// next, until they are turned off and on; asked on, they would answer no to
// everything after. A check not answered yes ends the run stuck: nothing
// kept, and the mode before it skipped next time (ScreenProfile::skip).
// Plain logic: the HUD runs it (hud/osd_calibrate.cpp), the display sets
// each mode (Display::calibrate_show), and what it found is a ScreenProfile.
// docs/screen-calibration.md.

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include "display/cal_mode.hpp"
#include "display/screen_profile.hpp"

namespace display {


class CalibrationRun {
public:
    static constexpr int kAnswerMs = 15000;        // glasses and TVs take seconds to show a mode
    static constexpr int kFollowSettleMs = 5000;   // FOLLOW running before it is asked about
    static constexpr int kFollowMs = 15000;

    // Check: back in the home mode after a no, asked whether the picture is
    // back. Stuck: it was not - the run is over, nothing to keep.
    enum class Stage { Mode, Check, Follow, Done, Stuck };

    // modes: best first (Display::calibration_modes), asked listed ones
    // first in that order, then the others. follow_key: the mode FOLLOW is
    // tried in (the screen's fastest listed), "" not to try it.
    CalibrationRun(std::vector<CalMode> modes, std::string follow_key)
        : modes_(std::move(modes)), follow_key_(std::move(follow_key)) {
        std::stable_partition(modes_.begin(), modes_.end(), [](const CalMode& m) { return !key_unlisted(m.key); });
        settle();
    }

    // The mode the screen was in before, seen working: shown after each no
    // and asked about (label: its words). "" (the default): no check.
    void set_home(std::string key, std::string label) {
        home_key_ = std::move(key);
        home_label_ = std::move(label);
    }
    const std::string& home_label() const { return home_label_; }
    // Modes a past run left the screen stuck at: not asked about.
    void set_skip(std::vector<std::string> keys) {
        if (!ok_.empty() || !no_.empty() || sync_) return;   // before the first answer only
        skip_ = std::move(keys);
        stage_ = Stage::Mode;
        i_ = 0;
        settle();
    }
    // The ones in the plan it would skip (for the intro's line).
    std::vector<std::string> skipping() const {
        std::vector<std::string> v;
        for (const CalMode& m : modes_)
            if (skipped(m.key)) v.push_back(m.key);
        return v;
    }
    // Stuck: the mode the screen stopped showing anything after.
    const std::string& stuck_key() const { return failed_; }
    // Stuck: the mode to skip from now on - "" where it was home itself (the
    // mode the screen was just seen in is never skipped).
    std::string skip_after_stuck() const { return stage_ == Stage::Stuck && failed_ != home_key_ ? failed_ : std::string(); }

    Stage stage() const { return stage_; }
    const CalMode& mode() const { return modes_[i_]; }
    size_t index() const { return i_; }
    size_t count() const { return modes_.size(); }
    // A key's words ("1920x1080 @ 100 Hz FAST"), or the key itself.
    std::string label(const std::string& key) const {
        for (const CalMode& m : modes_) if (m.key == key) return m.label;
        return key;
    }
    const std::string& follow_key() const { return follow_key_; }
    // The camera rate FOLLOW is held to (0: not said), for its line.
    void set_follow_fps(int fps) { follow_fps_ = fps; }
    // "1920x1080 @ 120 Hz, FOLLOW 100 fps": its mode, without how it is made.
    std::string follow_label() const {
        std::string m = label(follow_key_);
        const size_t comma = m.find(',');
        if (comma != std::string::npos) m.resize(comma);
        return m + ", FOLLOW" + (follow_fps_ > 0 ? " " + std::to_string(follow_fps_) + " fps" : std::string());
    }
    // The key the screen should show now: the mode asked about, home for
    // the check, FOLLOW's.
    std::string showing() const {
        switch (stage_) {
        case Stage::Mode: return modes_[i_].key;
        case Stage::Check: return home_key_;
        case Stage::Follow: return follow_key_;
        default: return std::string();
        }
    }
    // How long to wait for an answer at this step, ms.
    int answer_ms() const { return stage_ == Stage::Follow ? kFollowSettleMs + kFollowMs : kAnswerMs; }

    // The answer at this step (a timeout is a no); then the next step.
    void answer(bool yes) {
        if (stage_ == Stage::Mode) {
            const CalMode& m = modes_[i_];
            (yes ? ok_ : no_).push_back(m.key);
            if (yes && m.fast) fast_seen_.push_back(size(m.key) + "@" + std::to_string(m.hz));
            i_++;
            if (!yes && !home_key_.empty()) {
                failed_ = m.key;
                stage_ = Stage::Check;
                return;
            }
        } else if (stage_ == Stage::Check) {
            if (!yes) {
                stage_ = Stage::Stuck;
                return;
            }
            stage_ = Stage::Mode;
        } else if (stage_ == Stage::Follow) {
            sync_ |= sync_verified::kFollowTried | (yes ? sync_verified::kFollowOk : 0);
            stage_ = Stage::Done;
            return;
        }
        settle();
    }

    // What was found, into the screen's profile (its other answers replaced).
    // The modes skipped stay skipped, and are not offered: they left it stuck.
    void apply(ScreenProfile& p) const {
        p.ok = ok_;
        p.no = no_;
        p.skip = skipping();
        for (const std::string& k : p.skip) p.no.push_back(k);
        p.conv.clear();   // the motion test is gone: nothing marked converted
        p.sync = sync_;
    }
    // Every step and how it went, in order: the modes, then FOLLOW - for the
    // list on its panel. Skipped: a mode not asked about (a FAST one was
    // seen at its rate first).
    enum class Result { Waiting, Now, Pass, Fail, Skipped };
    struct Item { std::string label; Result result; };
    std::vector<Item> items() const {
        std::vector<Item> v;
        for (size_t j = 0; j < modes_.size(); j++) {
            const std::string& k = modes_[j].key;
            Result r = Result::Waiting;
            if (stage_ == Stage::Mode && j == i_) r = Result::Now;
            else if (std::find(ok_.begin(), ok_.end(), k) != ok_.end()) r = Result::Pass;
            else if (std::find(no_.begin(), no_.end(), k) != no_.end()) r = Result::Fail;
            else if (skipped(k)) r = Result::Skipped;
            // Passed over (a FAST one seen at its rate), or never reached
            // once it went on to FOLLOW; still to come during a check, and
            // never asked once stuck.
            else if (j < i_ || stage_ == Stage::Follow || stage_ == Stage::Done) r = Result::Skipped;
            v.push_back({modes_[j].label, r});
        }
        if (!follow_key_.empty())
            v.push_back({follow_label(),
                         stage_ == Stage::Follow ? Result::Now
                         : (sync_ & sync_verified::kFollowOk) ? Result::Pass
                         : (sync_ & sync_verified::kFollowTried) ? Result::Fail : Result::Waiting});
        return v;
    }
    const std::vector<std::string>& seen() const { return ok_; }
    const std::vector<std::string>& not_seen() const { return no_; }
    int sync() const { return sync_; }   // FOLLOW's answer (sync_verified's bits)

    // Screen Mode after it, at the size the screen is in ("1920x1080"; ""
    // any): the mode seen at the camera's rate (FAST first) - "" for Auto,
    // which takes it and follows the camera into the others confirmed - else,
    // fixed, the fastest seen in step with the camera (100 Hz for 50 fps, each
    // picture shown twice), or the fastest seen; "" if none. Modes at
    // another size are kept for Screen Mode's list, never picked.
    std::string pick(int camera_fps, const std::string& at_size = std::string()) const {
        auto here = [&](const std::string& k) { return at_size.empty() || size(k) == at_size; };
        for (const std::string& k : ok_)
            if (here(k) && camera_fps > 0 && rate(k) == camera_fps) return std::string();
        std::string best;
        bool best_in = false;
        for (const std::string& k : ok_) {
            if (!here(k)) continue;
            const bool in = in_step(rate(k), camera_fps);
            if (best.empty() || in > best_in ||
                (in == best_in && (rate(k) > rate(best) ||
                                   (rate(k) == rate(best) && key_unlisted(k) && !key_unlisted(best))))) {
                best = k;
                best_in = in;
            }
        }
        return best;
    }

    // "1920x1080" of "1920x1080@100F".
    static std::string size(const std::string& key) { return key.substr(0, key.find('@')); }
    static int rate(const std::string& key) {
        const size_t at = key.find('@');
        return at == std::string::npos ? 0 : atoi(key.c_str() + at + 1);
    }

private:
    bool skipped(const std::string& key) const { return std::find(skip_.begin(), skip_.end(), key) != skip_.end(); }
    // On to the next mode worth asking about: none at a rate a FAST one was
    // already seen at (nothing there adds anything), none that left the
    // screen stuck before; then FOLLOW, then done.
    void settle() {
        while (i_ < modes_.size() &&
               (skipped(modes_[i_].key) ||
                std::find(fast_seen_.begin(), fast_seen_.end(),
                          size(modes_[i_].key) + "@" + std::to_string(modes_[i_].hz)) != fast_seen_.end()))
            i_++;
        if (stage_ == Stage::Mode && i_ >= modes_.size())
            stage_ = follow_key_.empty() ? Stage::Done : Stage::Follow;
    }

    std::vector<CalMode> modes_;
    std::string follow_key_;
    Stage stage_ = Stage::Mode;
    size_t i_ = 0;
    std::string home_key_, home_label_;
    std::string failed_;                      // the no the check is after
    std::vector<std::string> skip_;
    std::vector<std::string> ok_, no_;
    std::vector<std::string> fast_seen_;   // "WxH@Hz" a FAST mode was seen at
    int sync_ = 0;
    int follow_fps_ = 0;
};

}  // namespace display
