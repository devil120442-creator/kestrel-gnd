#include "platform/software.hpp"
#include "bsp/ascent_board.hpp"
#include "display/ar9311_screen.hpp"
#include "display/ascent_mode.hpp"
#include "hal/v4l2/vdec_v4l2.hpp"
namespace platform {
std::shared_ptr<Vdec> make_software_decoder(const SoftwareSetup& config,VideoCodec codec,std::shared_ptr<hal::FrameSink> sink,std::atomic<bool>* stop) {
    auto decoder=std::make_shared<VdecV4l2>(codec,config.decoder_device,std::move(sink),stop);
    decoder->set_picture_size(unsigned(config.display_width),unsigned(config.display_height),config.picture_scale,
                              display::AscentMode{config.display_height,config.display_hz}.scales_down());
    return decoder;
}
SoftwareReceiver make_software_receiver(const SoftwareSetup &config, VideoCodec codec, std::atomic<bool> *stop) {
    SoftwareReceiver r;
    r.screen = display::make_ar9311_screen(config.display_device, config.force_display, stop, config.display_width, config.display_height, config.display_hz, config.extra_modes,
                                           bsp::ascent_board().pixel_clock_trim);
    r.decoder = make_software_decoder(config,codec,r.screen,stop);
    return r;
}
} // namespace platform
