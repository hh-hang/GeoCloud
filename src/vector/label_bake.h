#pragma once
#include "font_face.h"
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace vector {

struct BakedLabel {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> rgba; // 左上原点，大小 w*h*4
};

namespace detail {

// 解码一个 UTF-8 码点；前进 i。失败返回 0。
inline std::uint32_t nextUtf8(const std::string& s, size_t& i){
  if (i >= s.size()) return 0;
  const unsigned char c0 = static_cast<unsigned char>(s[i++]);
  if (c0 < 0x80) return c0;
  if ((c0 & 0xE0) == 0xC0) {
    if (i >= s.size()) return 0;
    const unsigned char c1 = static_cast<unsigned char>(s[i++]);
    return (static_cast<std::uint32_t>(c0 & 0x1F) << 6) | (c1 & 0x3F);
  }
  if ((c0 & 0xF0) == 0xE0) {
    if (i + 1 >= s.size()) return 0;
    const unsigned char c1 = static_cast<unsigned char>(s[i++]);
    const unsigned char c2 = static_cast<unsigned char>(s[i++]);
    return (static_cast<std::uint32_t>(c0 & 0x0F) << 12) |
           (static_cast<std::uint32_t>(c1 & 0x3F) << 6) | (c2 & 0x3F);
  }
  if ((c0 & 0xF8) == 0xF0) {
    if (i + 2 >= s.size()) return 0;
    const unsigned char c1 = static_cast<unsigned char>(s[i++]);
    const unsigned char c2 = static_cast<unsigned char>(s[i++]);
    const unsigned char c3 = static_cast<unsigned char>(s[i++]);
    return (static_cast<std::uint32_t>(c0 & 0x07) << 18) |
           (static_cast<std::uint32_t>(c1 & 0x3F) << 12) |
           (static_cast<std::uint32_t>(c2 & 0x3F) << 6) | (c3 & 0x3F);
  }
  return 0;
}

inline void blitGlyph(BakedLabel& img, int dstX, int dstY,
                      const FT_Bitmap& bmp){
  for (unsigned int row = 0; row < bmp.rows; ++row) {
    for (unsigned int col = 0; col < bmp.width; ++col) {
      const int x = dstX + static_cast<int>(col);
      const int y = dstY + static_cast<int>(row);
      if (x < 0 || y < 0 || x >= img.width || y >= img.height) continue;
      const unsigned char a = bmp.buffer[row * static_cast<unsigned>(bmp.pitch) + col];
      if (!a) continue;
      const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(img.width) + static_cast<size_t>(x)) * 4;
      // 白色字形，alpha 来自 FreeType 灰度位图。
      img.rgba[i + 0] = 255;
      img.rgba[i + 1] = 255;
      img.rgba[i + 2] = 255;
      img.rgba[i + 3] = a;
    }
  }
}

} // namespace detail

// 用 FreeType 将 UTF-8（ASCII+CJK）烘焙为 RGBA 条带。
inline BakedLabel bakeLabelTexture(FontFace& font, const std::string& text, int padPx = 2){
  if (text.empty()) throw std::runtime_error("vector: empty label text");
  FT_Face face = font.face();

  struct GlyphPlace {
    std::uint32_t cp = 0;
    int penX = 0;
    FT_Glyph_Metrics metrics{};
    FT_Bitmap bitmap{};
    bool hasBitmap = false;
  };

  // 第一遍测量（加载不渲染取 advance；第二遍渲染）。
  int penX = padPx;
  int maxAscent = 0;
  int maxDescent = 0;
  std::vector<std::uint32_t> cps;
  {
    size_t i = 0;
    while (i < text.size()) {
      const std::uint32_t cp = detail::nextUtf8(text, i);
      if (!cp) continue;
      cps.push_back(cp);
      if (FT_Load_Char(face, cp, FT_LOAD_DEFAULT)) continue;
      const auto& m = face->glyph->metrics;
      const int asc = static_cast<int>((m.horiBearingY + 63) >> 6);
      const int desc = static_cast<int>(((m.height - m.horiBearingY) + 63) >> 6);
      if (asc > maxAscent) maxAscent = asc;
      if (desc > maxDescent) maxDescent = desc;
      penX += static_cast<int>((m.horiAdvance + 63) >> 6);
    }
  }
  if (cps.empty()) throw std::runtime_error("vector: no codepoints in label");

  BakedLabel out;
  out.width = penX + padPx;
  out.height = maxAscent + maxDescent + padPx * 2;
  if (out.width < 1) out.width = 1;
  if (out.height < 1) out.height = 1;
  out.rgba.assign(static_cast<size_t>(out.width) * static_cast<size_t>(out.height) * 4u, 0);

  penX = padPx;
  const int baseline = padPx + maxAscent;
  for (std::uint32_t cp : cps) {
    if (FT_Load_Char(face, cp, FT_LOAD_RENDER)) {
      continue;
    }
    FT_GlyphSlot g = face->glyph;
    const int dstX = penX + static_cast<int>(g->bitmap_left);
    const int dstY = baseline - static_cast<int>(g->bitmap_top);
    if (g->bitmap.buffer && g->bitmap.pixel_mode == FT_PIXEL_MODE_GRAY)
      detail::blitGlyph(out, dstX, dstY, g->bitmap);
    penX += static_cast<int>(g->advance.x >> 6);
  }
  return out;
}

inline size_t countOpaquePixels(const BakedLabel& img, std::uint8_t alphaMin = 32){
  size_t n = 0;
  for (size_t i = 3; i < img.rgba.size(); i += 4) {
    if (img.rgba[i] >= alphaMin) ++n;
  }
  return n;
}

} // namespace vector
