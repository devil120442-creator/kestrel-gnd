#pragma once
// The HUD's settings (see Setting, base/settings.hpp).

#include "base/settings.hpp"
#include "ui/settings.hpp"   // the UI's own: the style, theme, clock, scale

namespace hud::setting {

// HUD > AR Gates: race gates drawn into the picture, anchored to the flight controller's GPS
// (ar/, hud/osd_ar.cpp). The lens's horizontal field of view, degrees, and where the course
// is kept. 128: the Ascent Lite's camera, measured twice - the 12-07 flight's visual reference
// (424 px a radian at 960 wide) and the 12-10 flight's picture against its gyro (432, sideways);
// at 150 the gates turned 15 % short of the world and swam on every yaw.
inline constexpr Setting<bool> ar_gates{"ar_gates", false};
inline constexpr Setting<int> ar_fov_deg{"ar_fov_deg", 128};
// The courses, each a file in ar_courses_dir (ar/library); ar_course is the older single
// course file, brought in as a course of its own once. ar_course_id: the one last raced.
inline constexpr Setting<std::string> ar_course{"ar_course", "/etc/kestrel/ar_course.txt"};
inline constexpr Setting<std::string> ar_courses_dir{"ar_courses_dir", "/etc/kestrel/ar_courses"};
inline constexpr Setting<std::string> ar_course_id{"ar_course_id", ""};
// Each AR session recorded to the card (DVR folder, ar/<date>-<time>.kar): what the gates
// were drawn from, in metres from the first fix, for tools/ar_replay.
inline constexpr Setting<bool> ar_record{"ar_record", true};
// The AR gates' place and heading from the Kalman filter (ar/pose_ekf.cpp) instead of the
// trackers; and that filter moved by an accelerometer (Betaflight's, ar::PoseConfig::ekf_fc_accel)
// instead of its model of how a multirotor flies. Both on: the steadiest against the 12-07
// flights' picture-only reference (as PoseConfig's own defaults).
inline constexpr Setting<bool> ar_ekf{"ar_ekf", true};
inline constexpr Setting<bool> ar_ekf_accel{"ar_ekf_accel", true};
// North from the picture (hud/ar_vision, ar/flow): the direction of travel seen in the
// decoded pictures against the GPS velocity. ar_vision_hz: how many pictures a second it
// looks at (each with the one it looked at before).
// On the VRX Pro (quad on the bench): 10 pairs a second, about 80 ms each on one of the
// two middle processors at low priority, the HUD and the video at their full rates.
inline constexpr Setting<bool> ar_vision{"ar_vision", true};
inline constexpr Setting<int> ar_vision_hz{"ar_vision_hz", 10};
// Every sample of the camera's IMU recorded too (.kar I lines, 1000 a second): for
// looking into its accelerometer. Betaflight's (B lines) is recorded whenever it comes.
inline constexpr Setting<bool> ar_record_imu{"ar_record_imu", true};
// The AR's glows, how much they cover as well as add light, percent: 0 is light added alone
// (alpha 0, premultiplied), which the VRX Pro's display dropped though its DVR showed it - the
// racing line, the gates' inner rings, the pass's streaks were not seen in the goggles.
inline constexpr Setting<int> ar_glow_alpha{"ar_glow_alpha", 50};
// Four patches over the picture to see which of them the screen shows: 1 light added alone,
// 2 light with half its alpha, 3 covering, 4 the racing line's colour added alone.
inline constexpr Setting<bool> ar_test_patches{"ar_test_patches", false};
// How far up the air unit's camera is tilted on the airframe, degrees: found
// at each arming, saved for the next flight.
inline constexpr Setting<int> imu_cam_tilt_deg{"imu_cam_tilt_deg", 0};
// DISPLAY > Picture Scale (percent); UI Scale is the UI's (ui/settings.hpp).
inline constexpr Setting<int> picture_scale{"picture_scale", 100};
// The menu's background clip, the canopy's antialiased edges, 4x MSAA.
inline constexpr Setting<bool> bg_video_enabled{"bg_video_enabled", true};
inline constexpr Setting<bool> hud_feather{"hud_feather", true};
inline constexpr Setting<bool> hud_msaa{"hud_msaa", false};
// The OSD at all, its plane's z-position, its stats period (ms), and the
// stats on the console.
inline constexpr Setting<int> enable_osd{"enable_osd", 1};
inline constexpr Setting<int> osd_zpos{"osd_zpos", 2};
inline constexpr Setting<int> osd_refresh{"osd_refresh", 1000};
inline constexpr Setting<bool> stats{"stats", false};

}  // namespace hud::setting
