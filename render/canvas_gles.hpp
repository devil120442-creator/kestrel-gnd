#pragma once
// The Canvas on the GPU: the HUD's GLES drawing, moved here from the OSD
// unchanged - its programs (render/gles_2d), its text cache, its textures.

#include <map>
#include <utility>

#include "render/canvas.hpp"
#include "render/gles_2d.hpp"
#include "render/text_cache.hpp"

namespace render {

class CanvasGles : public Canvas {
public:
    CanvasGles() = default;
    ~CanvasGles() override;
    CanvasGles(const CanvasGles&) = delete;
    CanvasGles& operator=(const CanvasGles&) = delete;

    void bind_thread() override;
    void init() override;
    void cache_text(const char* text) override { text_.ensure(text); }

    void set_feather(float width) override { feather_ = width; }

    void begin_frame(int w, int h) override;
    void viewport(int w, int h) override;
    void clip(int x, int y, int w, int h) override;
    void unclip() override;
    void clear() override;
    void blend_over() override;
    void set_transform(const float* mvp) override;
    void set_fade(float alpha) override;
    ImageId make_image(int w, int h, const void* pixels, bool repeat) override;
    void update_image(ImageId image, int w, int h, const void* pixels) override;
    void free_image(ImageId image) override;
    bool video_supported() const override;
    ImageId make_video() override;
    bool import_video(ImageId video, const VideoFrame& frame, unsigned* error) override;
    void video_quad(ImageId video, const float* v, const float* mvp, float warp_t) override;
    void image_warp_quad(ImageId image, const float* v, const float* mvp, float warp_t) override;
    bool snapshot(ImageId& image, int w, int h) override;
    bool begin_layer(ImageId& image, int w, int h) override;
    void end_layer(int w, int h) override;
    void copy_quad(ImageId image, const float* v, const float* mvp, float alpha) override;
    bool read_layer(ImageId image, int x, int y, int w, int h, uint8_t* rgba) override;   // canvas_readback.cpp
    bool layer_tiles(ImageId now, ImageId before, int w, int h, std::vector<uint8_t>& tiles) override;
    bool layer_tiles_ask(ImageId now, ImageId before, int w, int h) override;
    bool layer_tiles_ready() override;
    bool layer_tiles_take(std::vector<uint8_t>& tiles) override;
    void triangles(const float* v, int n, const float* mvp, bool strip) override;
    void solid_quad(const float* v, float r, float g, float b, float alpha) override;
    float text_quad(const char* text, float x, float gy, float scale, int align,
                    const float* rgb, float a) override;

    void panel(float x, float y, float w, float h, float alpha, float r, float g, float b) override;
    void trapezoid(float x, float y, float w, float h, float top_scale, float slant,
                   float alpha, float r, float g, float b) override;
    void poly(const std::vector<math::Vec2> &points, float alpha, float r, float g, float b) override;
    void hex_panel(float x, float y, float w, float h, float alpha, float r, float g, float b,
                   bool outline, int num_h, int num_v, float grid_y, float grid_h, bool uniform_x) override;
    void arc(float cx, float cy, float r_in, float r_out, float start_angle, float end_angle,
             float alpha, float r, float g, float b) override;
    void grid_arc(float cx, float cy, float r_inner, float r_outer, float start_angle,
                  float end_angle, float alpha) override;
    void glow_line(const std::vector<math::Vec2> &points, float width, float alpha,
                   float r, float g, float b) override;
    void icon(ImageId image, float x, float y, float w, float h, float r, float g, float b, float alpha) override;
    void icon_quad(ImageId image, math::Vec2 bl, math::Vec2 br, math::Vec2 tr, math::Vec2 tl,
                   float r, float g, float b) override;
    void image_quad(ImageId image, const float* v, float r, float g, float b, float alpha) override;
    float text_width(const char *text, float scale) override;
    void text(const char *text, float x, float y, float scale, bool right_align, float r, float g, float b) override;
    void text_wipe(const char *text, float x, float y, float scale, bool right_align,
                   float r, float g, float b, float reveal, float from = 0.0f) override;
    void stacked_bar(float x, float y, float w, float h, float slant, bool reverse,
                     float val1, float r1, float g1, float b1, float val2, float r2, float g2, float b2,
                     float val3, float r3, float g3, float b3, float val4, float r4, float g4, float b4,
                     float val5, float r5, float g5, float b5, float val6, float r6, float g6, float b6) override;
    void signal_bar(float x, float y, float w, float h, float value, float min_val, float max_val) override;
    void seg_track(float x, float y, float w, float h, int segs, float filled, bool edge_left,
                   float r, float g, float b, float a_lo, float a_hi, float reveal) override;
    void fade_wedge(const float *xs, const float *tops, const float *bots,
                    const float *alphas, int n, float r, float g, float b) override;
    void fade_rule(float x0, float y0, float x1, float y1, float thick,
                   float a0, float r, float g, float b, float a1) override;
    void rail_glow(float fw, float fh, float depth, float alpha, float r, float g, float b) override;

private:
    // x, y, z, u, v per vertex, as a strip, to the program's pos and uv.
    void submit_strip(const float* v, int n, GLint pos, GLint uv);
    Gles2d gl_;
    TextCache text_;
    float feather_ = 0.0f;
    GLuint layer_fbo_ = 0;                          // begin_layer's
    std::map<ImageId, std::pair<int, int>> layer_size_;   // each layer image's, as last allocated
    // layer_tiles': its program, and the framebuffer it draws the tiles in.
    GLuint tiles_program_ = 0, tiles_fbo_ = 0, tiles_tex_ = 0;
    int tiles_w_ = 0, tiles_h_ = 0;
    bool tiles_failed_ = false;
    bool tiles_asked_ = false;    // a comparison drawn, not taken yet
    void* tiles_fence_ = nullptr; // its EGLSync, where the EGL has them
};

}  // namespace render
