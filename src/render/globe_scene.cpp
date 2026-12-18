#include "globe_scene.h"
#include "../tileset/tileset_relative.h"
#include "../globe/globe_engine.h"
#include "../globe/globe_mesh.h"
#include "../globe/globe_vsg.h"
#include "../imagery/bake_texture.h"
#include "../imagery/imagery_engine.h"
#include "../terrain/terrain_engine.h"
#include "../vector/clamp.h"
#include "../vector/geojson.h"
#include "../vector/label.h"
#include "../vector/label_conflict.h"
#include "../vector/vector_vsg.h"
#if defined(GEOCLOUD_HAS_GDAL) && GEOCLOUD_HAS_GDAL
#include "../vector/ogr_load.h"
#endif
#if defined(GEOCLOUD_HAS_FREETYPE) && GEOCLOUD_HAS_FREETYPE
#include "../vector/font_face.h"
#include "../vector/label_vsg.h"
#endif
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

bool rebakeGlobeImageryTexture(GlobeLiveScene& scene){
  if (!scene.gpuImagery || !scene.imageryEngine || !scene.imageryTexture || !scene.imageryBounds.valid())
    return false;
  const auto baked = imagery::bakeImageryTexture(
    *scene.imageryEngine, scene.imageryBounds, scene.imageryTexW, scene.imageryTexH);
  if (static_cast<int>(baked.width) != scene.imageryTexW || static_cast<int>(baked.height) != scene.imageryTexH)
    return false;
  if (baked.rgba.size() != scene.imageryTexture->dataSize()) return false;
  std::memcpy(scene.imageryTexture->dataPointer(), baked.rgba.data(), baked.rgba.size());
  scene.imageryTexture->dirty();
  return true;
}

GlobeLiveScene buildGlobeLiveScene(){
  GlobeLiveScene out;
  // 整颗椭球。视点在地心，四叉树不会被地平线裁掉背面，轨道旋转时地球仍完整。
  out.lonC = 0.0;
  out.latC = 0.0;
  out.eyeHeightM = 1.6e7;
  std::cout << "[GLOBE LIVE] ellipsoid earth (no demo DEM)\n";

  globe::GlobeView gview;
  gview.eyeEcef = {0.0, 0.0, 0.0};
  gview.heightPx = 720;
  gview.sseThreshold = 2;
  gview.maxLevel = 3;
  gview.maxTiles = 128;
  auto sel = globe::selectGlobeTiles(gview);
  if (sel.visible.empty()) throw std::runtime_error("globe select returned no tiles");
  out.tileCount = sel.visible.size();
  out.visited = static_cast<size_t>(sel.visited);
  out.horizonCulled = sel.horizonCulled;

  out.origin.setFromLonLatHeight({out.lonC, out.latC, 0.0});

  // C4 遮挡 B：下沉地表使共面时 tileset 赢深度。关：GEOCLOUD_OCCLUSION=0|off|none。
  const double defaultSinkM = 0.15;
  auto occlusionOn = []() -> bool {
    if (const char* e = std::getenv("GEOCLOUD_OCCLUSION"); e && *e) {
      const std::string v(e);
      if (v == "0" || v == "off" || v == "false" || v == "none") return false;
      return true;
    }
    return true;
  };
  if (occlusionOn()) {
    out.occlusionPolicy = "dem-bias";
    out.occlusionSinkM = defaultSinkM;
  }

  globe::GlobeMeshOptions meshOpt;
  meshOpt.samplesPerEdge = 9;
  meshOpt.skirt = false;
  meshOpt.occlusionSinkM = out.occlusionSinkM;

  std::vector<globe::GlobeMesh> meshes;
  meshes.reserve(sel.visible.size());
  for (const auto& s : sel.visible) {
    auto m = globe::buildEllipsoidTileMesh(s, out.origin, meshOpt);
    out.triCount += m.indices.size() / 3;
    meshes.push_back(std::move(m));
  }

  out.root = globe::buildGlobeVsgNode(meshes);
  if (!out.root) throw std::runtime_error("buildGlobeVsgNode failed");
  vsg::ComputeBounds bounds;
  out.root->accept(bounds);
  if (!bounds.bounds.valid()) throw std::runtime_error("globe bounds invalid");
  return out;
}

bool fuseTilesetIntoGlobeScene(GlobeLiveScene& scene,
                               cache::TileContentCache& cache,
                               const std::string& tilesetJsonPath){
  namespace fs = std::filesystem;
  if (!scene.root) throw std::runtime_error("fuse: empty globe root");
  if (!fs::exists(tilesetJsonPath)) {
    std::cout << "[GLOBE FUSE] tileset missing: " << tilesetJsonPath << "\n";
    return false;
  }

  // 选择仍在 tileset 局部空间（既有 P1 契约）。
  tileset::ViewParams view;
  view.heightPx = 720;
  view.widthPx = 1280;
  view.vfovDeg = 45;
  view.sseThreshold = 16;
  view.eye = {0, -120, 120};
  view.forward = {0, 1, -0.35};

  // 双保险 LIVE_TILES：两 TilesetSession 共享缓存；各持可变挂载 Group。
  auto sessA = std::make_unique<tileset::TilesetSession>(
    tileset::TilesetSession::create(tilesetJsonPath, cache, "globe-fuse-A", view));
  auto sessB = std::make_unique<tileset::TilesetSession>(
    tileset::TilesetSession::create(tilesetJsonPath, cache, "globe-fuse-B", view));
  sessA->maxLoadsPerRefresh = 8;
  sessB->maxLoadsPerRefresh = 8;
  sessA->refresh();
  sessB->refresh();
  if (sessA->root->children.empty() || sessB->root->children.empty()) {
    std::cout << "[GLOBE FUSE] tileset mounted zero children (A="
              << sessA->root->children.size() << " B=" << sessB->root->children.size() << ")\n";
    return false;
  }

  const auto& st = sessA->tileset;
  vsg::dmat4 relMat = vsg::dmat4(1.0);
  if (st.hasRootTransform) {
    relMat = tileset::tilesetRootToCameraRelative(st.rootTransform, scene.origin.ecef);
    const auto anchor = tileset::tilesetRootEcef(st);
    const double d = tileset::ecefDistance(anchor, scene.origin.ecef);
    std::cout << "[GLOBE FUSE] tileset ECEF anchor dist to camera origin = " << d << " m\n";
  } else {
    std::cout << "[GLOBE FUSE] tileset has no root transform — mounting local as-is\n";
  }

  auto mtA = vsg::MatrixTransform::create();
  mtA->matrix = relMat;
  mtA->addChild(sessA->root);
  auto mtB = vsg::MatrixTransform::create();
  mtB->matrix = relMat;
  mtB->addChild(sessB->root);

  // 仅校验 tileset 子树（地球四叉树可跨 >>100 km）。
  vsg::ComputeBounds tileBounds;
  mtA->accept(tileBounds);
  if (!tileBounds.bounds.valid()) {
    std::cout << "[GLOBE FUSE] tileset bounds invalid after transform\n";
    return false;
  }
  const auto& tb = tileBounds.bounds;
  const double tileExtent = std::max({
    std::fabs(tb.max.x - tb.min.x),
    std::fabs(tb.max.y - tb.min.y),
    std::fabs(tb.max.z - tb.min.z)
  });
  const vsg::dvec3 tileMid = (tb.min + tb.max) * 0.5;
  const double tileMidR = std::sqrt(tileMid.x * tileMid.x + tileMid.y * tileMid.y + tileMid.z * tileMid.z);
  std::cout << "[GLOBE FUSE] tilesetExtent=" << tileExtent << " m midR=" << tileMidR << " m\n";
  // 演示建筑尺度百米级；拒绝行星绝对 ECEF 残留。
  if (tileExtent > 5.0e4 || tileMidR > 5.0e4) {
    std::cout << "[GLOBE FUSE] FAIL tileset not camera-relative (extent/mid too large)\n";
    return false;
  }

  // 遮挡 B：先绘下沉 DEM 地球，再 tileset 正常深度在上。
  // DEM 节点引用共享；仅 tileset Group 按会话。
  auto demGlobe = scene.root;
  auto makeFusedRoot = [&](vsg::ref_ptr<vsg::MatrixTransform> ms) {
    auto demLayer = vsg::Group::create();
    demLayer->setValue("geo.layer", std::string("dem-globe"));
    demLayer->addChild(demGlobe);
    auto photoLayer = vsg::Group::create();
    photoLayer->setValue("geo.layer", std::string("tileset"));
    photoLayer->addChild(ms);
    auto group = vsg::Group::create();
    group->addChild(demLayer);
    group->addChild(photoLayer);
    return group;
  };

  scene.root = makeFusedRoot(mtA);
  scene.rootB = makeFusedRoot(mtB);
  scene.tilesetFused = true;
  scene.tilesetChildren = sessA->root->children.size();
  scene.tilesetPath = tilesetJsonPath;
  // D1+：收集拾取用 ECEF AABB（tileset 局部 OBB × rootTransform）。
  scene.tilesetPickAabbs.clear();
  if (st.hasRootTransform && st.root) {
    std::vector<std::shared_ptr<tileset::TileNode>> stack{st.root};
    while (!stack.empty()) {
      auto n = stack.back();
      stack.pop_back();
      if (!n) continue;
      if (n->bv.valid) {
        auto aabb = geo::tilesetObbToEcefAabb(n->bv.box, st.rootTransform);
        if (aabb.valid) scene.tilesetPickAabbs.push_back(aabb);
      }
      for (auto& c : n->children) stack.push_back(c);
    }
  }
  std::cout << "[GLOBE FUSE] pickAabbs=" << scene.tilesetPickAabbs.size() << "\n";
  scene.tilesSession = std::move(sessA);
  scene.tilesSessionB = std::move(sessB);
  if (scene.occlusionPolicy.empty() || scene.occlusionPolicy == "none") {
    scene.occlusionPolicy = "draw-order"; // 无 DEM 下沉融合（GEOCLOUD_OCCLUSION=off）
  }

  vsg::ComputeBounds bounds;
  scene.root->accept(bounds);
  if (!bounds.bounds.valid()) throw std::runtime_error("fuse: fused bounds invalid");
  std::cout << "[GLOBE FUSE] children=" << scene.tilesetChildren
            << " dualSessions=1"
            << " path=" << tilesetJsonPath
            << " occlusion=" << scene.occlusionPolicy
            << " sinkM=" << scene.occlusionSinkM
            << " order=globe->tileset\n";
  return true;
}

namespace {

std::string findDefaultVectorPath(){
  namespace fs = std::filesystem;
  if (const char* env = std::getenv("GEOCLOUD_VECTOR_PATH"); env && *env && fs::exists(env)) return env;
  const std::vector<fs::path> candidates = {
    fs::current_path() / "assets" / "demo" / "vectors" / "demo.geojson",
  };
  for (const auto& c : candidates) {
    std::error_code ec;
    auto canon = fs::weakly_canonical(c, ec);
    if (!ec && fs::exists(canon)) return canon.string();
  }
  return {};
}

bool isOgrVectorPath(const std::string& path){
  namespace fs = std::filesystem;
  const auto ext = fs::path(path).extension().string();
  std::string e = ext;
  for (char& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return e == ".shp" || e == ".gpkg" || e == ".sqlite" || e == ".tab";
}

} // namespace

vsg::ref_ptr<vsg::Switch> buildVectorOverlaySwitch(const std::string& vectorPath,
                                                   const geo::CameraRelativeOrigin& origin,
                                                   size_t* featureCountOut,
                                                   size_t* labelCountOut) {
  std::string path = vectorPath;
  if (path.empty()) path = findDefaultVectorPath();
  if (path.empty() || !std::filesystem::exists(path)) {
    std::cout << "[GLOBE VECTOR] missing path (set GEOCLOUD_VECTOR_PATH)\n";
    return {};
  }

  vector::GeoJsonLoadResult loaded;
  try {
#if defined(GEOCLOUD_HAS_GDAL) && GEOCLOUD_HAS_GDAL
    if (isOgrVectorPath(path)) loaded = vector::loadOgrVector(path);
    else loaded = vector::loadGeoJsonFile(path);
#else
    if (isOgrVectorPath(path)) {
      std::cout << "[GLOBE VECTOR] OGR path requires GDAL: " << path << "\n";
      return {};
    }
    loaded = vector::loadGeoJsonFile(path);
#endif
  } catch (const std::exception& e) {
    std::cout << "[GLOBE VECTOR] load failed: " << e.what() << "\n";
    return {};
  }
  if (loaded.features.empty()) {
    std::cout << "[GLOBE VECTOR] no features in " << path << "\n";
    return {};
  }

  terrain::TerrainEngine terrain;

  vector::ClampOptions copt;
  auto clamped = vector::clampToTerrain(loaded.features, terrain, copt);
  auto labels = vector::collectLabels(loaded.features);
  vector::clampLabels(labels, terrain, copt.liftM);
  auto resolved = vector::resolveLabelConflicts(labels);

  auto vectorNode = vector::buildVectorVsgNode(clamped.features, origin);
  if (!vectorNode) {
    std::cout << "[GLOBE VECTOR] VSG build failed\n";
    return {};
  }

  auto vecLayer = vsg::Group::create();
  vecLayer->setValue("geo.layer", std::string("vector"));
  vecLayer->addChild(vectorNode);

  vsg::ref_ptr<vsg::Group> labLayer;
  size_t labelCount = 0;
#if defined(GEOCLOUD_HAS_FREETYPE) && GEOCLOUD_HAS_FREETYPE
  try {
    const std::string fontPath = vector::resolveFontPath();
    if (!fontPath.empty() && !resolved.kept.empty()) {
      vector::FontFace font(fontPath, 0, 32);
      auto labelNode = vector::buildLabelBillboards(font, resolved.kept, origin);
      if (labelNode) {
        labLayer = vsg::Group::create();
        labLayer->setValue("geo.layer", std::string("labels"));
        labLayer->addChild(labelNode);
        labelCount = resolved.kept.size();
      }
    }
  } catch (const std::exception& e) {
    std::cout << "[GLOBE VECTOR] labels skipped: " << e.what() << "\n";
  }
#else
  (void)resolved;
#endif

  auto sw = vsg::Switch::create();
  sw->addChild(true, vecLayer);
  if (labLayer) sw->addChild(true, labLayer);
  if (featureCountOut) *featureCountOut = clamped.features.size();
  if (labelCountOut) *labelCountOut = labelCount;
  return sw;
}

bool fuseVectorsIntoGlobeScene(GlobeLiveScene& scene, const std::string& vectorPath){
  if (!scene.root) throw std::runtime_error("fuseVectors: empty globe root");

  std::string path = vectorPath;
  if (path.empty()) path = findDefaultVectorPath();
  size_t featureCount = 0;
  size_t labelCount = 0;
  auto sw = buildVectorOverlaySwitch(path, scene.origin, &featureCount, &labelCount);
  if (!sw) return false;

  // Share immutable geometry, with a separate visibility switch for each view.
  auto wrapWithVector = [&](vsg::ref_ptr<vsg::Node> base, VectorLayerView& view, vsg::ref_ptr<vsg::Switch> viewSwitch) {
    view.node = viewSwitch;
    auto group = vsg::Group::create();
    group->addChild(base);
    group->addChild(view.node);
    return group;
  };
  scene.root = wrapWithVector(scene.root, scene.vectorViews[0], sw);
  if (scene.rootB) {
    auto swB = vsg::Switch::create();
    for (const auto& child : sw->children) swB->addChild(true, child.node);
    scene.rootB = wrapWithVector(scene.rootB, scene.vectorViews[1], swB);
  }
  if (const char* id = std::getenv("GEOCLOUD_VECTOR_LAYER_ID"); id && *id) scene.vectorLayerId = id;
  if (const char* id = std::getenv("GEOCLOUD_VECTOR_DATASET_ID"); id && *id) scene.vectorDatasetId = id;
  scene.vectorFused = true;
  scene.vectorFeatures = featureCount;
  scene.vectorLabels = labelCount;
  scene.vectorPath = path;

  std::cout << "[GLOBE VECTOR] features=" << scene.vectorFeatures
            << " labels=" << scene.vectorLabels
            << " path=" << path
            << " order=...->vector->labels\n";
  return true;
}
