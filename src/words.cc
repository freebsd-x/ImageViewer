#include "words.h"

#include "xrender/font_atlas.h"
#include "xrender/font_manager.h"
#include "xrender/text_shaper.h"

#include <algorithm>
#include <cmath>
#include FT_OUTLINE_H

namespace picture {

using namespace fbx::xrender;

Image words(const std::string& utf8, double size, uint32_t colour) {
    std::string s = utf8;
    for (char& c : s) if (static_cast<unsigned char>(c) < 32) c = ' ';
    FontFace* face = FontManager::getFace("Inter", FontWeight::Bold);
    if (!face || s.find_first_not_of(' ') == std::string::npos) return {};
    FontFace* emoji = FontManager::getEmojiFace();
    const auto shaped = TextShaper::getInstance().shapeText(s, face->hb_font_, face->face_id_, emoji ? emoji->hb_font_ : nullptr, emoji ? emoji->face_id_ : 0);
    const double k = size / GlyphCache::kRefSize;
    double wide = 0;
    for (const auto& g : shaped) wide += g.x_advance_ * k;
    const double pad = std::ceil(size * 0.15), base = std::ceil(size * 1.05);
    const auto w = static_cast<int64_t>(std::ceil(wide + 2 * pad)), h = static_cast<int64_t>(std::ceil(size * 1.45));
    if (w <= 0 || h <= 0 || w > 20000 || h > 4000) return {};
    Image to;
    to.w = static_cast<uint32_t>(w);
    to.h = static_cast<uint32_t>(h);
    to.rgba.resize(static_cast<size_t>(w * h * 4));
    const uint8_t rgb[] = {static_cast<uint8_t>(colour >> 16), static_cast<uint8_t>(colour >> 8), static_cast<uint8_t>(colour)};
    for (size_t i = 0; i < to.rgba.size(); i += 4) std::copy_n(rgb, 3, &to.rgba[i]);

    double pen = pad;
    for (const auto& g : shaped) {
        FontFace* f = FontManager::faceForId(g.face_id_, face);
        const FT_Face ft = f ? f->ft_face_ : nullptr;
        const double x = pen + g.x_offset_ * k, y = base - g.y_offset_ * k;
        pen += g.x_advance_ * k;
        if (!ft) continue;
        if (FT_Load_Glyph(ft, g.glyph_index_, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) == 0 && ft->glyph->format == FT_GLYPH_FORMAT_OUTLINE) {
            // (Made larger here, not in the face: that's shared with what draws the window.)
            FT_Outline& o = ft->glyph->outline;
            const auto scale = static_cast<FT_Fixed>(std::lround(k * 65536));
            const FT_Matrix m{scale, 0, 0, scale};
            FT_Outline_Transform(&o, &m);
            FT_BBox box;
            FT_Outline_Translate(&o, static_cast<FT_Pos>(std::lround((x - std::floor(x)) * 64)), 0);
            FT_Outline_Get_CBox(&o, &box);
            const int64_t l = box.xMin >> 6, b = box.yMin >> 6, gw = ((box.xMax + 63) >> 6) - l, gh = ((box.yMax + 63) >> 6) - b;
            if (gw <= 0 || gh <= 0 || gw > 8000 || gh > 8000) continue;
            FT_Outline_Translate(&o, -l * 64, -b * 64);
            std::vector<uint8_t> grey(static_cast<size_t>(gw * gh));
            FT_Bitmap bits{};
            bits.width = static_cast<unsigned>(gw);
            bits.rows = static_cast<unsigned>(gh);
            bits.pitch = static_cast<int>(gw);
            bits.buffer = grey.data();
            bits.num_grays = 256;
            bits.pixel_mode = FT_PIXEL_MODE_GRAY;
            if (FT_Outline_Get_Bitmap(ft->glyph->library, &o, &bits) != 0) continue;
            const int64_t left = static_cast<int64_t>(std::floor(x)) + l, top = std::llround(y) - b - gh;
            for (int64_t j = std::max<int64_t>(0, -top); j < gh && top + j < h; ++j)
                for (int64_t i = std::max<int64_t>(0, -left); i < gw && left + i < w; ++i) {
                    uint8_t& a = to.rgba[static_cast<size_t>(((top + j) * w + left + i) * 4 + 3)];
                    a = std::max(a, grey[static_cast<size_t>(j * gw + i)]);
                }
        } else if (FT_HAS_COLOR(ft) && FT_Load_Glyph(ft, g.glyph_index_, FT_LOAD_COLOR) == 0 && FT_Render_Glyph(ft->glyph, FT_RENDER_MODE_NORMAL) == 0 &&
                   ft->glyph->bitmap.pixel_mode == FT_PIXEL_MODE_BGRA && ft->glyph->bitmap.width && ft->glyph->bitmap.rows && ft->glyph->bitmap.pitch > 0) {
            const FT_Bitmap& b = ft->glyph->bitmap;      // an emoji, with its own colours
            Image e;
            e.w = b.width;
            e.h = b.rows;
            e.rgba.resize(static_cast<size_t>(e.w) * e.h * 4);
            for (uint32_t j = 0; j < e.h; ++j)
                for (uint32_t i = 0; i < e.w; ++i) {
                    const uint8_t* in = b.buffer + static_cast<size_t>(j) * static_cast<size_t>(b.pitch) + static_cast<size_t>(i) * 4;
                    uint8_t* out = &e.rgba[(static_cast<size_t>(j) * e.w + i) * 4];
                    const int a = in[3];
                    for (int c = 0; c < 3; ++c) out[c] = a ? static_cast<uint8_t>(std::min(255, in[2 - c] * 255 / a)) : 0;
                    out[3] = static_cast<uint8_t>(a);
                }
            const double ew = std::max(1.0, g.x_advance_ * k);
            e = resized(e, static_cast<uint32_t>(std::lround(ew)), static_cast<uint32_t>(std::max(1.0, std::round(ew * e.h / e.w))));
            const int64_t left = std::llround(x), top = std::llround(y + size * 0.2) - e.h;
            for (int64_t j = std::max<int64_t>(0, -top); j < e.h && top + j < h; ++j)
                for (int64_t i = std::max<int64_t>(0, -left); i < e.w && left + i < w; ++i)
                    std::copy_n(&e.rgba[static_cast<size_t>((j * e.w + i) * 4)], 4, &to.rgba[static_cast<size_t>(((top + j) * w + left + i) * 4)]);
        }
    }
    return to;
}

}  // namespace picture
