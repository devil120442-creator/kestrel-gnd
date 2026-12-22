#pragma once
// The screen changing under a running session on the AR9311s, whose display is
// set up once at its start: another screen plugged in, or an EDID that was not
// there yet (goggles still starting, a bridge that has none until its output
// is on). Without it such a screen stayed in the last one's mode, or in
// 1080p60 on goggles that only take 720p. The VRX Pro's is
// DrmDevice::check_display_hotplug.
//
// ScreenWatch decides, from what sysfs says once a second; ScreenWatcher runs
// it on a thread of its own, since a probe reads the EDID over HDMI and may
// take a few hundred ms.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace display {

class ScreenWatch {
  public:
    enum class Do { Nothing, Probe, Changed };
    // shown: the ID the session set the screen up for, "" for none read.
    ScreenWatch(std::string shown, uint64_t now_ms) : shown_(std::move(shown)), start_ms_(now_ms) {}

    // Once a second: whether a screen is connected, and the ID in the EDID
    // held ("" none). Probe: read the EDID again. Changed: another screen, its
    // ID seen on two polls in a row; the session is to start again.
    Do poll(bool connected, const std::string& id, uint64_t now_ms) {
        if (!connected) {
            away_ = true;
            seen_.clear();
            return Do::Nothing;
        }
        if (away_) {   // back, or another: what is held may still be the last one's
            away_ = false;
            seen_.clear();
            return Do::Probe;
        }
        if (!id.empty() && id != shown_) {
            if (seen_ == id) return Do::Changed;
            seen_ = id;
            return Do::Nothing;
        }
        seen_.clear();
        // No EDID at the start: asked for again a few times, then left alone.
        if (shown_.empty() && tries_ < kTries && now_ms - start_ms_ >= kRetryMs[tries_]) {
            ++tries_;
            return Do::Probe;
        }
        return Do::Nothing;
    }

  private:
    static constexpr int kTries = 4;
    static constexpr uint64_t kRetryMs[kTries] = {2000, 5000, 10000, 20000};
    std::string shown_, seen_;
    uint64_t start_ms_;
    int tries_ = 0;
    bool away_ = false;
};

class ScreenWatcher {
  public:
    // read(id, probe): whether a screen is connected, its ID into id; the EDID
    // read again first where probe is set.
    using Read = std::function<bool(std::string&, bool)>;
    ScreenWatcher(std::string shown, Read read) : read_(std::move(read)) {
        thread_ = std::thread([this, shown = std::move(shown)] { run(shown); });
    }
    ~ScreenWatcher() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }
    ScreenWatcher(const ScreenWatcher&) = delete;
    ScreenWatcher& operator=(const ScreenWatcher&) = delete;
    bool changed() const { return changed_.load(std::memory_order_relaxed); }
    // The ID seen, once changed(): the next session's, should it read none
    // itself (a bridge that has the EDID only while its output is on) - or it
    // would be seen as a change again, and the session start over for ever.
    std::string changed_id() {
        std::lock_guard<std::mutex> lock(mutex_);
        return changed_id_;
    }

  private:
    static uint64_t now_ms() {
        return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    void run(const std::string& shown) {
        ScreenWatch watch(shown, now_ms());
        std::unique_lock<std::mutex> lock(mutex_);
        while (!wake_.wait_for(lock, std::chrono::seconds(1), [this] { return stop_; })) {
            lock.unlock();
            std::string id;
            const bool connected = read_(id, false);
            const auto what = watch.poll(connected, id, now_ms());
            if (what == ScreenWatch::Do::Probe) read_(id, true);
            // Said for as long as it is there: the session may have to wait (armed).
            lock.lock();
            if (what == ScreenWatch::Do::Changed) changed_id_ = id;
            changed_.store(what == ScreenWatch::Do::Changed, std::memory_order_relaxed);
        }
    }
    Read read_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    std::string changed_id_;
    std::atomic<bool> changed_{false};
    std::thread thread_;
};

}  // namespace display
