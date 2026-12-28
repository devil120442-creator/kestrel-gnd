#pragma once
// Whether the engine's lock is a picture. On an empty channel the line loop
// takes other transmitters' noise for one now and then, for a moment; taken at
// its word, each of these put the snow on the screen in place of the idle
// screen, and back again. So once the picture is gone a lock has to last: a
// clear signal's a third of a second, a weak one's a second more than it was
// missing (a weak picture's lock comes and goes). A picture lost less than half
// a minute ago is taken back at its first lock: a flight's, on its way back.
#include <algorithm>
#include <cstdint>

namespace analog {

class PictureSeen {
public:
    static constexpr uint64_t kGoneUs = 1500000;       // no lock this long: gone (base::kNoSignalIdleAfterUs)
    static constexpr uint64_t kRecentUs = 30000000;    // lost less than this ago: back at the first lock
    static constexpr double kClearDb = 12.0;           // an empty channel reads about 7
    static constexpr int64_t kClearUs = 300000, kWeakUs = 1000000;

    // Each poll of the engine: true while its lock counts as a picture.
    bool update(bool locked, double cn_db, uint64_t now) {
        const int64_t dt = last_us_ ? (int64_t)std::min<uint64_t>(now - last_us_, 100000) : 0;
        last_us_ = now;
        if (there_) {
            if (locked) { lock_us_ = now; return true; }
            if (now - lock_us_ >= kGoneUs) { there_ = false; weak_us_ = clear_us_ = 0; }
            return false;
        }
        weak_us_ = locked ? weak_us_ + dt : std::max<int64_t>(0, weak_us_ - dt);
        clear_us_ = locked && cn_db >= kClearDb ? clear_us_ + dt : 0;
        if (!locked) return false;
        if (clear_us_ >= kClearUs || weak_us_ >= kWeakUs) {
            there_ = true;
            lock_us_ = now;
            return true;
        }
        // Just lost: this lock counts as it is, but does not start the time
        // again (noise would hold it open for good).
        return lock_us_ && now - lock_us_ < kRecentUs;
    }
    // Another channel: the last picture was not this one's.
    void reset() { *this = PictureSeen(); }

private:
    bool there_ = false;
    uint64_t last_us_ = 0, lock_us_ = 0;   // the last poll; the picture's last lock (0: none yet)
    int64_t weak_us_ = 0, clear_us_ = 0;
};

}  // namespace analog
