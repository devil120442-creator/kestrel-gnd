#pragma once
#include <atomic>

// HUD > AR Gates, between the HUD (which races them: hud/osd_ar.cpp) and the radio link
// (which tells the air unit, kestrel-air's KA_CMD_AR) - neither knows the other. On, a
// kestrel-air that says ar=1 polls the flight controller's attitude, height and GPS often
// and puts every answer in the video's SEI; off, it polls as it always has.
inline std::atomic<bool> g_ar_gates{false};
