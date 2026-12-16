#pragma once
// Numbered recording names (CX10 r21, reconnected r77): fpvOS_0001.mp4
// (FPV) and fpvOS_0001_screen.mp4 (SCREEN), next = highest existing
// number + 1 so a deleted clip's number is never reused against a
// leftover telemetry sidecar. Only a name that is exactly that shape
// counts: the original timestamped names (fpvOS_20261213_120000.mp4,
// and the matching .log) must not be read as number 20261213 --
// r21-r25 scanned with sscanf("fpvOS_%d"), so one old clip on the card
// pushed the next number past the loop's cap and FPV recording never
// opened a file. RAW recordings number the same way (.h265).
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <unistd.h>

namespace dvr {

// The number in a numbered recording's name (its telemetry sidecar
// counts too), or 0 for any other name. %04d widens past 9999, so
// 4-6 digits; a timestamp's 8 digits never match.
inline int numbered_recording_number(const char* name) {
    if (std::strncmp(name, "fpvOS_", 6) != 0) return 0;
    const char* p = name + 6;
    int value = 0, digits = 0;
    while (*p >= '0' && *p <= '9') {
        value = value * 10 + (*p - '0');
        ++p; ++digits;
    }
    if (digits < 4 || digits > 6) return 0;
    if (std::strcmp(p, ".mp4") != 0 && std::strcmp(p, ".h265") != 0 &&
        std::strcmp(p, "_screen.mp4") != 0 &&
        std::strcmp(p, "_screen.h265") != 0 &&
        std::strcmp(p, ".mp4.telemetry.jsonl") != 0 &&
        std::strcmp(p, ".h265.telemetry.jsonl") != 0)
        return 0;
    return value;
}

// One past the highest numbered recording (or sidecar) in dir; 1 when
// there is none, including when dir cannot be listed (the create that
// follows reports why).
inline int next_recording_number(const std::string& dir) {
    int mx = 0;
    if (DIR* d = opendir(dir.c_str())) {
        while (const dirent* e = readdir(d)) {
            const int n = numbered_recording_number(e->d_name);
            if (n > mx) mx = n;
        }
        closedir(d);
    }
    return mx + 1;
}

// "<dir>/fpvOS_NNNN<ext>" (or _screen before ext), the next number in
// dir. The existence loop is the belt to the scan's braces: a name
// taken between scan and open (or a sidecar shape the scan does not
// know) bumps the number instead of truncating that file.
inline std::string numbered_recording_path(const std::string& dir,
                                           const std::string& ext,
                                           bool screen = false) {
    int n = next_recording_number(dir);
    for (;; ++n) {
        char name[64];
        std::snprintf(name, sizeof name, "/fpvOS_%04d%s%s", n,
                      screen ? "_screen" : "", ext.c_str());
        const std::string path = dir + name;
        if (access(path.c_str(), F_OK) != 0 &&
            access((path + ".telemetry.jsonl").c_str(), F_OK) != 0)
            return path;
    }
}

}  // namespace dvr
