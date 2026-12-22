#pragma once
#include "canopy_wedge.hpp"
#include "hud_buffer.hpp"
#include "hud_renderer.hpp"
#include "slot_regions.hpp"
#include "perspective_text.hpp"
#include "arena_panel.hpp"
#include "lvgl.h"
#include <array>
#include <map>
#include <vector>

namespace kestrel_ui {
// Passive LVGL View: it draws HudData exactly as provided. No Model, backend,
// input socket, telemetry parsing, command path or framebuffer access.
class HudView final : public HudRenderer {
public:
    // scale: the UI scale in tenths (5..20), for the renderer's life; arena:
    // laid out for HUD Style ARENA (its regions, its panels baked), not the
    // canopy - a renderer draws the one it was made for.
    // place: where the HUD sits (ui/hud_place.hpp), likewise.
    HudView(int width, int height, const std::string& assets, int scale = 10, bool arena = false,
            hud_place::Placement place = {});
    ~HudView() override;
    const hud_ipc::Layout& layout() const override { return layout_; }
    void render(const HudData& data, HudBuffer& buffer, uint32_t slot) override;
    size_t cache_bytes() const override { return text_.cached_bytes(); }
    uint64_t rasters() const override { return text_.rasterizations(); }
private:
    struct Asset {
        std::vector<uint8_t> pixels;
        lv_image_dsc_t image{};
        int x = 0, y = 0;
        void load(const std::string& path, int width, int height);
        static bool fits(const std::string& path, int width, int height);
        void bake(int width, int height, bool left, float s, const hud_place::Edges& place);
        void describe(int width, int height);
    } assets_[2];
    // ARENA's hex panels: baked once, put in the theme's ground when it changes.
    struct ArenaPanel {
        ArenaPanelMask mask;
        std::vector<uint8_t> pixels;
        lv_image_dsc_t image{};
        int theme = -1;
    } arena_[2];
    int width_, height_;
    float scale_;  // the UI scale, 1 = 1.0x
    hud_place::Placement placement_;   // where the HUD sits
    hud_place::Edges place_;           // ...as its edges
    bool arena_layout_ = false;
    hud_ipc::Layout layout_;
    PerspectiveText text_;
    HudData data_;
    // As VectorHud: a region whose inputs are those of the frame before is
    // copied from it, not drawn again - a reading on the right blade no
    // longer costs the left one and the status line.
    SlotRegions slots_;
    const HudBuffer* last_buffer_ = nullptr;
    int previous_slot_ = -1;
    uint32_t reused_ = 0;
    std::vector<uint8_t> signature(size_t region) const;
public:
    uint32_t reused_regions() const override { return reused_; }
private:
    lv_obj_t* screen_ = nullptr;
    std::array<lv_obj_t*, 3> objects_{};
    static void draw_event(lv_event_t* event);
    void panel(lv_layer_t* layer, bool left);
    void status(lv_layer_t* layer);
    void arena_panel(lv_layer_t* layer, bool left);                // hud_arena.cpp
    void arena_theme(int theme);
    void arena_quad(lv_layer_t* layer, bool left, float x0, float y0, float x1, float y1, const float* rgb, float alpha);
    void track(lv_layer_t* layer, bool left, float start, float end, float y, float height,
               int segments, float level, const float* rgb, float alpha, float block, float lit_k = 1.0f);
    float arm_line_reach() const;
    // A track segment's coverage, rasterized once (hud_view.cpp).
    struct QuadMask {
        std::vector<uint8_t> pixels;
        lv_image_dsc_t image{};
        int x = 0, y = 0, width = 0, height = 0;
    };
    std::map<std::array<int, 8>, QuadMask> quad_masks_;
    const QuadMask& quad_mask(const std::array<canopy::Point, 4>& q);
    // The blades' rules, baked once with the view (canopy_wedge.hpp): left
    // and right, the top one and the bottom one.
    struct Rule {
        std::vector<RuleTile> tiles;
        std::vector<lv_image_dsc_t> images;
    } rules_[2][2];
};
} // namespace kestrel_ui
