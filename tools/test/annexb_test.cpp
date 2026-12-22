// base/annexb.h: the start codes found 16 bytes at a time are those found one
// byte at a time, wherever they fall and whatever ends the buffer.
#include "base/annexb.h"

#include <cstdio>
#include <memory>
#include <cstring>
#include <random>
#include <vector>

namespace {
size_t slow_pair(const uint8_t* p, size_t n, size_t from) {
    for (size_t i = from; i + 2 <= n; i++) if (!p[i] && !p[i + 1]) return i;
    return n;
}
size_t slow_code(const uint8_t* p, size_t n, size_t from) {
    for (size_t i = from; i + 3 <= n; i++) if (!p[i] && !p[i + 1] && p[i + 2] == 1) return i;
    return n;
}
}  // namespace

int main() {
    std::mt19937 rng(7);
    long wrong = 0, tried = 0;
    // Many zeros and ones (runs, escapes, codes next to each other), and few.
    for (int zeros : {2, 5, 40, 400}) {
        for (int round = 0; round < 4000; round++) {
            const size_t n = rng() % 100;
            // Its own block of exactly n bytes: a read past it is the sanitizer's to see.
            std::unique_ptr<uint8_t[]> b(new uint8_t[n]);
            for (size_t i = 0; i < n; i++) {
                const unsigned r = rng() % (unsigned)zeros;
                b[i] = r == 0 ? 0 : r == 1 ? rng() % 4 : (uint8_t)rng();
            }
            for (size_t from = 0; from <= n; from++, tried++)
                wrong += annexb_zero_pair(b.get(), n, from) != slow_pair(b.get(), n, from) ||
                         annexb_start_code(b.get(), n, from) != slow_code(b.get(), n, from);
        }
    }
    printf("%s %ld searches, %ld wrong\n", wrong ? "FAIL" : "ok  ", tried, wrong);
    return wrong ? 1 : 0;
}
