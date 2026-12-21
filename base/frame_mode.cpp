#include "base/frame_mode.hpp"
#include "base/camera_lead.hpp"

std::atomic<int> g_frame_mode{kFrameWhole};
std::atomic<int> g_camera_fps{0};
std::atomic<int> g_camera_lines{0};
std::atomic<int> g_camera_rows_race{0};

std::atomic<uint64_t> g_camera_lead{0};
std::atomic<uint32_t> g_camera_lead_seq{0};
std::atomic<uint32_t> g_camera_lead_mfps{0};
