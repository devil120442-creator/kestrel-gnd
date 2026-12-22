/*
 * What a screen's EDID says about the timings it takes beyond the modes it
 * lists, for screen calibration (app/screen_calibration.cpp): the fastest
 * pixel clock and line rate, the refresh range, a VRR range, and whether the
 * link's lock can be read back (SCDC). XR glasses' HDMI bridges usually say
 * none of it - then only what the user sees decides.
 *
 * Read from the base block's Display Range Limits descriptor (0xFD), and the
 * CTA-861 extension's HDMI 1.4 VSDB (Max TMDS Clock), HDMI Forum VSDB (Max
 * TMDS Character Rate, SCDC_Present, VRRmin/VRRmax) and AMD FreeSync VSDB.
 * Seen on an AW3225QF: 48-240 Hz, up to 510 kHz, 2430 MHz; HDMI 340 MHz,
 * HF-VSDB 600 MHz, SCDC, VRR 48-240 Hz.
 */
#ifndef KMS_EDID_CAPS_H
#define KMS_EDID_CAPS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct kms_edid_caps {
	/* Display Range Limits (0: not said) */
	uint32_t vmin_hz, vmax_hz, hmin_khz, hmax_khz, max_pclk_khz;
	/* HDMI: the most the link carries, kHz (0: not said) */
	uint32_t max_tmds_khz;
	/* VRR range (HDMI Forum or FreeSync), Hz (0: none) */
	uint32_t vrr_min_hz, vrr_max_hz;
	int scdc;              /* the sink answers SCDC: its link lock can be read */
	int range_said;        /* a Range Limits descriptor was there */
	int read;              /* there was an EDID at all */
};

static inline void kms_edid_parse(const uint8_t *e, size_t n, struct kms_edid_caps *c)
{
	memset(c, 0, sizeof(*c));
	if (!e || n < 128) return;
	c->read = 1;
	for (int i = 0; i < 4; i++) {
		const uint8_t *d = e + 54 + 18 * i;
		if (d[0] || d[1] || d[3] != 0xFD) continue;
		const uint8_t off = d[4];
		c->vmin_hz = d[5] + ((off & 0x01) ? 255 : 0);
		c->vmax_hz = d[6] + ((off & 0x02) ? 255 : 0);
		c->hmin_khz = d[7] + ((off & 0x04) ? 255 : 0);
		c->hmax_khz = d[8] + ((off & 0x08) ? 255 : 0);
		c->max_pclk_khz = d[9] * 10000u;
		c->range_said = 1;
	}
	for (size_t b = 128; b + 128 <= n; b += 128) {
		const uint8_t *x = e + b;
		if (x[0] != 0x02) continue;                 /* CTA-861 extension */
		const uint8_t dtd = x[2];
		for (size_t i = 4; i < dtd && i < 127;) {
			const uint8_t tag = x[i] >> 5, len = x[i] & 31;
			const uint8_t *p = x + i + 1;
			if (i + 1 + len > 127) break;
			if (tag == 3 && len >= 3) {
				const uint32_t oui = p[0] | p[1] << 8 | p[2] << 16;
				if (oui == 0x000C03 && len >= 7) {               /* HDMI 1.4 */
					const uint32_t k = p[6] * 5000u;
					if (k > c->max_tmds_khz) c->max_tmds_khz = k;
				} else if (oui == 0xC45DD8 && len >= 6) {        /* HDMI Forum */
					const uint32_t k = p[4] * 5000u;
					if (k > c->max_tmds_khz) c->max_tmds_khz = k;
					c->scdc = (p[5] & 0x80) != 0;
					if (len >= 10) {
						const uint32_t lo = p[8] & 0x3f, hi = ((p[8] & 0xc0u) << 2) | p[9];
						if (lo && hi > lo) { c->vrr_min_hz = lo; c->vrr_max_hz = hi; }
					}
				} else if (oui == 0x00001A && len >= 7 && !c->vrr_max_hz) {   /* FreeSync */
					if (p[5] && p[6] > p[5]) { c->vrr_min_hz = p[5]; c->vrr_max_hz = p[6]; }
				}
			}
			i += 1 + len;
		}
	}
}

/* Whether a timing (clock kHz, totals) is inside what the EDID says the screen
 * takes. Silent fields allow it: no Range Limits, no TMDS limit, no ruling. */
static inline int kms_edid_allows(const struct kms_edid_caps *c, uint32_t clock_khz, uint32_t htotal,
                                  uint32_t vtotal)
{
	if (!clock_khz || !htotal || !vtotal) return 0;
	const double hz = clock_khz * 1000.0 / htotal / vtotal, line_khz = (double)clock_khz / htotal;
	if (c->max_tmds_khz && clock_khz > c->max_tmds_khz) return 0;
	if (c->max_pclk_khz && clock_khz > c->max_pclk_khz) return 0;
	if (c->hmax_khz && line_khz > c->hmax_khz + 0.5) return 0;
	if (c->vmax_hz && hz > c->vmax_hz + 0.5) return 0;
	if (c->vmin_hz && hz < c->vmin_hz - 0.5) return 0;
	return 1;
}

/* Whether the screen's VRR range covers hz: it then takes a frame of that
 * length at its fast line rate by design (a FAST timing is just that). */
static inline int kms_edid_vrr_covers(const struct kms_edid_caps *c, uint32_t hz)
{
	return c->vrr_max_hz && hz >= c->vrr_min_hz && hz <= c->vrr_max_hz;
}

#endif
