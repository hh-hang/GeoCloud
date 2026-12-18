#pragma once
#include "coordinates.h"
#include "tileset_types.h"
#include <string>
#include <unordered_set>
#include <vector>

namespace tileset {

struct SelectResult {
  std::vector<std::shared_ptr<TileNode>> visible;   // content-bearing tiles to draw
  std::vector<std::shared_ptr<TileNode>> demand;    // tiles whose content should load
  int visited=0;
};

// 每会话选择器。REPLACE：必要子节点均可渲染前保留父内容。
SelectResult selectTiles(const Tileset& ts, const ViewParams& view,
                         const std::unordered_set<std::string>& renderableContentUris);

} // namespace tileset
