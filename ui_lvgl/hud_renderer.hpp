#pragma once
#include "hud_buffer.hpp"
#include <memory>

namespace kestrel_ui {
enum class HudStyle { Canopy, Vector };
class HudRenderer {
public:
    virtual ~HudRenderer() = default;
    virtual const hud_ipc::Layout& layout() const = 0;
    virtual void render(const HudData& data, HudBuffer& buffer, uint32_t slot) = 0;
    virtual size_t cache_bytes() const = 0;
    virtual uint64_t rasters() const = 0;
    // The regions the last render copied from the frame before, unchanged
    // (their inputs were the same): no need to compare their pixels.
    virtual uint32_t reused_regions() const { return 0; }
};
// scale: the UI scale in tenths (5..20), fixed for the renderer's life: its
// layout, its baked ground and its text all follow it. A new scale is a new
// renderer (HudClient and InlineHud make one when HudData::text_scale changes).
// arena: laid out for HUD Style ARENA (HudData::arena_style), likewise fixed;
// the vector HUD has none. place: where the HUD sits (HudData::placement),
// likewise fixed; the vector HUD (an experiment) does not take it.
std::unique_ptr<HudRenderer> make_hud_renderer(HudStyle style, int width, int height, const std::string& assets,
                                               int scale = 10, bool arena = false, hud_place::Placement place = {});
} // namespace kestrel_ui
