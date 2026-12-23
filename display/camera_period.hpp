#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace display {

// The camera's frame period from its capture stamps, us; 0 with too few. Each
// gap counts as the whole number of frames nearest to it (a lost one: two).
// Not the whole span by the median gap: an interlaced camera's fields come 312
// and 313 lines apart in turn, the median is one of the two, and 10 s of
// 50 Hz fields came out as 501 of them - 0.2% fast, and the lock followed it.
// Enough: 9 s of a 50 fps camera - its 10 s window holds 500, less any lost.
inline double camera_period(const std::vector<uint64_t> &caps) {
    if (caps.size() < 450) return 0;
    std::vector<double> g;
    for (size_t i = 1; i < caps.size(); i++) g.push_back((double)(int64_t)(caps[i] - caps[i - 1]));
    std::vector<double> s = g;
    std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
    const double med = s[s.size() / 2];
    if (med <= 0) return 0;
    double n = 0;
    for (double x : g) n += std::round(x / med);
    return n > 0 ? (double)(int64_t)(caps.back() - caps.front()) / n : 0;
}

} // namespace display
