#include "display/screen_id.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int name_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

// The EDID's bytes, 0 if the connector holds none.
static size_t read_edid(const char *name, unsigned char *edid, size_t len) {
    char path[256];
    snprintf(path, sizeof(path), "/sys/class/drm/%s/edid", name);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t got = fread(edid, 1, len, f);
    fclose(f);
    return got;
}

// The connector's status line ("connected", "disconnected", "unknown").
static int read_status(const char *name, char *status, size_t len) {
    char path[256];
    snprintf(path, sizeof(path), "/sys/class/drm/%s/status", name);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(status, (int)len, f)) status[0] = '\0';
    fclose(f);
    return 1;
}

// Has the kernel probe it: its status, and its EDID over HDMI.
static void detect(const char *name) {
    char path[256];
    snprintf(path, sizeof(path), "/sys/class/drm/%s/status", name);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fputs("detect", f);
    fclose(f);
}

// The connectors that are displays, in name order, so the choice does not
// depend on readdir; how many. Each is freed by the caller.
static int connector_names(char *names[], int max) {
    int count = 0;
    DIR *d = opendir("/sys/class/drm");
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) && count < max) {
        // card0-HDMI-A-1 and the like: a connector is card<N>-<name>.
        if (strncmp(e->d_name, "card", 4) != 0 || !strchr(e->d_name, '-')) continue;
        if (strstr(e->d_name, "Writeback")) continue;
        names[count++] = strdup(e->d_name);
    }
    closedir(d);
    qsort(names, count, sizeof(names[0]), name_cmp);
    return count;
}

static int find_screen_id(char *out, size_t n, int probe) {
    static const unsigned char hdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    char *names[32];
    int found = 0;
    if (n) out[0] = '\0';
    const int count = connector_names(names, 32);

    for (int i = 0; i < count && !found; i++) {
        char status[32];
        unsigned char edid[128];
        if (!read_status(names[i], status, sizeof(status))) continue;
        size_t got = read_edid(names[i], edid, sizeof(edid));
        if (probe && (strncmp(status, "connected", 9) != 0 || !got)) {
            // Not known to be connected, or no EDID held yet: a connector is
            // "unknown" until something probes it, and some (a DRM bridge's,
            // as the P1 Nano VRX's LT9611) keep the EDID only once their
            // modes are probed. "detect" makes the kernel probe it.
            detect(names[i]);
            if (!read_status(names[i], status, sizeof(status))) continue;
            got = read_edid(names[i], edid, sizeof(edid));
        }
        if (strncmp(status, "connected", 9) != 0) continue;

        // The first connected display is the one: its ID, or none at all if
        // its EDID is missing - never a later connector's.
        found = -1;
        if (got < sizeof(edid) || memcmp(edid, hdr, sizeof(hdr)) != 0) continue;

        // Bytes 8-9: three 5-bit letters, 'A' = 1. Bytes 10-11: product, LE.
        const unsigned mfg = (edid[8] << 8) | edid[9];
        const char a = (char)('@' + ((mfg >> 10) & 31));
        const char b = (char)('@' + ((mfg >> 5) & 31));
        const char c = (char)('@' + (mfg & 31));
        if (a < 'A' || a > 'Z' || b < 'A' || b > 'Z' || c < 'A' || c > 'Z') continue;
        snprintf(out, n, "%c%c%c%04X", a, b, c, edid[10] | (edid[11] << 8));
        found = 1;
    }
    for (int i = 0; i < count; i++) free(names[i]);
    return found == 1;
}

int screen_id(char *out, size_t n) { return find_screen_id(out, n, 0); }

int screen_id_probe(char *out, size_t n) { return find_screen_id(out, n, 1); }

// The first connected display: probed again first if asked, its EDID, len
// bytes at most into edid; whether there is one connected at all.
static int first_connected(int probe, unsigned char *edid, size_t len, size_t *got) {
    char *names[32];
    int connected = 0;
    const int count = connector_names(names, 32);
    for (int i = 0; i < count; i++) {
        char status[32];
        if (!connected && read_status(names[i], status, sizeof(status)) && strncmp(status, "connected", 9) == 0) {
            connected = 1;
            if (probe) detect(names[i]);
            if (len) *got = read_edid(names[i], edid, len);
        }
        free(names[i]);
    }
    return connected;
}

int screen_connected(void) { return first_connected(0, NULL, 0, NULL); }

void screen_reprobe(void) { first_connected(1, NULL, 0, NULL); }

size_t screen_edid(unsigned char *edid, size_t n) {
    size_t got = 0;
    first_connected(0, edid, n, &got);
    return got;
}
