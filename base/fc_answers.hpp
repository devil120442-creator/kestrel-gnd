#pragma once
// The flight controller's polled answers as the air unit timed them, between the radio
// (which reads them out of the video's SEI: radio/air_imu) and the AR gates (which record
// them: hud/osd_ar.cpp) - neither knows the other.
#include <cstdint>
#include <vector>

namespace base {

struct FcAnswer {
    int64_t t_us = 0;          // when it came, the air unit's CLOCK_MONOTONIC
    uint16_t cmd = 0;          // the MSP command
    uint8_t n = 0;
    uint8_t p[64];
};

// The radio thread puts; take() gets what came since (at most 512, the oldest dropped).
void fc_answer_put(const FcAnswer& a);
void fc_answers_take(std::vector<FcAnswer>* out);

}  // namespace base
