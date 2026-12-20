#pragma once
#include "hud_protocol.hpp"
#include "hud_renderer.hpp"
#include "lvgl.h"
#include <memory>
#include <string>

namespace kestrel_ui {
// UI renderer adapter. Wire/domain types remain graphics-independent; LVGL
// image descriptors are confined to this software compositor implementation.
class HudSource {
public:
    virtual ~HudSource() = default;
    virtual void update(const HudData& data, uint64_t now) = 0;
    virtual const hud_ipc::Layout& layout() const = 0;
    virtual const lv_image_dsc_t* image(size_t region) const = 0;
    virtual uint64_t revision() const = 0;
    virtual uint32_t changed_regions() const = 0;
    // A changed region's changed pixels, within it (by default all of it).
    virtual hud_ipc::Rect damage(size_t region) const { (void)region; return {0, 0, UINT32_MAX, UINT32_MAX}; }
    virtual size_t cache_bytes() const = 0;
    virtual uint64_t rasters() const = 0;
};
// Synchronous adapter for pixel/regression tests and offscreen benchmarks.
// It uses the exact same passive View as the separate executable.
class InlineHud final : public HudSource {
public:
    InlineHud(int width, int height, const std::string& assets, HudStyle style = HudStyle::Canopy);
    ~InlineHud() override;
    void update(const HudData& data, uint64_t now) override;
    const hud_ipc::Layout& layout() const override;
    const lv_image_dsc_t* image(size_t region) const override;
    uint64_t revision() const override;
    uint32_t changed_regions() const override;
    hud_ipc::Rect damage(size_t region) const override;
    size_t cache_bytes() const override;
    uint64_t rasters() const override;
private:
    struct Impl; std::unique_ptr<Impl> impl_;
};
class HudClient final : public HudSource {
public:
    // scale: the UI scale (tenths) to start the renderer at; arena: laid out
    // for HUD Style ARENA. A HudData of another text_scale, or of ARENA where
    // there was none (or none where there was), starts a new renderer for it,
    // once the setting has stayed put for a moment (stepping through the
    // range restarts it once). place: where the HUD sits (HudData::placement),
    // the same.
    HudClient(int width, int height, const std::string& assets, const std::string& executable, int scale = 10,
              bool arena = false, hud_place::Placement place = {});
    ~HudClient() override;
    void update(const HudData& data, uint64_t now) override;
    const hud_ipc::Layout& layout() const override;
    const lv_image_dsc_t* image(size_t region) const override;
    uint64_t revision() const override;
    uint32_t changed_regions() const override;
    hud_ipc::Rect damage(size_t region) const override;
    size_t cache_bytes() const override;
    uint64_t rasters() const override;
    int pid() const;
    uint64_t restarts() const;  // after a failure; not for a new scale
    int scale() const;
    bool arena() const;
    uint64_t frames() const;
    uint64_t render_us() const;
private:
    struct Impl; std::unique_ptr<Impl> impl_;
};
} // namespace kestrel_ui
