#ifndef SCREEN_ID_H
#define SCREEN_ID_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// The connected screen's identity, from its EDID: the manufacturer's
// three-letter code and the product code, e.g. "CPO1F41" - one model of
// display, which is what a mode belongs to (the serial number is left out:
// many displays leave it 0, and two of the same model take the same modes).
//
// Read from sysfs, so kestrel-gnd and the splash agree on it without a DRM
// handle: the first connected connector that is not a writeback one, the same
// connector modeset_prepare() drives. Returns 1 and fills out with the ID, or
// 0 with out empty when no display is connected or it sent no usable EDID.
int screen_id(char *out, size_t n);

// screen_id(), but a connector not yet known to be connected, or holding no
// EDID, is probed first (an EDID read over HDMI): a connector's status is
// "unknown" until something probes it, and a DRM bridge's, as the P1 Nano
// VRX's, keeps the EDID only once its modes are probed - both after a
// session reads the ID at boot. For a session's start, not a poll.
int screen_id_probe(char *out, size_t n);

// Whether a display is connected on that connector, as last known (no probe).
int screen_connected(void);

// That connector probed whatever is held for it - the EDID read again over
// HDMI: after a hot-plug the kernel may still hold the last screen's.
void screen_reprobe(void);

// The EDID the kernel holds for that display (no probe), at most n bytes of
// it; how many, 0 for none. For display/kms/edid_caps.h.
size_t screen_edid(unsigned char *edid, size_t n);

#ifdef __cplusplus
}
#endif

#endif
