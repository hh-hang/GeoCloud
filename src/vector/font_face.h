#pragma once
#include <ft2build.h>
#include FT_FREETYPE_H
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace vector {

inline std::string resolveFontPath(){
  namespace fs = std::filesystem;
  if (const char* e = std::getenv("GEOCLOUD_FONT"); e && *e && fs::exists(e)) return e;

  const char* systemRoot = std::getenv("SystemRoot");
  if (!systemRoot || !*systemRoot) return {};
  const auto fonts = fs::path(systemRoot) / "Fonts";
  for (const char* name : {"Noto Sans SC.ttf", "NotoSansSC-Regular.otf", "NotoSansSC-Medium.otf",
                           "NotoSansSC-VF.ttf", "msyh.ttc", "simsun.ttc"}) {
    const auto c = fonts / name;
    std::error_code ec;
    if (fs::exists(c, ec)) return c.string();
  }
  return {};
}

// 持有标注烘焙用 FT_Library + FT_Face。
class FontFace {
public:
  explicit FontFace(const std::string& path = {}, int faceIndex = 0, int pixelSize = 32){
    path_ = path.empty() ? resolveFontPath() : path;
    if (path_.empty()) throw std::runtime_error("vector: no font (set GEOCLOUD_FONT)");
    if (FT_Init_FreeType(&lib_)) throw std::runtime_error("vector: FT_Init_FreeType failed");
    if (FT_New_Face(lib_, path_.c_str(), faceIndex, &face_)) {
      FT_Done_FreeType(lib_);
      lib_ = nullptr;
      throw std::runtime_error("vector: FT_New_Face failed: " + path_);
    }
    if (FT_Set_Pixel_Sizes(face_, 0, static_cast<FT_UInt>(pixelSize))) {
      FT_Done_Face(face_);
      FT_Done_FreeType(lib_);
      face_ = nullptr;
      lib_ = nullptr;
      throw std::runtime_error("vector: FT_Set_Pixel_Sizes failed");
    }
    pixelSize_ = pixelSize;
  }

  ~FontFace(){
    if (face_) FT_Done_Face(face_);
    if (lib_) FT_Done_FreeType(lib_);
  }

  FontFace(const FontFace&) = delete;
  FontFace& operator=(const FontFace&) = delete;

  FT_Face face() const { return face_; }
  const std::string& path() const { return path_; }
  int pixelSize() const { return pixelSize_; }

private:
  FT_Library lib_ = nullptr;
  FT_Face face_ = nullptr;
  std::string path_;
  int pixelSize_ = 32;
};

} // namespace vector
