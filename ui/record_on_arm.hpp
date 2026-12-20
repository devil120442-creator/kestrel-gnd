#pragma once

// DVR > Record on Arm, decided once for every receiver: the VRX Pro drives it
// from its frame timers (hud/osd_frame.cpp), the AR9311s from their main loop
// (app/ascent_main.cpp), each with its own recorder.
//
// REC starts at the arming, or at the first word, armed, after a start (the
// goggles restarted in flight). A start that has opened no file 2 s later was
// refused (no fresh picture at that instant, a clip still closing, a screen
// mode on trial): it is asked again, armed, kStarts times in all - it used to
// be dropped there, and the flight was not recorded. A recording started so stops 3 s after the
// disarm, if the aircraft has not armed again by then - whatever file it is in
// by then: the AR9311s' recorder goes on in a new file when the stream's
// parameter sets change (an air unit's mode), recording all along. One the
// pilot started is theirs, and one they stopped (or the card ended: the
// recorder then stops) stays stopped. The link going quiet (arm -1) stops
// nothing: that is when a crash is being recorded.

#include <cstdint>
#include <string>

namespace kestrel_ui {

class RecordOnArm {
public:
    enum class Action { None, Start, Stop };
    static constexpr uint64_t kStopAfterMs = 3000;   // after the disarm
    static constexpr uint64_t kOpenWithinMs = 2000;  // a start that has opened no file by then failed
    static constexpr int kStarts = 4;                // the arming's start and its repeats, 2 s apart

    // arm: 1 armed, 0 disarmed, -1 not known. recording and file: the
    // recorder now (file "" until it has one). What to do with the recorder.
    Action update(uint64_t now_ms, int arm, bool enabled, bool recording, const std::string& file) {
        Action action = Action::None;
        if (arm == 1 && seen_ != 1) {
            disarm_ms_ = 0;
            if (enabled && !recording) {
                ours_ = true; file_.clear(); start_ms_ = now_ms; starts_ = 1; action = Action::Start;
            }
        } else if (arm == 0 && seen_ == 1 && ours_) {
            disarm_ms_ = now_ms ? now_ms : 1;
        }
        if (ours_ && action == Action::None) {
            // Ours is the recording the arming started, followed from file to
            // file while it records: the recorder stopping at all (REC pressed
            // in between, the card ending it) makes the next one not ours.
            if (file_.empty()) {
                if (recording && !file.empty()) file_ = file;
                else if (!recording && now_ms - start_ms_ >= kOpenWithinMs) {
                    // It never started: once more while armed, then it is given up.
                    if (arm == 1 && enabled && starts_ < kStarts) { starts_++; start_ms_ = now_ms; action = Action::Start; }
                    else ours_ = false;
                }
            } else if (!recording) {
                ours_ = false;
            } else if (!file.empty()) {
                file_ = file;   // split into a new file, still recording
            }
        }
        if (ours_ && disarm_ms_ && now_ms - disarm_ms_ >= kStopAfterMs) {
            if (recording && !file_.empty() && file == file_) action = Action::Stop;
            ours_ = false;
        }
        if (!ours_) { file_.clear(); disarm_ms_ = 0; starts_ = 0; }
        if (arm >= 0) seen_ = arm;
        return action;
    }
    // The file the recording a start by arming opened is in now ("" when none is ours).
    const std::string& file() const { return file_; }
    // Which start the last Action::Start was: 1 the arming's, 2.. a repeat
    // (a repeat that fails is not worth a failure tone each time).
    int starts() const { return starts_; }

private:
    int seen_ = -1;
    bool ours_ = false;
    int starts_ = 0;
    std::string file_;
    uint64_t start_ms_ = 0, disarm_ms_ = 0;
};

}  // namespace kestrel_ui
