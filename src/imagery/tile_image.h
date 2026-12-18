#pragma once
#include "color_query.h"
#include "stb_image.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cpl_conv.h>
#include <gdal_priv.h>
#include <mutex>
#include <string>
#include <vector>

namespace imagery {

struct DecodedTile {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> rgba;
};

inline void ensureGdalRegistered(){
  static std::once_flag once;
  std::call_once(once, []{ GDALAllRegister(); });
}

inline const char* guessImageExt(const std::uint8_t* data, size_t size){
  if (size >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') return ".png";
  if (size >= 2 && data[0] == 0xFF && data[1] == 0xD8) return ".jpg";
  if (size >= 4 && ((data[0] == 'I' && data[1] == 'I') || (data[0] == 'M' && data[1] == 'M'))) return ".tif";
  return ".bin";
}

inline bool decodeTileImageStb(const std::uint8_t* data, size_t size, DecodedTile& out){
  int w = 0, h = 0, comp = 0;
  stbi_uc* pixels = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &comp, 4);
  if (!pixels || w < 1 || h < 1) {
    if (pixels) stbi_image_free(pixels);
    return false;
  }
  out.width = w;
  out.height = h;
  out.rgba.assign(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
  stbi_image_free(pixels);
  return true;
}

inline bool decodeTileImageGdal(const std::uint8_t* data, size_t size, DecodedTile& out){
  ensureGdalRegistered();
  static std::atomic<std::uint64_t> seq{0};
  const std::string memPath = "/vsimem/imagery_tile_" + std::to_string(seq.fetch_add(1))
                            + guessImageExt(data, size);
  GByte* owned = static_cast<GByte*>(CPLMalloc(size));
  if (!owned) return false;
  std::memcpy(owned, data, size);
  VSILFILE* fp = VSIFileFromMemBuffer(memPath.c_str(), owned, static_cast<vsi_l_offset>(size), TRUE);
  if (!fp) { CPLFree(owned); return false; }
  VSIFCloseL(fp);
  GDALDataset* ds = static_cast<GDALDataset*>(GDALOpen(memPath.c_str(), GA_ReadOnly));
  if (!ds) {
    VSIUnlink(memPath.c_str());
    return false;
  }
  const int w = ds->GetRasterXSize();
  const int h = ds->GetRasterYSize();
  const int bands = ds->GetRasterCount();
  if (w < 1 || h < 1 || bands < 1) {
    GDALClose(ds);
    VSIUnlink(memPath.c_str());
    return false;
  }
  out.width = w;
  out.height = h;
  out.rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 255);
  std::vector<std::uint8_t> band(static_cast<size_t>(w) * static_cast<size_t>(h));
  auto readBand = [&](int b1, int dstChannel){
    if (b1 > bands) return;
    if (ds->GetRasterBand(b1)->RasterIO(GF_Read, 0, 0, w, h, band.data(), w, h, GDT_Byte, 0, 0) != CE_None)
      return;
    for (int i = 0; i < w * h; ++i) out.rgba[static_cast<size_t>(i) * 4 + dstChannel] = band[static_cast<size_t>(i)];
  };
  if (bands >= 3) {
    readBand(1, 0); readBand(2, 1); readBand(3, 2);
    if (bands >= 4) readBand(4, 3);
  } else {
    readBand(1, 0); readBand(1, 1); readBand(1, 2);
  }
  GDALClose(ds);
  VSIUnlink(memPath.c_str());
  return true;
}

// 经 stb 解码 PNG/JPEG；GeoTIFF 等经 GDAL /vsimem。
inline bool decodeTileImage(const std::uint8_t* data, size_t size, DecodedTile& out){
  if (!data || size == 0) return false;
  const char* ext = guessImageExt(data, size);
  if (std::strcmp(ext, ".png") == 0 || std::strcmp(ext, ".jpg") == 0) {
    if (decodeTileImageStb(data, size, out)) return true;
  }
  if (decodeTileImageGdal(data, size, out)) return true;
  // 最后手段：未知魔数用 stb（部分服务器省略签名）。
  return decodeTileImageStb(data, size, out);
}

inline Rgba8 sampleDecodedBilinear(const DecodedTile& tile, double px, double py){
  Rgba8 c{0,0,0,0};
  if (tile.width < 1 || tile.height < 1 || tile.rgba.size() < static_cast<size_t>(tile.width * tile.height * 4))
    return c;
  px = std::min(std::max(px, 0.0), static_cast<double>(tile.width - 1));
  py = std::min(std::max(py, 0.0), static_cast<double>(tile.height - 1));
  const int i0 = static_cast<int>(std::floor(px));
  const int j0 = static_cast<int>(std::floor(py));
  const int i1 = std::min(i0 + 1, tile.width - 1);
  const int j1 = std::min(j0 + 1, tile.height - 1);
  const double tx = px - i0;
  const double ty = py - j0;
  auto at = [&](int i, int j, int ch) -> double {
    return tile.rgba[(static_cast<size_t>(j) * tile.width + i) * 4 + ch];
  };
  auto blend = [&](int ch){
    const double z0 = at(i0,j0,ch) * (1.0 - tx) + at(i1,j0,ch) * tx;
    const double z1 = at(i0,j1,ch) * (1.0 - tx) + at(i1,j1,ch) * tx;
    const double z = z0 * (1.0 - ty) + z1 * ty;
    if (z < 0) return static_cast<std::uint8_t>(0);
    if (z > 255) return static_cast<std::uint8_t>(255);
    return static_cast<std::uint8_t>(std::lround(z));
  };
  c.r = blend(0); c.g = blend(1); c.b = blend(2); c.a = blend(3);
  return c;
}

} // namespace imagery
