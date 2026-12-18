#pragma once
#include "tileset_types.h"
#include <string>

namespace tileset {

struct LoadOptions {
  int maxNodes=50000;          // hard cap to avoid runaway expand
  int maxExternalDepth=8;      // nested tileset.json depth
  bool expandExternal=true;    // follow content uri ending in .json
};

// 从磁盘加载 tileset.json。内部路径在 tileset 目录下变为绝对路径。
Tileset loadTilesetJson(const std::string& tilesetJsonPath, const LoadOptions& opt={});

} // namespace tileset
