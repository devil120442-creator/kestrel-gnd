#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace kestrel_ui {
// What each slot of the HUD's two-slot buffer holds, region by region: the
// inputs (signature) its pixels were drawn from. The slots alternate, so a
// region that did not change is usually already in the slot being drawn,
// from two frames before: then nothing is copied or drawn. Only a region the
// other slot has and this one does not is copied (it was ~3.5 MB a frame at
// 1080p, the unchanged wing and the status line, copied every time).
class SlotRegions {
public:
    using Key = std::vector<uint8_t>;
    enum class Plan { Kept, Copy, Draw };
    // Forgets every slot's pixels (a new buffer or layout).
    void reset(size_t regions) {
        for (auto& s : held_) s.assign(regions, Key{});
    }
    size_t regions() const { return held_[0].size(); }
    // Region i of slot, to show what key draws; previous is the slot drawn
    // last (-1: none). Kept: the slot has it already. Copy: from previous.
    Plan plan(uint32_t slot, int previous, size_t i, const Key& key) const {
        if (slot >= held_.size() || key.empty()) return Plan::Draw;
        if (held_[slot][i] == key) return Plan::Kept;
        if (previous >= 0 && uint32_t(previous) < held_.size() && held_[uint32_t(previous)][i] == key) return Plan::Copy;
        return Plan::Draw;
    }
    // Whether the frame before showed the same pixels as key: its damage is
    // none, so they need no compare.
    bool unchanged(int previous, size_t i, const Key& key) const {
        return previous >= 0 && uint32_t(previous) < held_.size() && !key.empty() && held_[uint32_t(previous)][i] == key;
    }
    void hold(uint32_t slot, size_t i, Key key) {
        if (slot < held_.size()) held_[slot][i] = std::move(key);
    }
    // Drawing failed part way: the slot's pixels are unknown.
    void forget(uint32_t slot, size_t i) {
        if (slot < held_.size()) held_[slot][i].clear();
    }
private:
    std::array<std::vector<Key>, 2> held_;
};
}  // namespace kestrel_ui
