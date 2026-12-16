#include "perspective_text.hpp"
#include <algorithm>
#include <filesystem>
#include <mutex>

namespace kestrel_ui {
namespace {
// Beyond a working set of four sizes (what the menu or the HUD draws at one
// UI Scaling), a size not drawn in the last 30 frames is let go. The HUD
// draws all its text in each frame it renders, and a menu whose blade is
// cached draws nothing but keeps its four.
constexpr uint64_t kNativeFontIdleFrames=30;
constexpr size_t kNativeFontsKept=4, kNativeFontsMost=8;
std::mutex g_bank_mutex;
std::map<std::string,std::weak_ptr<const FontAtlas>> g_bank;
std::shared_ptr<const FontAtlas> shared_atlas(const std::string& path) {
    std::lock_guard<std::mutex> lock(g_bank_mutex);
    auto& slot=g_bank[path];
    if(auto atlas=slot.lock())return atlas;
    auto atlas=std::make_shared<const FontAtlas>(path);
    slot=atlas;
    return atlas;
}
}
size_t PerspectiveText::loaded_fonts() {
    std::lock_guard<std::mutex> lock(g_bank_mutex);
    return size_t(std::count_if(g_bank.begin(),g_bank.end(),[](const auto& e){return !e.second.expired();}));
}
PerspectiveText::PerspectiveText(const std::string& path, int w, int h, size_t budget, size_t most) : font_(path), width_(w), height_(h), budget_(budget), most_(most) {
    set_scale(1);
    auto directory=std::filesystem::path(path).parent_path();
    if(std::filesystem::is_directory(directory/"menu-fonts")) bank_=(directory/"menu-fonts").string();
    else if(std::filesystem::is_directory(directory.parent_path()/"menu-fonts")) bank_=(directory.parent_path()/"menu-fonts").string();
}
const FontAtlas* PerspectiveText::native_font(float pixels) const {
    const int n=int(std::lround(pixels));
    if(bank_.empty() || n<8 || n>48)return nullptr;
    auto& font=native_fonts_[n];
    font.frame=frames_; font.used=++font_calls_; drawn_=frames_;
    if(font.atlas)return font.atlas.get();
    font.atlas=shared_atlas(bank_+"/font-"+std::to_string(n)+".kuf");
    // A text that begin_frame rarely runs for still holds no more than the
    // most: the least recently asked for size not drawn in this frame goes
    // (only this call uses an atlas pointer, and cached text keeps its own
    // pixels). A frame drawing more sizes than that keeps them all, rather
    // than reading one again from the card in the middle of the draw.
    while(evictable()>kNativeFontsMost) {
        const auto oldest=oldest_evictable(frames_);
        if(oldest==native_fonts_.end())break;
        native_fonts_.erase(oldest);
    }
    return font.atlas.get();
}
static bool has_cjk(const std::string& text) {
    // True when the text needs the canopy atlas (the only one with the zh
    // subset): any non-ASCII codepoint except ° and •, which every native
    // size carries. The old byte test (>= 0xE3 lead) missed Latin-1 region
    // names (Å ô ç é), ’, —, … and ·, sending them to a native atlas that
    // lacks them ('?' fallback). Icons U+E000-E002 still count, as before.
    for (size_t i = 0; i < text.size();) {
        uint32_t c = uint8_t(text[i++]);
        int remaining = 0;
        if (c >= 0xc2 && c <= 0xdf) { remaining = 1; c &= 0x1f; }
        else if (c >= 0xe0 && c <= 0xef) { remaining = 2; c &= 0x0f; }
        else if (c >= 0xf0 && c <= 0xf4) { remaining = 3; c &= 7; }
        else if (c >= 0x80) return true;
        for (int n = 0; n < remaining; ++n) {
            if (i == text.size() || (uint8_t(text[i]) & 0xc0) != 0x80) return true;
            c = (c << 6) | (uint8_t(text[i++]) & 0x3f);
        }
        if (c >= 0x80 && c != 0xb0 && c != 0x2022) return true;
    }
    return false;
}
std::map<int,PerspectiveText::NativeFont>::iterator PerspectiveText::oldest_evictable(uint64_t busy) const {
    auto oldest=native_fonts_.end();
    for(auto it=native_fonts_.begin();it!=native_fonts_.end();++it)
        if(!kept_.count(it->first) && it->second.frame!=busy && (oldest==native_fonts_.end() || it->second.used<oldest->second.used))oldest=it;
    return oldest;
}
size_t PerspectiveText::evictable() const {
    return size_t(std::count_if(native_fonts_.begin(),native_fonts_.end(),[&](const auto& f){return !kept_.count(f.first);}));
}
void PerspectiveText::keep_sizes(const std::vector<float>& pixels) {
    kept_.clear();
    if(bank_.empty())return;
    for(const float p:pixels) {
        const int n=int(std::lround(p));
        if(n<8 || n>48)continue;
        kept_.insert(n);
        auto& font=native_fonts_[n];
        if(!font.atlas)font.atlas=shared_atlas(bank_+"/font-"+std::to_string(n)+".kuf");
    }
}
float PerspectiveText::canvas_advance(const std::string& text,float pixels) const {
    if(has_cjk(text)) return font_.advance(text)*pixels*scale_/canopy::kFontPixels;
    if(const auto* font=native_font(pixels*scale_))return font->advance(text,pixels*scale_/font->pixels());
    return font_.advance(text)*pixels*scale_/canopy::kFontPixels;
}
PerspectiveText::~PerspectiveText() { while (!cache_.empty()) remove(cache_.begin()); }
void PerspectiveText::remove(std::map<Key, Cached>::iterator entry) {
    lv_image_cache_drop(&entry->second.image);
    lv_image_header_cache_drop(&entry->second.image);
    bytes_ -= entry->second.surface.pixels.size();
    cache_.erase(entry);
}
void PerspectiveText::begin_frame() {
    // Called before lv_timer_handler, when the previous synchronous software
    // draw is complete. Never evict images from a DRAW callback: LVGL may still
    // have queued draw tasks referring to them in another partial-buffer strip.
    while (cache_.size() > most_ || bytes_ > budget_) {
        auto victim = cache_.end();
        for (auto it = cache_.begin(); it != cache_.end(); ++it)
            if (!it->second.kept && (victim == cache_.end() || it->second.used < victim->second.used)) victim = it;
        if (victim == cache_.end()) break;
        remove(victim);
    }
    // Cached text keeps its own pixels: no image refers to an atlas.
    // The sizes of the last frame that drew any text all stay, however many:
    // a page drawing more than the most (HUD > Stats) redraws them
    // all in its next refresh, and letting one go here read it again from
    // the card in every refresh - seconds a frame with a live link, and the
    // keypad unread meanwhile. Since the oldest asked for size goes first,
    // when it was drawn in that frame, so was every other.
    ++frames_;
    while (evictable() > kNativeFontsKept) {
        const auto oldest = oldest_evictable(~uint64_t(0));
        if (oldest == native_fonts_.end() || oldest->second.frame == drawn_) break;
        if (evictable() <= kNativeFontsMost && frames_ - oldest->second.frame < kNativeFontIdleFrames) break;
        native_fonts_.erase(oldest);
    }
}
void PerspectiveText::set_scale(float scale) {
    scale_ = scale; column_ = canopy::screen_frame(width_, height_, scale).UX;
}
float PerspectiveText::design_advance(const std::string& text, float size) const {
    // In mockup columns, which grow with the scale as the type does.
    return font_.advance(text) * size * scale_ / (canopy::kTextCellHeight * column_);
}
void PerspectiveText::panel(lv_layer_t* layer, const std::string& text, bool left, float x,
                            float y, float size, bool right_align, const float* rgb, float alpha, int offset_y,
                            float fade) {
    if (text.empty() || alpha <= 0 || (fade <= 0.003f && !warming_)) return;
    size*=scale_;
    // The glyph strip has the same padding/aligned width as the GLES texture.
    const float bitmap_width = float((int(std::ceil(font_.advance(text) + 6)) + 15) & ~15);
    const auto quad = canopy::text_quad(width_, height_, left, x, y, size, bitmap_width, font_.advance(text), right_align, scale_, slant_);
    // Dimmed by darkening, drawn opaque: the VRX Pro's text takes a colour
    // and no alpha (render::Canvas::text, hud/hud_canopy.cpp's rgb * ldim),
    // so a dimmed figure is grey over the picture, not seen through.
    const float k = std::min(alpha, 1.0f);
    const float dark[3] = {rgb[0] * k, rgb[1] * k, rgb[2] * k};
    paint(layer, text, quad, dark, std::min(fade, 1.0f), 0, offset_y);
}
void PerspectiveText::canvas(lv_layer_t* layer, const std::string& text, float x, float baseline,
                             float pixels, bool right_align, const float* rgb, float alpha,
                             int offset_x, int offset_y) {
    if (text.empty() || alpha <= 0) return;
    pixels*=scale_;
    if(const auto* font=has_cjk(text)?nullptr:native_font(pixels)) {
        // The nearest whole-pixel atlas, its glyphs spaced at this size (at
        // 720p 23*720/1080 is 15.33 px: the 15 px atlas's steps fell 2% short,
        // a pixel or two by a word's end, where the VRX Pro's scaled ones land).
        const float spacing=pixels/font->pixels();
        if(right_align)x-=font->advance(text,spacing);
        // The bake sets each glyph 2 px into its bitmap at every size; the
        // VRX Pro's text texture 2 px at 40 px, scaled (render/text_cache.cpp):
        // its letters start 2*pixels/40 past x, so ours too.
        x+=2.0f*pixels/canopy::kFontPixels-2.0f;
        const float w=float((int(std::ceil(font->advance(text,spacing)+6))+15)&~15),h=float(font->cell_height());
        paint(layer,text,{{{0,0},{w,0},{w,h},{0,h}}},rgb,alpha,
              offset_x+int(std::lround(x)),offset_y+int(std::lround(baseline))-font->baseline(),font,spacing);
        return;
    }
    const float scale = pixels / canopy::kFontPixels;
    if (right_align) x -= font_.advance(text) * scale;
    const float top = baseline - canopy::kTextBaseline * scale;
    const float h = canopy::kTextCellHeight * scale;
    const float w = ((int(std::ceil(font_.advance(text) + 6)) + 15) & ~15) * scale;
    // Flat menu text is a reusable sprite. Anchor it on the pixel grid and
    // keep position out of its raster key: right-aligned values and help text
    // move as the blade unfolds, but their glyphs and size do not change.
    paint(layer, text, {{{0, 0}, {w, 0}, {w, h}, {0, h}}}, rgb, alpha,
          offset_x+int(std::lround(x)),offset_y+int(std::lround(top)));
}
void PerspectiveText::paint(lv_layer_t* layer, const std::string& text, const std::array<canopy::Point, 4>& quad,
                            const float* rgb, float alpha, int offset_x, int offset_y, const FontAtlas* native,
                            float spacing) {
    std::array<float, 8> coordinates;
    for (size_t i = 0; i < quad.size(); ++i) { coordinates[i * 2] = quad[i].x; coordinates[i * 2 + 1] = quad[i].y; }
    // A native text's size in 64ths of a pixel: one atlas draws several.
    Key key{text, coordinates, native ? int(std::lround(native->pixels() * spacing * 64)) : 0};
    auto found = cache_.find(key);
    if (found == cache_.end() && warming_ && warm_budget_ <= 0) { warm_skipped_ = true; return; }
    if (found == cache_.end()) {
        if (warming_) --warm_budget_;
        Cached entry;
        entry.surface = native ? native->rasterize(text, spacing) : canopy::warp_alpha(font_.rasterize(text), quad, width_, height_);
        ++rasterizations_;
        if (!entry.surface.width || !entry.surface.height) return;
        bytes_ += entry.surface.pixels.size();
        found = cache_.emplace(std::move(key), std::move(entry)).first;
        auto& c = found->second;
        c.image.header.magic = LV_IMAGE_HEADER_MAGIC;
        c.image.header.cf = LV_COLOR_FORMAT_A8;
        c.image.header.w = c.surface.width; c.image.header.h = c.surface.height;
        c.image.header.stride = c.surface.width;
        c.image.data_size = c.surface.pixels.size(); c.image.data = c.surface.pixels.data();
    }
    auto& c = found->second;
    c.used = ++clock_;
    if (warming_) { c.kept = c.kept || warm_keep_; return; }
    lv_draw_image_dsc_t image;
    lv_draw_image_dsc_init(&image);
    image.src = &c.image;
    image.recolor = lv_color_make(uint8_t(rgb[0] * 255), uint8_t(rgb[1] * 255), uint8_t(rgb[2] * 255));
    image.recolor_opa = LV_OPA_COVER;
    image.opa = lv_opa_t(std::clamp(alpha * 255, 0.0f, 255.0f));
    const int x = c.surface.x + offset_x, y = c.surface.y + offset_y;
    lv_area_t area{x, y, x + c.surface.width - 1, y + c.surface.height - 1};
    if (bounds_) {
        if (bounds_->x1 > bounds_->x2) *bounds_ = area;
        else { bounds_->x1 = std::min(bounds_->x1, area.x1); bounds_->y1 = std::min(bounds_->y1, area.y1);
               bounds_->x2 = std::max(bounds_->x2, area.x2); bounds_->y2 = std::max(bounds_->y2, area.y2); }
    }
    lv_draw_image(layer, &image, &area);
}
} // namespace kestrel_ui
