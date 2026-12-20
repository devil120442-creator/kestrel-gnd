#pragma once
#include "font_atlas.hpp"
#include "ui/hud_place.hpp"
#include "lvgl.h"
#include <map>
#include <set>
#include <vector>
#include <memory>
#include <array>
#include <tuple>

namespace kestrel_ui {
class PerspectiveText {
public:
    PerspectiveText(const std::string& font_path, int width, int height, size_t budget = 1024 * 1024, size_t most = 96);
    ~PerspectiveText();
    void begin_frame();
    float advance(const std::string& text) const { return font_.advance(text)*scale_; }
    // The UI scale: canvas() text is drawn this much larger, and panel() text
    // is laid out in the canopy frame at this scale (canopy::screen_frame),
    // so a panel's type, rows and rules grow together.
    void set_scale(float scale);
    // Where the HUD sits (ui/hud_place.hpp): panel() text is laid out in the
    // canopy frame it makes. Before set_scale.
    void set_place(const hud_place::Edges& place) { place_ = place; }
    float scale() const { return scale_; }
    // panel() text with the canopy's slant (the default) or without it, as
    // ARENA's panels are drawn (canopy::project_world).
    void set_slant(bool slant) { slant_ = slant; }
    float canvas_advance(const std::string& text, float pixels) const;
    float design_advance(const std::string& text, float size) const;
    // offset_y: pixels the whole panel is moved by (a blade lifted), outside
    // the raster's key, so moving it never draws the glyphs again. alpha
    // dims (darkens, as the VRX Pro's colour); fade sees through (its
    // Canvas::set_fade, the picker's names coming and going).
    void panel(lv_layer_t* layer, const std::string& text, bool left, float x,
               float y, float size, bool right_align, const float* rgb, float alpha, int offset_y = 0,
               float fade = 1.0f);
    void canvas(lv_layer_t* layer, const std::string& text, float x, float baseline,
                float pixels, bool right_align, const float* rgb, float alpha,
                int offset_x = 0, int offset_y = 0);
    // One text's coloured copies, each as canvas() would paint it moved by (dx, dy), in order
    // (a glow, outlines, the word). Asked for alike in two frames running (a word held, not
    // fading in or out), they are composed once into one ARGB image and blended as one: a big
    // word's four copies cost four blends of its whole rectangle in every frame it repaints.
    // Composed an eighth a frame (all at once, it was the slowest frame of a trick).
    // Otherwise, or past the stacks' budget, drawn one by one. The pixels match within 4 of 255 (LVGL
    // rounds each copy's blend to 8 bits, the stack once).
    struct Copy { float rgb[3]; float alpha; int dx, dy; };
    void canvas_stack(lv_layer_t* layer, const std::string& text, float x, float baseline, float pixels,
                      bool right_align, const std::vector<Copy>& copies);
    size_t stacked_bytes() const { return stack_bytes_; }
    // Where canvas() would paint this text, without painting or rasterising it: its
    // bitmap's rectangle (a pixel or two over, for the scaled sizes' rounding).
    lv_area_t canvas_area(const std::string& text, float x, float baseline, float pixels, bool right_align,
                          int offset_x = 0, int offset_y = 0) const;
    // While set, every painted text's bounds are added to *area (x1 > x2: empty).
    void collect_bounds(lv_area_t* area) { bounds_ = area; }
    size_t cached_bytes() const { return bytes_; }
    uint64_t rasterizations() const { return rasterizations_; }
    static size_t loaded_fonts();
    // Sizes loaded now and never let go (the menu's): an atlas read from the
    // card again costs ~13 ms on the AR9311's A53, and opening the menu read
    // four, in the frame its picker starts to move. Others come and go.
    void keep_sizes(const std::vector<float>& pixels);
    // Warming: until end_warm, text asked for is only rasterised into the
    // cache, never drawn (no layer needed): at most `budget` new ones, the
    // rest left for a later warm. With `keep`, it then stays cached (the
    // picker's names) until unkeep_all. end_warm: all of it cached now.
    void begin_warm(int budget, bool keep) { warming_ = true; warm_budget_ = budget; warm_keep_ = keep; warm_skipped_ = false; }
    bool end_warm() { warming_ = false; return !warm_skipped_; }
    bool warming() const { return warming_; }
    void unkeep_all() { for (auto& [key, c] : cache_) c.kept = false; }
private:
    using Key = std::tuple<std::string, std::array<float, 8>, int>;
    struct Cached {
        canopy::AlphaSurface surface;
        lv_image_dsc_t image{};
        uint64_t used = 0;
        bool kept = false;
    };
    // The menu's native sizes, one atlas per pixel size from the bank on
    // disk, shared by every PerspectiveText in the process. Each keeps the
    // sizes it drew lately; begin_frame lets go of the rest, so moving UI
    // Scaling through its range does not leave every size loaded.
    // frame: the begin_frame count it was last drawn in; used: the call it
    // was last asked for in, which tells apart sizes drawn in one frame.
    struct NativeFont { std::shared_ptr<const FontAtlas> atlas; uint64_t frame = 0, used = 0; };
    const FontAtlas* native_font(float pixels) const;
    std::string bank_;
    mutable std::map<int,NativeFont> native_fonts_;
    std::set<int> kept_;
    // The least recently asked for size that may go (not kept, not drawn in
    // frame `busy`): native_fonts_.end() when none.
    std::map<int,NativeFont>::iterator oldest_evictable(uint64_t busy) const;
    size_t evictable() const;
    mutable uint64_t font_calls_ = 0;
    mutable uint64_t drawn_ = 0;  // the begin_frame count text was last drawn in
    uint64_t frames_ = 0;
    FontAtlas font_;
    int width_, height_;
    bool slant_=true;
    float scale_=1, column_=1;  // column_: one mockup column at scale_, screen units
    hud_place::Edges place_;
    size_t bytes_ = 0;
    size_t budget_, most_;
    bool warming_ = false, warm_keep_ = false, warm_skipped_ = false;
    int warm_budget_ = 0;
    lv_area_t* bounds_ = nullptr;
    uint64_t clock_ = 0, rasterizations_ = 0;
    std::map<Key, Cached> cache_;
    // canvas()'s placement: the raster's quad, and where its corner goes.
    struct Place { std::array<canopy::Point, 4> quad; int x, y; const FontAtlas* native; float spacing; };
    Place place(const std::string& text, float x, float baseline, float pixels, bool right_align) const;
    // The text's raster, rasterised now if need be (nullptr: nothing to draw, or warming).
    Cached* raster(const std::string& text, const Place& at);
    Cached* lookup(const std::string& text, const std::array<canopy::Point, 4>& quad, const FontAtlas* native, float spacing);
    struct Stack {
        std::vector<uint8_t> pixels;   // ARGB8888, composed rows [0, rows)
        lv_image_dsc_t image{};
        int x = 0, y = 0, w = 0, h = 0;  // from the raster's corner
        int rows = 0;
        uint64_t frame = 0;            // the begin_frame count it was last asked for in
        uint64_t composed = 0;         // the count rows were last composed in
    };
    std::map<std::pair<Key, std::vector<float>>, Stack> stacks_;
    size_t stack_bytes_ = 0;
    void paint(lv_layer_t* layer, const std::string& text, const std::array<canopy::Point, 4>& quad,
               const float* rgb, float alpha, int offset_x = 0, int offset_y = 0, const FontAtlas* native = nullptr,
               float spacing = 1);
    void remove(std::map<Key, Cached>::iterator entry);
};
} // namespace kestrel_ui
