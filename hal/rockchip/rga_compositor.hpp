#ifndef RGA_COMPOSITOR_HPP
#define RGA_COMPOSITOR_HPP

#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "hal/screen_out.hpp"

// Rebuilds one refresh of the screen in the encoder's input buffer: the
// decoded picture where the video plane showed it, the OSD over it - with the
// RK3568's RGA2, off the display path entirely. What Caddx's own ground app
// does to record its screen, on the same kernel.
//
// Two passes: the picture into a screen-sized RGB buffer, scaled and placed,
// then RGA's three-channel blend: that buffer in, the OSD in as BGRA (DRM's ARGB8888 is B,G,R,A in memory), "dst over" - the OSD on top -
// and NV12 out. The OSD is already premultiplied, as the display blends it
// ("pixel blend mode" 1), so RGA is not asked to premultiply it again: with
// IM_ALPHA_BLEND_PRE_MUL, as the stock app passes, a 50% white came out at
// Y 98 where the screen shows 153. The blend alone, straight from NV12,
// measured 4.8 ms median and 5.6 ms p99 per 1080p frame on the goggle, and 60
// a second cost the live video nothing measurable; both passes are not
// measured yet.
//
// Colour: BT.601 full range both ways, as the air unit's picture is and as the
// encoder tags the file (MppH264Encoder::init). That is what the RGB pass is
// for: librga takes a conversion mode where one side is RGB, and none for a
// blend from NV12 to NV12, which then goes through RGB in limited range and
// cuts the picture at 16 and 235 (a recording of 2026-12-23: black bars at 16).
class RgaCompositor : public hal::ScreenCompositor {
public:
    ~RgaCompositor() override { deinit(); }

    // Whether RGA is there to use at all (/dev/rga and the library).
    static bool available();

    // screen_w x screen_h: the size of the recording, the screen's.
    // enc_fds: the encoder's NV12 input buffers, screen-sized, stride = width.
    bool init(int screen_w, int screen_h, const std::vector<int>& enc_fds) override;
    void deinit() override;

    // Composite pair into encoder buffer enc_idx. osd_fd/osd_stride: the OSD
    // fb's DMA-BUF and pitch in bytes (-1 if there is no OSD). us: RGA time.
    bool compose(const ScreenPair& pair, int osd_fd, uint32_t osd_stride, int enc_idx, uint32_t* us) override;

private:
    int w_ = 0, h_ = 0;
    std::vector<uint32_t> enc_;                     // rga handles of the encoder inputs
    std::map<int, uint32_t> osd_;                   // OSD dma-buf fd -> handle
    std::map<std::pair<uint32_t, int>, uint32_t> dec_;   // (decoder epoch, fd) -> handle
    uint32_t dec_epoch_ = 0;
    // Screen-sized RGB888 the picture is put into before the OSD goes over it,
    // black around it where it does not fill the screen.
    int scratch_fd_ = -1;
    uint32_t scratch_ = 0;
    uint8_t* scratch_map_ = nullptr;
    int sx_ = -1, sy_ = -1, sw_ = -1, sh_ = -1;     // the rectangle drawn into it last
    uint32_t import_decoded(const DecodedUnit& du);
    bool ensure_scratch();
    void clear_scratch();
};

#endif
