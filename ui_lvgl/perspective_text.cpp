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
constexpr size_t kStackBudget=3*1024*1024;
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
    if(const auto* font=native_font(pixels*scale_))return font->advance(text,pixels*scale_/font->pixels());
    return font_.advance(text)*pixels*scale_/canopy::kFontPixels;
}
PerspectiveText::~PerspectiveText() {
    for (auto& [key, st] : stacks_) if (!st.pixels.empty()) lv_image_cache_drop(&st.image);
    while (!cache_.empty()) remove(cache_.begin());
}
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
    // Stacks not asked for in 30 frames go, then the least lately asked for while past 3 MB.
    for (auto it = stacks_.begin(); it != stacks_.end();) {
        if (frames_ - it->second.frame <= 30) { ++it; continue; }
        if (!it->second.pixels.empty()) { lv_image_cache_drop(&it->second.image); stack_bytes_ -= it->second.pixels.size(); }
        it = stacks_.erase(it);
    }
    while (stack_bytes_ > kStackBudget) {
        auto victim = stacks_.end();
        for (auto it = stacks_.begin(); it != stacks_.end(); ++it)
            if (!it->second.pixels.empty() && (victim == stacks_.end() || it->second.frame < victim->second.frame)) victim = it;
        if (victim == stacks_.end()) break;
        lv_image_cache_drop(&victim->second.image);
        stack_bytes_ -= victim->second.pixels.size();
        stacks_.erase(victim);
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
    const auto quad = canopy::text_quad(width_, height_, left, x, y, size, bitmap_width, font_.advance(text), right_align, scale_, slant_, place_);
    // Dimmed by darkening, drawn opaque: the VRX Pro's text takes a colour
    // and no alpha (render::Canvas::text, hud/hud_canopy.cpp's rgb * ldim),
    // so a dimmed figure is grey over the picture, not seen through.
    const float k = std::min(alpha, 1.0f);
    const float dark[3] = {rgb[0] * k, rgb[1] * k, rgb[2] * k};
    paint(layer, text, quad, dark, std::min(fade, 1.0f), 0, offset_y);
}
PerspectiveText::Place PerspectiveText::place(const std::string& text, float x, float baseline, float pixels,
                                              bool right_align) const {
    pixels*=scale_;
    if(const auto* font=native_font(pixels)) {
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
        return {{{{0,0},{w,0},{w,h},{0,h}}},int(std::lround(x)),int(std::lround(baseline))-font->baseline(),font,spacing};
    }
    const float scale = pixels / canopy::kFontPixels;
    if (right_align) x -= font_.advance(text) * scale;
    const float top = baseline - canopy::kTextBaseline * scale;
    const float h = canopy::kTextCellHeight * scale;
    const float w = ((int(std::ceil(font_.advance(text) + 6)) + 15) & ~15) * scale;
    // Flat menu text is a reusable sprite. Anchor it on the pixel grid and
    // keep position out of its raster key: right-aligned values and help text
    // move as the blade unfolds, but their glyphs and size do not change.
    return {{{{0, 0}, {w, 0}, {w, h}, {0, h}}}, int(std::lround(x)), int(std::lround(top)), nullptr, 1};
}
void PerspectiveText::canvas(lv_layer_t* layer, const std::string& text, float x, float baseline,
                             float pixels, bool right_align, const float* rgb, float alpha,
                             int offset_x, int offset_y) {
    if (text.empty() || alpha <= 0) return;
    const Place at = place(text, x, baseline, pixels, right_align);
    paint(layer, text, at.quad, rgb, alpha, offset_x + at.x, offset_y + at.y, at.native, at.spacing);
}
void PerspectiveText::canvas_stack(lv_layer_t* layer, const std::string& text, float x, float baseline, float pixels,
                                   bool right_align, const std::vector<Copy>& copies) {
    if (text.empty() || copies.empty()) return;
    auto one_by_one = [&] {
        for (const auto& c : copies) canvas(layer, text, x, baseline, pixels, right_align, c.rgb, c.alpha, c.dx, c.dy);
    };
    if (warming_) { one_by_one(); return; }
    const Place at = place(text, x, baseline, pixels, right_align);
    Cached* r = raster(text, at);
    if (!r) return;
    r->used = ++clock_;
    // What the copies are, as paint draws them: the opacity it rounds to.
    std::vector<float> what;
    for (const auto& c : copies) {
        const float o = std::round(std::clamp(c.alpha * 255, 0.0f, 255.0f));
        if (o <= 0) continue;
        what.insert(what.end(), { float(uint8_t(c.rgb[0] * 255)), float(uint8_t(c.rgb[1] * 255)), float(uint8_t(c.rgb[2] * 255)), o,
                                  float(c.dx), float(c.dy) });
    }
    if (what.empty()) return;
    std::array<float, 8> coordinates;
    for (size_t i = 0; i < at.quad.size(); ++i) { coordinates[i * 2] = at.quad[i].x; coordinates[i * 2 + 1] = at.quad[i].y; }
    auto key = std::make_pair(Key{text, coordinates, at.native ? int(std::lround(at.native->pixels() * at.spacing * 64)) : 0}, what);
    auto found = stacks_.find(key);
    if (found == stacks_.end()) {
        stacks_.emplace(std::move(key), Stack{}).first->second.frame = frames_;
        one_by_one();
        return;
    }
    Stack& st = found->second;
    const bool again = st.frame + 1 == frames_ || !st.pixels.empty();
    st.frame = frames_;
    const auto& src = r->surface;
    if (!again) { one_by_one(); return; }
    if (st.pixels.empty()) {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        for (size_t i = 0; i < what.size(); i += 6) {
            x0 = std::min(x0, int(what[i + 4])); x1 = std::max(x1, int(what[i + 4]));
            y0 = std::min(y0, int(what[i + 5])); y1 = std::max(y1, int(what[i + 5]));
        }
        const int w = src.width + x1 - x0, h = src.height + y1 - y0;
        if (stack_bytes_ + size_t(w) * h * 4 > kStackBudget) { one_by_one(); return; }
        st.pixels.assign(size_t(w) * h * 4, 0);
        stack_bytes_ += st.pixels.size();
        st.x = x0; st.y = y0; st.w = w; st.h = h; st.rows = 0;
        st.image.header.magic = LV_IMAGE_HEADER_MAGIC;
        st.image.header.cf = LV_COLOR_FORMAT_ARGB8888;
        st.image.header.w = w; st.image.header.h = h;
        st.image.header.stride = w * 4;
        st.image.data_size = st.pixels.size(); st.image.data = st.pixels.data();
    }
    if (st.rows < st.h) {
        // Once a frame (it is drawn once for each rectangle repainted), an eighth of its rows:
        // each copy over the ones before, in premultiplied light, as blending them one by one
        // onto the screen leaves them (the copies' over, then over the screen, is the same).
        if (st.composed != frames_) {
            st.composed = frames_;
            const int end = std::min(st.h, st.rows + std::max(8, (st.h + 7) / 8));
            std::vector<float> light(size_t(st.w) * 4);
            float cover[256];
            for (int y = st.rows; y < end; y++) {
                std::fill(light.begin(), light.end(), 0.0f);
                for (size_t i = 0; i < what.size(); i += 6) {
                    const int sy = y - (int(what[i + 5]) - st.y);
                    if (sy < 0 || sy >= src.height) continue;
                    const float b = what[i + 2] / 255, g = what[i + 1] / 255, rr = what[i] / 255, o = what[i + 3] / 255;
                    for (int v = 0; v < 256; v++) cover[v] = v / 255.0f * o;
                    const uint8_t* in = &src.pixels[size_t(sy) * src.width];
                    float* out = &light[size_t(int(what[i + 4]) - st.x) * 4];
                    for (int sx = 0; sx < src.width; sx++, out += 4) {
                        if (!in[sx]) continue;
                        const float a = cover[in[sx]], k = 1 - a;
                        out[0] = b * a + out[0] * k; out[1] = g * a + out[1] * k; out[2] = rr * a + out[2] * k; out[3] = a + out[3] * k;
                    }
                }
                uint8_t* row = &st.pixels[size_t(y) * st.w * 4];
                for (int x = 0; x < st.w; x++) {
                    const float* l = &light[size_t(x) * 4];
                    if (l[3] <= 0) continue;
                    const float k = 255 / l[3];
                    for (int c = 0; c < 3; c++) row[x * 4 + c] = canopy::round_alpha(std::min(255.0f, l[c] * k));
                    row[x * 4 + 3] = canopy::round_alpha(l[3] * 255);
                }
            }
            st.rows = end;
        }
        if (st.rows < st.h) { one_by_one(); return; }
    }
    lv_draw_image_dsc_t image;
    lv_draw_image_dsc_init(&image);
    image.src = &st.image;
    const int ax = src.x + at.x + st.x, ay = src.y + at.y + st.y;
    lv_area_t area{ax, ay, ax + int(st.image.header.w) - 1, ay + int(st.image.header.h) - 1};
    if (bounds_) {
        if (bounds_->x1 > bounds_->x2) *bounds_ = area;
        else { bounds_->x1 = std::min(bounds_->x1, area.x1); bounds_->y1 = std::min(bounds_->y1, area.y1);
               bounds_->x2 = std::max(bounds_->x2, area.x2); bounds_->y2 = std::max(bounds_->y2, area.y2); }
    }
    lv_draw_image(layer, &image, &area);
}
lv_area_t PerspectiveText::canvas_area(const std::string& text, float x, float baseline, float pixels, bool right_align,
                                       int offset_x, int offset_y) const {
    // canvas()'s placement, step for step.
    pixels*=scale_;
    if(const auto* font=native_font(pixels)) {
        const float spacing=pixels/font->pixels();
        if(right_align)x-=font->advance(text,spacing);
        x+=2.0f*pixels/canopy::kFontPixels-2.0f;
        const int w=(int(std::ceil(font->advance(text,spacing)+6))+15)&~15,h=font->cell_height();
        const int left=offset_x+int(std::lround(x)),top=offset_y+int(std::lround(baseline))-font->baseline();
        return {left,top,left+w-1,top+h-1};
    }
    const float scale = pixels / canopy::kFontPixels;
    if (right_align) x -= font_.advance(text) * scale;
    const float top = baseline - canopy::kTextBaseline * scale;
    const float h = canopy::kTextCellHeight * scale;
    const float w = ((int(std::ceil(font_.advance(text) + 6)) + 15) & ~15) * scale;
    const int left=offset_x+int(std::lround(x)),y0=offset_y+int(std::lround(top));
    return {left-2,y0-2,left+int(std::ceil(w))+2,y0+int(std::ceil(h))+2};
}
PerspectiveText::Cached* PerspectiveText::lookup(const std::string& text, const std::array<canopy::Point, 4>& quad,
                                                 const FontAtlas* native, float spacing) {
    std::array<float, 8> coordinates;
    for (size_t i = 0; i < quad.size(); ++i) { coordinates[i * 2] = quad[i].x; coordinates[i * 2 + 1] = quad[i].y; }
    // A native text's size in 64ths of a pixel: one atlas draws several.
    Key key{text, coordinates, native ? int(std::lround(native->pixels() * spacing * 64)) : 0};
    auto found = cache_.find(key);
    if (found == cache_.end() && warming_ && warm_budget_ <= 0) { warm_skipped_ = true; return nullptr; }
    if (found == cache_.end()) {
        if (warming_) --warm_budget_;
        Cached entry;
        entry.surface = native ? native->rasterize(text, spacing) : canopy::warp_alpha(font_.rasterize(text), quad, width_, height_);
        ++rasterizations_;
        if (!entry.surface.width || !entry.surface.height) return nullptr;
        bytes_ += entry.surface.pixels.size();
        found = cache_.emplace(std::move(key), std::move(entry)).first;
        auto& c = found->second;
        c.image.header.magic = LV_IMAGE_HEADER_MAGIC;
        c.image.header.cf = LV_COLOR_FORMAT_A8;
        c.image.header.w = c.surface.width; c.image.header.h = c.surface.height;
        c.image.header.stride = c.surface.width;
        c.image.data_size = c.surface.pixels.size(); c.image.data = c.surface.pixels.data();
    }
    return &found->second;
}
PerspectiveText::Cached* PerspectiveText::raster(const std::string& text, const Place& at) {
    return lookup(text, at.quad, at.native, at.spacing);
}
void PerspectiveText::paint(lv_layer_t* layer, const std::string& text, const std::array<canopy::Point, 4>& quad,
                            const float* rgb, float alpha, int offset_x, int offset_y, const FontAtlas* native,
                            float spacing) {
    Cached* found = lookup(text, quad, native, spacing);
    if (!found) return;
    auto& c = *found;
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
