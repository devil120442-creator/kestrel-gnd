#pragma once
// The AR gates' eye: the direction of travel read from the decoded pictures (ar/flow), on
// a thread of its own so that the picture and the HUD never wait for it. The HUD hands it
// a picture now and then (with its capture time and the gyro's orientation then); it
// shrinks the picture's luma, follows corners from the one before and fits the direction
// of travel; the HUD collects the readings and gives them to the pose (PoseFilter::travel).
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "ar/flow.hpp"

struct DecodedUnit;

class ArVision {
public:
    struct Reading {
        double t1, t2;
        ar::Vec3 dir;
        int used;
        double parallax90_deg;
    };
    ~ArVision();
    // A complete picture to look at: taken only when the thread is idle (false: not taken).
    // keep holds the picture's buffer until it has been read.
    bool submit(const std::shared_ptr<DecodedUnit>& pic, std::shared_ptr<void> keep, double t, const ar::Quat& q,
                double hfov_deg);
    bool idle() const;
    void drain(std::vector<Reading>* out);
    void stop();

private:
    struct Job {
        std::shared_ptr<DecodedUnit> pic;
        std::shared_ptr<void> keep;
        double t = 0;
        ar::Quat q;
        double hfov = 134;
    };
    void run();
    bool shrink(const Job& j, std::vector<uint8_t>* grey, int* w, int* h);

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::thread th_;
    bool started_ = false, quit_ = false, busy_ = false, have_job_ = false;
    Job job_;
    std::vector<Reading> out_;
    // the thread's own
    ar::FlowTracker tracker_;
    bool have_prev_ = false;
    double prev_t_ = 0;
    ar::Quat prev_q_;
    int map_fails_ = 0;
    bool off_ = false;
    // The decoder's buffers, each mapped once and kept: mapping one for every picture took
    // the process's memory lock again and again, and the HUD's thread waited on it (6
    // pictures a second drawn). Thrown away when the decoder replaces its buffers.
    struct Map { int fd; size_t len; const uint8_t* p; };
    std::vector<Map> maps_;
    uint32_t maps_epoch_ = 0;
    const uint8_t* mapped(int fd, uint32_t epoch, size_t len);
    void unmap_all();
    std::vector<uint8_t> rows_;   // two rows of the picture, copied out to be read
};
