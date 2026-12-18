#pragma once
#include "../geo/camera_relative_origin.h"
#include "../geo/geo_pick.h"
#include "../tileset/tileset_session.h"
#include "../imagery/imagery_engine.h"
#include "../cache/tile_content_cache.h"
#include <vsg/all.h>
#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace geocloud {
class CesiumGlobe;
}

struct VectorLayerView {
  vsg::ref_ptr<vsg::Switch> node;
  bool present = true;
  bool visible = true;

  void set(bool newPresent, bool newVisible) {
    present = newPresent;
    visible = newVisible;
    node->setAllChildren(present && visible);
  }
};

struct GlobeLiveScene {
  vsg::ref_ptr<vsg::Node> root;
  // 双保险 LIVE_TILES：B 使用独立 prepared root（共享 DEM/vector 引用，独立 tileset Group）。
  vsg::ref_ptr<vsg::Node> rootB;
  size_t tileCount = 0;
  size_t triCount = 0;
  size_t visited = 0;
  int horizonCulled = 0;
  bool demDeformed = false;
  bool imageryDraped = false;
  bool gpuImagery = false; // C4b 纹理覆盖
  int imageryTexW = 0;
  int imageryTexH = 0;
  // C4 遮挡策略 B：dem-bias（地球下沉）+ tileset 后绘并启用正常深度。
  std::string occlusionPolicy = "none";
  double occlusionSinkM = 0;
  bool tilesetFused = false;
  size_t tilesetChildren = 0;
  // E6：矢量叠加融合进同一相机相对根节点。
  bool vectorFused = false;
  size_t vectorFeatures = 0;
  size_t vectorLabels = 0;
  std::string vectorPath;
  std::string vectorLayerId = "vector";
  std::string vectorDatasetId;
  std::array<VectorLayerView, 2> vectorViews;
  std::array<vsg::ref_ptr<vsg::Group>, 2> dynamicVectors;
  std::string demPath;
  std::string imageryPath;
  std::string tilesetPath;
  double lonC = 0;
  double latC = 0;
  double eyeHeightM = 1.6e7;
  geo::CameraRelativeOrigin origin{};
  imagery::LonLatBounds imageryBounds{};
  std::shared_ptr<imagery::ImageryEngine> imageryEngine;
  // 在线地球使用的 Cesium Native 瓦片线程。
  std::shared_ptr<geocloud::CesiumGlobe> cesium;
  vsg::ref_ptr<vsg::ubvec4Array2D> imageryTexture;
  // 融合根仍引用挂载 GLB 时，保持 tileset 会话存活。
  std::unique_ptr<tileset::TilesetSession> tilesSession;
  std::unique_ptr<tileset::TilesetSession> tilesSessionB;
  // D1+：用于 geo-pick 的 ECEF AABB（来自 tileset OBB + rootTransform）。
  std::vector<geo::WorldAabb> tilesetPickAabbs;
};

// 图层透明度/顺序变化后重新烘焙 GPU 影像纹理；非 gpu 路径返回 false。
bool rebakeGlobeImageryTexture(GlobeLiveScene& scene);

// 构建整颗椭球地球（相机相对原点）。不读取演示 DEM。
GlobeLiveScene buildGlobeLiveScene();

// 将 tileset tileset 挂到同一 root，变换为 T(-origin)*rootTransform。
// 需要已启动的 TileContentCache（GPU 设备已就绪）。重叠策略：两者皆可见。
bool fuseTilesetIntoGlobeScene(GlobeLiveScene& scene,
                               cache::TileContentCache& cache,
                               const std::string& tilesetJsonPath);

// E6：将 GeoJSON/OGR 矢量（+ 可选标注）挂到 scene.root（在地球/tileset 之后）。
// path 为空 → GEOCLOUD_VECTOR_PATH 或 assets/demo/vectors/demo.geojson。
bool fuseVectorsIntoGlobeScene(GlobeLiveScene& scene, const std::string& vectorPath = {});

// 构建单个矢量 + 标注切换节点（供静态场景预设与运行时动态加载共用）。
vsg::ref_ptr<vsg::Switch> buildVectorOverlaySwitch(const std::string& vectorPath,
                                                   const geo::CameraRelativeOrigin& origin,
                                                   size_t* featureCountOut = nullptr,
                                                   size_t* labelCountOut = nullptr);
