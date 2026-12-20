#pragma once
// Plays a recording's HUD overlay track (ui/overlay_track.hpp) on a receiver:
// samples are applied on a worker thread - a sync sample gives every layer
// whole, tens of milliseconds of inflating on a Cortex-A53, which the UI
// thread must not wait for - and the drawing thread reads the layers between
// frames (snapshot()).
//
// The worker writes a sample's pixels into the layers' buffers as the screen
// may be drawing them: at worst one frame shows part of a change. A buffer a
// layer lets go of (redefined, dropped, a seek) is freed only once no
// snapshot the drawing thread may still use points into it.
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ui/overlay_track.hpp"

namespace overlay {

class Player {
public:
    Player();
    ~Player();
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    // The next sample, in track order, once its time is on the screen.
    void push(std::vector<uint8_t> sample);
    // A seek: what is queued goes, then every layer (the samples pushed after
    // start from a sync sample).
    void reset();

    struct Shown {
        int id = 0;
        uint8_t z = 0, opa = 255, r = 255, g = 255, b = 255;
        int x = 0, y = 0, w = 0, h = 0, dx = 0, dy = 0;
        const uint32_t* pixels = nullptr;   // w x h ARGB8888, straight alpha
        uint32_t version = 0;               // changes with the pixels
        int dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0;   // the pixels changed since the last snapshot (layer coordinates)
    };
    // The layers to draw (defined, shown, not transparent), in z order. On
    // the drawing thread, between frames: the pointers stay good until the
    // next call. false: the worker is busy with a sample - out is left as it
    // was (the last snapshot, still good to draw).
    bool snapshot(std::vector<Shown>& out);
    // For a drawing thread that draws none of it now (the HUD hidden, the
    // playback over): the buffers snapshot() would free at its next call,
    // freed. Without it they are held for as long as nothing is drawn.
    void release();
    // Every pushed sample applied (tests).
    void drain();
    std::string error() const;

private:
    void run();
    mutable std::mutex m_, apply_;
    std::condition_variable wake_, idle_;
    std::deque<std::vector<uint8_t>> queue_;
    bool reset_ = false, busy_ = false, quit_ = false;
    std::string error_;
    Decoder decoder_{true, true};   // under apply_; each layer only the box drawn on
    std::vector<std::vector<uint32_t>> freeing_;   // retired before the last snapshot (the drawing thread's)
    std::thread worker_;
};

}  // namespace overlay
