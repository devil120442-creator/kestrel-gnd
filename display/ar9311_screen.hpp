#include <atomic>
#pragma once
#include <vector>
#include "display/plane_screen.hpp"
#include <string>

namespace display {
// pixel_clock_trim: whether Refresh Sync FOLLOW may trim this panel's
// pixel clock (a board fact, bsp/ascent_board.hpp). False holds the trim
// at 0 and FOLLOW never runs.
std::shared_ptr<PlaneScreen> make_ar9311_screen(const std::string &device, bool force, std::atomic<bool> *stop, int width=1920, int height=1080, int hz=60,
                                                 const std::vector<int> &extra_modes = {}, bool pixel_clock_trim = true);
}
