#pragma once
/* The next start code of an Annex-B stream (00 00 01, or its end), looked for
 * 16 bytes at a time where there is NEON. A coded picture holds two zero bytes
 * in a row only at a start code or an escape (00 00 03), so nearly all of it
 * is passed over without a closer look. A recording looks through every
 * picture whole, a few MB a second, and a byte (or a memchr call for each lone
 * zero) at a time that was a third of the muxer's CPU on an AR9311.
 *
 * C as well as C++: third_party/minimp4.h uses it. */
#include <stddef.h>
#include <stdint.h>
#if defined(__ARM_NEON) && defined(__aarch64__) && !defined(ANNEXB_NO_NEON)
#include <arm_neon.h>
#define ANNEXB_NEON 1
#endif

/* The first i >= from with p[i] and p[i + 1] both 0; n when there is none. */
static inline size_t annexb_zero_pair(const uint8_t *p, size_t n, size_t from)
{
    size_t i = from;
#ifdef ANNEXB_NEON
    for (; i + 17 <= n; i += 16)
    {
        const uint8x16_t two = vorrq_u8(vld1q_u8(p + i), vld1q_u8(p + i + 1));
        if (!vminvq_u8(two))
            break;   /* in these 16: found below */
    }
#endif
    for (; i + 2 <= n; i++)
    {
        if (p[i + 1])
            i++;     /* neither here nor at the next */
        else if (!p[i])
            return i;
    }
    return n;
}

/* The first i >= from with p[i..i+2] = 00 00 01; n when there is none. */
static inline size_t annexb_start_code(const uint8_t *p, size_t n, size_t from)
{
    size_t i = from;
    for (;;)
    {
        i = annexb_zero_pair(p, n, i);
        if (i + 3 > n)
            return n;
        while (i + 2 < n && !p[i + 2])
            i++;     /* a longer run of zeros: its last two */
        if (i + 3 > n)
            return n;
        if (p[i + 2] == 1)
            return i;
        i += 2;
    }
}
