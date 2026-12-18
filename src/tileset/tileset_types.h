#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tileset {

enum class Refine { Replace, Add };

// OBB：center(3) + 半轴列 x,y,z(9) = 12 个 double（3D Tiles box）。
struct BoundingBox {
  std::array<double, 12> box{};
  bool valid=false;
};

struct TileNode {
  std::string id;                 // stable id: absolute content uri or synthetic path
  std::string contentUri;         // absolute filesystem path if content present
  std::string externalTilesetUri; // absolute path if content is nested tileset.json
  BoundingBox bv;
  double geometricError=0;
  Refine refine=Refine::Replace;
  std::vector<std::shared_ptr<TileNode>> children;
  std::shared_ptr<TileNode> parent;
};

struct Tileset {
  std::string rootPath; // absolute tileset.json path
  std::shared_ptr<TileNode> root;
  std::array<double, 16> rootTransform{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
  bool hasRootTransform=false;
  int nodeCount=0;
};

} // namespace tileset
