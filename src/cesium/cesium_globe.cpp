#include <deque>
#include "cesium_globe.h"
#include "cesium_gltf_mesh.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(GEOCLOUD_HAS_CESIUM) && GEOCLOUD_HAS_CESIUM
#include <nlohmann/json.hpp>
#include <Cesium3DTiles/BoundingVolume.h>
#include <Cesium3DTilesSelection/EllipsoidTilesetLoader.h>
#include <Cesium3DTilesSelection/IPrepareRendererResources.h>
#include <Cesium3DTilesSelection/Tileset.h>
#include <Cesium3DTilesSelection/TilesetExternals.h>
#include <Cesium3DTilesSelection/TilesetViewGroup.h>
#include <Cesium3DTilesSelection/ViewState.h>
#include <Cesium3DTilesSelection/ViewUpdateResult.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/ITaskProcessor.h>
#include <CesiumCurl/CurlAssetAccessor.h>
#include <CesiumGeospatial/Ellipsoid.h>
#include <CesiumGltf/AccessorView.h>
#include <CesiumGltf/Model.h>
#include <CesiumGltfContent/GltfUtilities.h>
#include <CesiumGltfConverters/registerAllConverterTypes.h>
#include <CesiumImage/ImageAsset.h>
#include <CesiumRasterOverlays/IonRasterOverlay.h>
#include <CesiumRasterOverlays/UrlTemplateRasterOverlay.h>
#include <CesiumUtility/CreditSystem.h>
#include <CesiumUtility/IntrusivePointer.h>
#include <CesiumUtility/Uri.h>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <vsg/all.h>

#include <CesiumImage/Ktx2TranscodeTargets.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#endif

#if !defined(GEOCLOUD_HAS_CESIUM)
#define GEOCLOUD_HAS_CESIUM 0
#endif

namespace geocloud {
namespace {

std::string xyzTemplateForNative(std::string_view source) {
  std::string result;
  while (!source.empty()) {
    const auto start = source.find('{');
    if (start == std::string_view::npos) {
      result.append(source);
      break;
    }
    result.append(source.substr(0, start));
    const auto end = source.find('}', start + 1);
    if (end == std::string_view::npos) throw std::invalid_argument("Invalid GEOCLOUD_IMAGERY_TEMPLATE");
    const auto token = source.substr(start + 1, end - start - 1);
    if (token == "y" || token == "row" || token == "TileRow") result += "{reverseY}";
    else if (token == "reverseY") result += "{y}";
    else if (token == "col" || token == "TileCol") result += "{x}";
    else if (token == "level" || token == "TileMatrix") result += "{z}";
    else if (token == "quadkey" || token == "subdomain" || token == "culture") {
      throw std::invalid_argument("Bing imagery templates require a Cesium ion imagery asset or a provider's XYZ URL");
    } else {
      result.append(source.substr(start, end - start + 1));
    }
    source.remove_prefix(end + 1);
  }
  return result;
}

} // namespace

CesiumGlobe::Options CesiumGlobe::optionsFromEnv(double originX, double originY, double originZ) {
  Options options;
  options.originX = originX;
  options.originY = originY;
  options.originZ = originZ;
  if (const char* url = std::getenv("GEOCLOUD_CESIUM_TILESET")) options.tilesetUrl = url;
  if (const char* token = std::getenv("GEOCLOUD_CESIUM_ION_TOKEN")) options.ionToken = token;
  if (const char* asset = std::getenv("GEOCLOUD_CESIUM_ION_ASSET"))
    options.ionAssetId = std::strtoll(asset, nullptr, 10);
  else if (!options.ionToken.empty())
    options.ionAssetId = 1;
  if (const char* imagery = std::getenv("GEOCLOUD_CESIUM_IMAGERY")) options.imageryUrl = imagery;
  const char* globeTemplate = std::getenv("GEOCLOUD_IMAGERY_TEMPLATE");
  if (options.imageryUrl.empty() && globeTemplate && *globeTemplate) {
    options.imageryUrl = xyzTemplateForNative(globeTemplate);
    if (!std::getenv("GEOCLOUD_CESIUM_ION_ASSET")) options.ionAssetId = 0;
  }
  if (const char* credit = std::getenv("GEOCLOUD_IMAGERY_CREDIT")) options.imageryCredit = credit;
  if (options.imageryUrl.empty() && !options.ionToken.empty()) {
    options.ionImageryAssetId = 2;
    if (const char* asset = std::getenv("GEOCLOUD_CESIUM_ION_IMAGERY")) {
      const auto id = std::strtoll(asset, nullptr, 10);
      if (id > 0) options.ionImageryAssetId = id;
    }
  }
  if (const char* path = std::getenv("GEOCLOUD_TILESET"); path && *path) {
    options.fusedTileset = path;
  } else if (const char* fuse = std::getenv("GEOCLOUD_FUSE_TILESET"); fuse && std::string_view("1yYtT").find(*fuse) != std::string_view::npos) {
    const char* local = std::getenv("GEOCLOUD_DEFAULT_TILESET");
    options.fusedTileset = local && *local ? local : "assets/demo/tileset.json";
  }
  if (const char* sse = std::getenv("GEOCLOUD_CESIUM_SSE"))
    options.maximumScreenSpaceError = std::atof(sse);
  return options;
}

#if !GEOCLOUD_HAS_CESIUM

struct CesiumGlobe::Impl {};

CesiumGlobe::CesiumGlobe(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
CesiumGlobe::~CesiumGlobe() = default;

std::unique_ptr<CesiumGlobe> CesiumGlobe::open(const Options&) {
  throw std::runtime_error("globe-live requires Cesium Native. Run scripts/build_cesium_native.ps1 and reconfigure.");
}

vsg::ref_ptr<vsg::Group> CesiumGlobe::root(int) const { return {}; }
bool CesiumGlobe::hasImagery() const { return false; }
std::string CesiumGlobe::creditMessage() const { return {}; }
std::uint64_t CesiumGlobe::revision(int) const { return 0; }
std::vector<geo::WorldAabb> CesiumGlobe::pickBounds(int) const { return {}; }
std::optional<geo::Ecef> CesiumGlobe::pickSurface(int, const geo::Ecef&, const geo::Ecef&) const { return std::nullopt; }
std::optional<double> CesiumGlobe::sampleTerrainHeight(int, double, double) const { return std::nullopt; }
void CesiumGlobe::setView(int, const CesiumViewPose&) {}
CesiumTilesetState CesiumGlobe::tilesetState(int) const { return {}; }
std::vector<CesiumTilesetState> CesiumGlobe::tilesetStates(int) const { return {}; }
void CesiumGlobe::registerTileset(const CesiumTilesetLayer&) {}
std::string CesiumGlobe::addTileset(int, const std::string&) { return "tileset-unavailable"; }
std::string CesiumGlobe::removeTileset(int, const std::string&) { return "tileset-unavailable"; }
std::string CesiumGlobe::setTilesetHeight(int, const std::string&, double) { return "tileset-unavailable"; }
std::string CesiumGlobe::setTilesetVisible(int, const std::string&, bool) { return "tileset-unavailable"; }
void CesiumGlobe::resetTilesets(int) {}
std::vector<CesiumImageryInfo> CesiumGlobe::imageryLayers() const { return {}; }
std::string CesiumGlobe::addImageryLayer(const std::string&, const std::string&, std::int64_t, const std::string&, float) { return "imagery-unavailable"; }
std::string CesiumGlobe::removeImageryLayer(const std::string&) { return "imagery-unavailable"; }
std::string CesiumGlobe::setImageryAlpha(int, float) { return "imagery-unavailable"; }
std::string CesiumGlobe::setImageryVisible(const std::string&, bool) { return "imagery-unavailable"; }
std::string CesiumGlobe::moveImageryLayer(int, int) { return "imagery-unavailable"; }
std::string CesiumGlobe::setTerrainSource(const std::string&, std::int64_t) { return "terrain-unavailable"; }
CesiumSlotUpdate CesiumGlobe::syncSlot(int, vsg::Viewer&) { return {}; }
void CesiumGlobe::setSharedQueueMutex(std::mutex*) {}
void CesiumGlobe::drainViewer(vsg::Viewer&) {}
void CesiumGlobe::stopCompile() {}

#else

namespace {

std::string tilesetUri(const std::string& source) {
  if (source.find("://") != std::string::npos) return source;
  const auto path = std::filesystem::absolute(std::filesystem::path(source)).u8string();
  return "file://" + CesiumUtility::Uri::nativePathToUriPath(std::string(path.begin(), path.end()));
}

std::string plainCredit(std::string_view html) {
  std::string text;
  while (!html.empty()) {
    const auto tag = html.find('<');
    text.append(html.substr(0, tag));
    if (tag == std::string_view::npos) break;
    const auto end = html.find('>', tag + 1);
    if (end == std::string_view::npos) break;
    html.remove_prefix(end + 1);
  }
  return text;
}

using namespace geocloud::cesium_detail;

class VsgTileRenderer : public Cesium3DTilesSelection::IPrepareRendererResources {
public:
  VsgTileRenderer(double originX, double originY, double originZ)
      : originX_(originX), originY_(originY), originZ_(originZ) {
    surfaceShown_[0].store(true);
    surfaceShown_[1].store(true);
    for (auto& root : runtimeRoots_) root = vsg::Group::create();
    compiler_ = std::thread([this] { compileLoop(); });
  }

  ~VsgTileRenderer() override { stopCompile(); }

  void setSurfaceShown(int slot, bool shown) {
    if (slot < 0 || slot > 1) return;
    if (surfaceShown_[slot].exchange(shown) != shown) ++revisions_[slot];
  }

  CesiumAsync::Future<Cesium3DTilesSelection::TileLoadResultAndRenderResources> prepareInLoadThread(
      const CesiumAsync::AsyncSystem& asyncSystem,
      Cesium3DTilesSelection::TileLoadResult&& tileLoadResult,
      const glm::dmat4& transform,
      const std::any&) override {
    Cesium3DTilesSelection::TileLoadResultAndRenderResources out;
    out.result = std::move(tileLoadResult);
    if (auto* model = std::get_if<CesiumGltf::Model>(&out.result.contentKind)) {
      if (auto mesh = extractMesh(*model, transform, originX_, originY_, originZ_))
        out.pRenderResources = mesh.release();
    }
    return asyncSystem.createResolvedFuture(std::move(out));
  }

  void* prepareInMainThread(Cesium3DTilesSelection::Tile& tile, void* pLoadThreadResult) override {
    std::unique_ptr<CpuMesh> cpu(static_cast<CpuMesh*>(pLoadThreadResult));
    if (!cpu) return nullptr;
    auto node = std::make_shared<TileNode>();
    node->primitives = std::move(cpu->primitives);
    node->xform = vsg::MatrixTransform::create(toVsg(cpu->relative));
    node->base = drawTile(node->primitives, {}, -1, {}, glm::dvec2(1.0), 1.0f, hasActiveImagery_.load());
    node->xform->addChild(node->base);
    const auto box = Cesium3DTiles::getOrientedBoundingBoxFromBoundingVolume(tile.getBoundingVolume()).toAxisAligned();
    node->bounds = {{box.minimumX, box.minimumY, box.minimumZ}, {box.maximumX, box.maximumY, box.maximumZ}, true};

    std::lock_guard<std::mutex> lock(mu_);
    live_[&tile] = node;
    return node.get();
  }

  void free(Cesium3DTilesSelection::Tile& tile, void* pLoadThreadResult, void*) noexcept override {
    delete static_cast<CpuMesh*>(pLoadThreadResult);
    std::lock_guard<std::mutex> lock(mu_);
    live_.erase(&tile);
  }

  void* prepareRasterInLoadThread(CesiumImage::ImageAsset& image, const std::any&) override {
    auto texture = toImageData(image);
    return texture ? new ImageData(std::move(texture)) : nullptr;
  }

  void* prepareRasterInMainThread(CesiumRasterOverlays::RasterOverlayTile&, void* pLoadThreadResult) override {
    return pLoadThreadResult;
  }

  void freeRaster(const CesiumRasterOverlays::RasterOverlayTile&, void* pLoadThreadResult,
                  void* pMainThreadResult) noexcept override {
    delete static_cast<ImageData*>(pMainThreadResult ? pMainThreadResult : pLoadThreadResult);
  }

  void attachRasterInMainThread(const Cesium3DTilesSelection::Tile& tile, int32_t overlayTextureCoordinateID,
                                const CesiumRasterOverlays::RasterOverlayTile& raster, void* pMainThreadRendererResources,
                                const glm::dvec2& translation, const glm::dvec2& scale) override {
    auto* holder = static_cast<ImageData*>(pMainThreadRendererResources);
    if (!holder || !*holder) return;
    std::shared_ptr<TileNode> node;
    {
      std::lock_guard<std::mutex> lock(mu_);
      const auto found = live_.find(&tile);
      if (found == live_.end()) return;
      node = found->second;
      node->imageryTile = &raster;
      node->rasterImage = *holder;
      node->rasterCoordId = overlayTextureCoordinateID;
      node->rasterTranslation = translation;
      node->rasterScale = scale;
    }
    const float alpha = imageryAlpha_.load();
    replaceDrawable(*node, drawTile(node->primitives, *holder, overlayTextureCoordinateID, translation, scale, alpha));
    if (!onlineImageryLogged_) {
      onlineImageryLogged_ = true;
      std::cout << "[CESIUM] first online imagery tile attached\n";
    }
  }

  void setHasActiveImagery(bool active) {
    hasActiveImagery_.store(active);
  }

  void setImageryAlpha(float alpha) {
    const float clamped = std::clamp(alpha, 0.0f, 1.0f);
    if (std::abs(imageryAlpha_.exchange(clamped) - clamped) < 1e-4f) return;
    std::vector<std::shared_ptr<TileNode>> snapshot;
    {
      std::lock_guard<std::mutex> lock(mu_);
      for (const auto& [_, node] : live_) {
        if (node && node->rasterImage) snapshot.push_back(node);
      }
    }
    for (const auto& node : snapshot) {
      replaceDrawable(*node, drawTile(node->primitives, node->rasterImage, node->rasterCoordId,
                                      node->rasterTranslation, node->rasterScale, clamped));
    }
  }

  void detachRasterInMainThread(const Cesium3DTilesSelection::Tile& tile, int32_t,
                                const CesiumRasterOverlays::RasterOverlayTile& raster, void*) noexcept override {
    std::shared_ptr<TileNode> node;
    {
      std::lock_guard<std::mutex> lock(mu_);
      const auto found = live_.find(&tile);
      if (found == live_.end()) return;
      node = found->second;
    }
    if (node->imageryTile != &raster) return;
    node->imageryTile = nullptr;
    node->rasterImage = {};
    replaceDrawable(*node, node->base);
  }

  struct RuntimeDraw {
    const Cesium3DTilesSelection::ViewUpdateResult* result = nullptr;
    glm::dvec3 offset{0.0};
  };

  void publish(int slot, const Cesium3DTilesSelection::ViewUpdateResult& result,
               const Cesium3DTilesSelection::ViewUpdateResult* fusedResult, bool pickMain,
               const std::vector<RuntimeDraw>& runtime) {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<std::shared_ptr<TileNode>> nodes;
    std::vector<glm::dvec3> offsets;
    const auto append = [&](const Cesium3DTilesSelection::ViewUpdateResult& view, const glm::dvec3& off) {
      for (const auto& tile : view.tilesToRenderThisFrame) {
        const auto found = live_.find(tile.get());
        if (found == live_.end()) continue;
        nodes.push_back(found->second);
        offsets.push_back(off);
      }
    };
    append(result, {});
    const size_t pickFrom = pickMain ? 0 : nodes.size();
    if (fusedResult) append(*fusedResult, {});
    const size_t runtimeFrom = nodes.size();
    for (const auto& draw : runtime) {
      if (draw.result) append(*draw.result, draw.offset);
    }
    if (nodes != published_[slot] || pickFrom != pickFrom_[slot] ||
        runtimeFrom != runtimeFrom_[slot] || offsets != nodeOffsets_[slot]) {
      published_[slot] = std::move(nodes);
      pickFrom_[slot] = pickFrom;
      runtimeFrom_[slot] = runtimeFrom;
      nodeOffsets_[slot] = std::move(offsets);
      ++revisions_[slot];
    }
  }

  std::uint64_t revision(int slot) const { return revisions_[slot].load(); }

  std::vector<geo::WorldAabb> pickBounds(int slot) {
    std::lock_guard<std::mutex> lock(mu_);
    return mountedPickBounds_[slot];
  }

  std::optional<geo::Ecef> raycastSlot(int slot, const geo::Ecef& rayOrigin,
                                       const geo::Ecef& rayDir, bool baseTerrainOnly) {
    if (slot < 0 || slot > 1) return std::nullopt;
    const geo::PickRay ray{rayOrigin, geo::normalizeEcef(rayDir)};
    struct Candidate {
      std::shared_ptr<TileNode> node;
      glm::dvec3 offset{0.0};
    };
    std::vector<Candidate> candidates;
    {
      std::lock_guard<std::mutex> lock(mu_);
      const auto& nodes = published_[slot];
      const size_t limit = baseTerrainOnly ? std::min(runtimeFrom_[slot], nodes.size()) : nodes.size();
      const bool showSurface = surfaceShown_[slot].load();
      const auto& nodeOffsets = nodeOffsets_[slot];
      for (size_t i = 0; i < limit; ++i) {
        if (!showSurface && !baseTerrainOnly && i < runtimeFrom_[slot]) continue;
        const auto& node = nodes[i];
        if (!node || !node->xform) continue;
        const glm::dvec3 off = i < nodeOffsets.size() ? nodeOffsets[i] : glm::dvec3(0.0);
        auto box = node->bounds;
        if (i >= runtimeFrom_[slot]) {
          box.min = {box.min.x + off.x, box.min.y + off.y, box.min.z + off.z};
          box.max = {box.max.x + off.x, box.max.y + off.y, box.max.z + off.z};
        }
        if (geo::intersectAabbT(ray, box)) {
          candidates.push_back({node, off});
        }
      }
    }
    if (candidates.empty()) return std::nullopt;

    double bestT = std::numeric_limits<double>::infinity();
    for (const auto& cand : candidates) {
      const auto& tileMat = cand.node->xform->matrix;
      const auto tileInvM = vsg::inverse(tileMat);
      const vsg::dvec3 relOrigin(
          ray.origin.x - originX_ - cand.offset.x,
          ray.origin.y - originY_ - cand.offset.y,
          ray.origin.z - originZ_ - cand.offset.z);
      const vsg::dvec3 relDir(ray.dir.x, ray.dir.y, ray.dir.z);
      const vsg::dvec3 tileLocalOrigin = tileInvM * relOrigin;
      const vsg::dvec3 tileLocalDir = tileInvM * (relOrigin + relDir) - tileLocalOrigin;

      for (const auto& prim : cand.node->primitives) {
        if (!prim.positions || !prim.indices) continue;
        vsg::dvec3 localOrigin = tileLocalOrigin;
        vsg::dvec3 localDir = tileLocalDir;
        if (prim.nodeWorld != glm::dmat4(1.0)) {
          const auto primInvM = vsg::inverse(tileMat * toVsg(prim.nodeWorld));
          localOrigin = primInvM * relOrigin;
          localDir = primInvM * (relOrigin + relDir) - localOrigin;
        }
        if (vsg::length2(localDir) < 1e-18) continue;
        const auto& pos = *prim.positions;
        const auto& idx = *prim.indices;
        const size_t vCount = pos.size();
        const size_t triCount = idx.size() / 3;
        for (size_t t = 0; t < triCount; ++t) {
          const auto i0 = idx[t * 3 + 0];
          const auto i1 = idx[t * 3 + 1];
          const auto i2 = idx[t * 3 + 2];
          if (i0 >= vCount || i1 >= vCount || i2 >= vCount) continue;
          const vsg::dvec3 v0(pos[i0]);
          const vsg::dvec3 v1(pos[i1]);
          const vsg::dvec3 v2(pos[i2]);
          const vsg::dvec3 e1 = v1 - v0;
          const vsg::dvec3 e2 = v2 - v0;
          const vsg::dvec3 h = vsg::cross(localDir, e2);
          const double det = vsg::dot(e1, h);
          if (std::abs(det) < 1e-12) continue;
          const double invDet = 1.0 / det;
          const vsg::dvec3 s = localOrigin - v0;
          const double u = invDet * vsg::dot(s, h);
          if (u < -1e-5 || u > 1.0 + 1e-5) continue;
          const vsg::dvec3 q = vsg::cross(s, e1);
          const double v = invDet * vsg::dot(localDir, q);
          if (v < -1e-5 || u + v > 1.0 + 1e-5) continue;
          const double hitT = invDet * vsg::dot(e2, q);
          if (hitT > 1e-3 && hitT < bestT) bestT = hitT;
        }
      }
    }
    if (!std::isfinite(bestT)) return std::nullopt;
    return geo::Ecef{
        ray.origin.x + ray.dir.x * bestT,
        ray.origin.y + ray.dir.y * bestT,
        ray.origin.z + ray.dir.z * bestT};
  }

  CesiumSlotUpdate syncSlot(int slot, vsg::Group& group, vsg::Viewer& viewer) {
    releaseRetired(slot);
    CesiumSlotUpdate update;
    if (const auto applied = takeReady(slot, group, viewer)) update.compiledNodes = applied->compiledNodes;
    if (isCompiling(slot)) return {mountedRevisions_[slot], update.compiledNodes};
    if (revision(slot) == mountedRevisions_[slot] || revision(slot) == failedRevision_[slot]) {
      return {mountedRevisions_[slot], update.compiledNodes};
    }
    const bool showSurface = surfaceShown_[slot].load();
    vsg::Group::Children children;
    std::vector<vsg::Group::Children> overlaySpans;
    std::vector<glm::dvec3> spanOffsets;
    std::vector<geo::WorldAabb> bounds;
    {
      std::lock_guard<std::mutex> lock(mu_);
      update.revision = revision(slot);
      const auto& nodes = published_[slot];
      const auto runtimeFrom = runtimeFrom_[slot];
      const auto& nodeOffsets = nodeOffsets_[slot];
      children.reserve(runtimeFrom + 1);
      bounds.reserve(nodes.size() - pickFrom_[slot]);
      for (size_t i = 0; i < nodes.size(); ++i) {
        const bool runtime = i >= runtimeFrom;
        const glm::dvec3 off = i < nodeOffsets.size() ? nodeOffsets[i] : glm::dvec3(0.0);
        if (!runtime) {
          if (showSurface) children.push_back(nodes[i]->xform);
        } else if (overlaySpans.empty() || spanOffsets.back() != off) {
          overlaySpans.push_back({nodes[i]->xform});
          spanOffsets.push_back(off);
        } else {
          overlaySpans.back().push_back(nodes[i]->xform);
        }
        if (i < pickFrom_[slot] || (!showSurface && !runtime)) continue;
        auto bound = nodes[i]->bounds;
        if (runtime) {
          bound.min = {bound.min.x + off.x, bound.min.y + off.y, bound.min.z + off.z};
          bound.max = {bound.max.x + off.x, bound.max.y + off.y, bound.max.z + off.z};
        }
        bounds.push_back(bound);
      }
    }

    auto& runtimeRoot = *runtimeRoots_[slot];
    std::vector<SpanMount> mounts;
    mounts.reserve(overlaySpans.size());
    for (size_t i = 0; i < overlaySpans.size(); ++i) {
      SpanMount mount;
      if (i < runtimeRoot.children.size()) mount.xform = runtimeRoot.children[i].cast<vsg::MatrixTransform>();
      if (!mount.xform) mount.xform = vsg::MatrixTransform::create();
      mount.children = overlaySpans[i];
      mount.matrix = vsg::translate(spanOffsets[i].x, spanOffsets[i].y, spanOffsets[i].z);
      mounts.push_back(std::move(mount));
    }
    bool runtimeChanged = mounts.size() != runtimeRoot.children.size();
    if (!runtimeChanged) {
      for (size_t i = 0; i < mounts.size(); ++i) {
        const auto* current = runtimeRoot.children[i]->cast<vsg::MatrixTransform>();
        if (!current || current != mounts[i].xform.get() || current->children != mounts[i].children ||
            current->matrix != mounts[i].matrix) {
          runtimeChanged = true;
          break;
        }
      }
    }
    vsg::Group::Children overlays;
    overlays.reserve(mounts.size());
    for (const auto& mount : mounts) overlays.push_back(mount.xform);
    if (!overlays.empty()) children.push_back(runtimeRoots_[slot]);
    if (children != group.children || runtimeChanged) {
      std::unordered_set<const vsg::Node*> outgoing;
      for (const auto& child : group.children)
        if (child.get() != &runtimeRoot) outgoing.insert(child.get());
      for (const auto& child : runtimeRoot.children) {
        outgoing.insert(child.get());
        if (const auto* current = child->cast<vsg::MatrixTransform>())
          for (const auto& tile : current->children) outgoing.insert(tile.get());
      }
      auto additions = vsg::Group::create();
      for (const auto& child : children) {
        if (child.get() != &runtimeRoot && outgoing.erase(child.get()) == 0) additions->addChild(child);
      }
      for (const auto& span : overlaySpans) {
        for (const auto& tile : span)
          if (outgoing.erase(tile.get()) == 0) additions->addChild(tile);
      }
      for (const auto& child : overlays) {
        if (outgoing.erase(child.get()) == 0) additions->addChild(child);
      }
      if (!additions->children.empty()) {
        // 上传留给编译线程。这一帧继续画已经挂上的模型。
        queueCompile(slot, viewer, additions, std::move(children), std::move(overlays),
                     std::move(mounts), std::move(bounds), update.revision);
        return {mountedRevisions_[slot], update.compiledNodes};
      } else {
        retireSnapshot(slot, group, runtimeRoot, viewer);
        for (auto& mount : mounts) {
          mount.xform->matrix = mount.matrix;
          mount.xform->children = std::move(mount.children);
        }
        runtimeRoot.children = std::move(overlays);
        group.children = std::move(children);
      }
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      mountedPickBounds_[slot] = std::move(bounds);
    }
    mountedRevisions_[slot] = update.revision;
    return update;
  }

  void setSharedQueueMutex(std::mutex* mutex) {
    sharedQueue_.store(mutex, std::memory_order_release);
  }

  void drainViewer(vsg::Viewer& viewer);
  void stopCompile();

private:
  void replaceDrawable(TileNode& node, vsg::ref_ptr<vsg::Group> draw) {
    std::lock_guard<std::mutex> lock(mu_);
    // Publish a new subtree so each viewer keeps its last compiled version until it syncs.
    auto replacement = vsg::MatrixTransform::create(node.xform->matrix);
    replacement->addChild(std::move(draw));
    node.xform = std::move(replacement);
    for (size_t slot = 0; slot < published_.size(); ++slot) {
      const auto& visible = published_[slot];
      if (std::none_of(visible.begin(), visible.end(),
                       [&node](const auto& visibleNode) { return visibleNode.get() == &node; })) continue;
      ++revisions_[slot];
    }
  }

  double originX_ = 0;
  double originY_ = 0;
  double originZ_ = 0;
  std::mutex mu_;
  std::unordered_map<const Cesium3DTilesSelection::Tile*, std::shared_ptr<TileNode>> live_;
  std::array<std::vector<std::shared_ptr<TileNode>>, 2> published_{};
  std::array<size_t, 2> pickFrom_{};
  std::array<size_t, 2> runtimeFrom_{};
  std::array<std::vector<glm::dvec3>, 2> nodeOffsets_{};
  std::array<vsg::ref_ptr<vsg::Group>, 2> runtimeRoots_;
  std::array<std::uint64_t, 2> mountedRevisions_{};
  std::array<std::vector<geo::WorldAabb>, 2> mountedPickBounds_{};
  std::array<std::atomic<std::uint64_t>, 2> revisions_{};
  std::atomic<float> imageryAlpha_{1.0f};
  std::atomic<bool> hasActiveImagery_{false};
  std::atomic<bool> surfaceShown_[2];
  bool onlineImageryLogged_ = false;

  struct SpanMount {
    vsg::ref_ptr<vsg::MatrixTransform> xform;
    vsg::Group::Children children;
    vsg::dmat4 matrix;
  };
  struct Retired {
    std::vector<vsg::ref_ptr<vsg::Node>> nodes;
    std::vector<vsg::ref_ptr<vsg::Fence>> fences;
  };
  struct SlotCompile {
    int phase = 0;
    vsg::Viewer* viewer = nullptr;
    vsg::ref_ptr<vsg::Group> additions;
    vsg::Group::Children children;
    vsg::Group::Children overlays;
    std::vector<SpanMount> mounts;
    std::vector<geo::WorldAabb> bounds;
    std::uint64_t revision = 0;
    vsg::CompileResult compiled;
    bool hasCompiled = false;
    std::size_t compiledNodes = 0;
    std::string error;
  };

  void releaseRetired(int slot) {
    auto& list = retired_[slot];
    std::vector<Retired> keep;
    keep.reserve(list.size());
    for (auto& batch : list) {
      bool pending = false;
      for (const auto& fence : batch.fences) {
        if (fence && fence->hasDependencies() && fence->wait(0) != VK_SUCCESS) {
          pending = true;
          break;
        }
      }
      if (pending) keep.push_back(std::move(batch));
    }
    list.swap(keep);
  }

  void retireSnapshot(int slot, vsg::Group& group, vsg::Group& runtimeRoot, vsg::Viewer& viewer) {
    Retired batch;
    for (const auto& child : group.children) batch.nodes.push_back(child);
    for (const auto& child : runtimeRoot.children) {
      batch.nodes.push_back(child);
      if (const auto* current = child->cast<vsg::MatrixTransform>()) {
        for (const auto& tile : current->children) batch.nodes.push_back(tile);
      }
    }
    for (const auto& task : viewer.recordAndSubmitTasks) {
      if (const auto fence = task->fence()) batch.fences.push_back(fence);
    }
    if (!batch.nodes.empty()) retired_[slot].push_back(std::move(batch));
  }

  bool isCompiling(int slot) {
    std::lock_guard<std::mutex> lock(jobMu_);
    const int phase = compileSlots_[slot].phase;
    return phase == 1 || phase == 4;
  }

  std::optional<CesiumSlotUpdate> takeReady(int slot, vsg::Group& group, vsg::Viewer& viewer) {
    vsg::CompileResult compiled;
    bool hasCompiled = false;
    std::size_t count = 0;
    std::uint64_t revision = 0;
    {
      std::lock_guard<std::mutex> lock(jobMu_);
      auto& job = compileSlots_[slot];
      if (job.viewer && job.viewer != &viewer) return std::nullopt;
      if (job.phase == 3) {
        if (!job.error.empty()) std::cout << "[CESIUM] tile compile failed: " << job.error << "\n";
        failedRevision_[slot] = job.revision;
        job = {};
        return std::nullopt;
      }
      if (job.phase != 2) return std::nullopt;
      compiled = std::move(job.compiled);
      hasCompiled = job.hasCompiled;
      count = job.compiledNodes;
      revision = job.revision;
      job.phase = 4;
    }
    try {
      if (hasCompiled) {
        if (!compiled) throw std::runtime_error(std::string("VSG tile compile: ") + compiled.message);
        vsg::updateViewer(viewer, compiled);
      }
    } catch (...) {
      std::lock_guard<std::mutex> lock(jobMu_);
      failedRevision_[slot] = revision;
      compileSlots_[slot] = {};
      throw;
    }
    {
      std::lock_guard<std::mutex> lock(jobMu_);
      auto& job = compileSlots_[slot];
      retireSnapshot(slot, group, *runtimeRoots_[slot], viewer);
      for (auto& mount : job.mounts) {
        mount.xform->matrix = mount.matrix;
        mount.xform->children = std::move(mount.children);
      }
      runtimeRoots_[slot]->children = std::move(job.overlays);
      group.children = std::move(job.children);
      {
        std::lock_guard<std::mutex> sceneLock(mu_);
        mountedPickBounds_[slot] = std::move(job.bounds);
      }
      mountedRevisions_[slot] = revision;
      failedRevision_[slot] = 0;
      job = {};
    }
    return CesiumSlotUpdate{revision, count};
  }

  void queueCompile(int slot, vsg::Viewer& viewer, vsg::ref_ptr<vsg::Group> additions,
                    vsg::Group::Children children, vsg::Group::Children overlays,
                    std::vector<SpanMount> mounts, std::vector<geo::WorldAabb> bounds,
                    std::uint64_t revision) {
    {
      std::lock_guard<std::mutex> lock(jobMu_);
      auto& job = compileSlots_[slot];
      if (job.phase == 1 || job.phase == 2 || job.phase == 4) return;
      job = {};
      job.phase = 1;
      job.viewer = &viewer;
      job.additions = std::move(additions);
      job.children = std::move(children);
      job.overlays = std::move(overlays);
      job.mounts = std::move(mounts);
      job.bounds = std::move(bounds);
      job.revision = revision;
      jobs_.push_back(slot);
    }
    jobCv_.notify_one();
  }

  void failSlotLocked(int slot) {
    auto& job = compileSlots_[slot];
    if (job.phase == 1) {
      job.error.clear();
      job.phase = 0;
      job.additions = {};
      job.children.clear();
      job.overlays.clear();
      job.mounts.clear();
      job.bounds.clear();
    }
  }

  void compileLoop() {
    for (;;) {
      int slot = -1;
      {
        std::unique_lock<std::mutex> lock(jobMu_);
        jobCv_.wait(lock, [this] { return stopCompile_.load() || !jobs_.empty(); });
        if (stopCompile_.load()) {
          for (const int pending : jobs_) failSlotLocked(pending);
          jobs_.clear();
          return;
        }
        slot = jobs_.front();
        jobs_.pop_front();
      }
      runCompile(slot);
    }
  }

  void runCompile(int slot) {
    vsg::Viewer* viewer = nullptr;
    vsg::ref_ptr<vsg::Group> additions;
    {
      std::lock_guard<std::mutex> lock(jobMu_);
      viewer = compileSlots_[slot].viewer;
      additions = compileSlots_[slot].additions;
    }
    std::unique_lock<std::mutex> queueLock;
    if (auto* mutex = sharedQueue_.load(std::memory_order_acquire)) {
      queueLock = std::unique_lock<std::mutex>(*mutex, std::defer_lock);
      while (!queueLock.try_lock()) {
        if (stopCompile_.load()) {
          std::lock_guard<std::mutex> lock(jobMu_);
          failSlotLocked(slot);
          return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    vsg::CompileResult compiled;
    std::string error;
    bool ok = true;
    std::size_t count = 0;
    try {
      if (additions && !additions->children.empty()) {
        if (!viewer || !viewer->compileManager) {
          throw std::runtime_error("VSG tile compile manager is missing");
        }
        compiled = viewer->compileManager->compile(additions);
        if (!compiled) throw std::runtime_error(std::string("VSG tile compile: ") + compiled.message);
        count = additions->children.size();
      }
    } catch (const std::exception& ex) {
      ok = false;
      error = ex.what();
    }
    {
      std::lock_guard<std::mutex> lock(jobMu_);
      auto& job = compileSlots_[slot];
      if (job.phase != 1) return;
      if (ok) {
        job.compiled = std::move(compiled);
        job.hasCompiled = count > 0;
        job.compiledNodes = count;
        job.phase = 2;
      } else {
        job.error = std::move(error);
        job.phase = 3;
      }
    }
    jobCv_.notify_all();
  }

  void flushReady() {
    for (int slot = 0; slot < 2; ++slot) {
      vsg::Viewer* viewer = nullptr;
      vsg::CompileResult compiled;
      bool hasCompiled = false;
      {
        std::lock_guard<std::mutex> lock(jobMu_);
        auto& job = compileSlots_[slot];
        if (job.phase != 2 || !job.viewer) {
          job = {};
          continue;
        }
        viewer = job.viewer;
        compiled = std::move(job.compiled);
        hasCompiled = job.hasCompiled;
        job = {};
      }
      if (!hasCompiled || !viewer) continue;
      try {
        if (compiled) vsg::updateViewer(*viewer, compiled);
      } catch (const std::exception& ex) {
        std::cout << "[CESIUM] tile compile flush failed: " << ex.what() << "\n";
      }
    }
  }

  std::atomic<std::mutex*> sharedQueue_{nullptr};
  std::mutex jobMu_;
  std::mutex joinMu_;
  std::condition_variable jobCv_;
  std::deque<int> jobs_;
  std::array<SlotCompile, 2> compileSlots_{};
  std::array<std::vector<Retired>, 2> retired_{};
  std::array<std::uint64_t, 2> failedRevision_{};
  std::atomic<bool> stopCompile_{false};
  std::thread compiler_;
};

void VsgTileRenderer::drainViewer(vsg::Viewer& viewer) {
  std::unique_lock<std::mutex> lock(jobMu_);
  jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(), [&](int slot) {
    auto& job = compileSlots_[slot];
    if (job.viewer == &viewer && job.phase == 1) {
      job = {};
      return true;
    }
    return false;
  }), jobs_.end());
  for (int slot = 0; slot < 2; ++slot) {
    jobCv_.wait(lock, [&] {
      const auto& job = compileSlots_[slot];
      return job.viewer != &viewer || (job.phase != 1 && job.phase != 4);
    });
  }
  for (int slot = 0; slot < 2; ++slot) {
    auto& job = compileSlots_[slot];
    if (job.phase != 2 || job.viewer != &viewer) continue;
    auto compiled = std::move(job.compiled);
    const bool hasCompiled = job.hasCompiled;
    job = {};
    lock.unlock();
    if (hasCompiled) {
      try {
        if (compiled) vsg::updateViewer(viewer, compiled);
      } catch (const std::exception& ex) {
        std::cout << "[CESIUM] tile compile drain failed: " << ex.what() << "\n";
      }
    }
    lock.lock();
  }
}

void VsgTileRenderer::stopCompile() {
  stopCompile_.store(true);
  jobCv_.notify_all();
  std::lock_guard<std::mutex> joinLock(joinMu_);
  if (compiler_.joinable()) compiler_.join();
  flushReady();
}

class ThreadPoolTaskProcessor : public CesiumAsync::ITaskProcessor {
public:
  ThreadPoolTaskProcessor() {
    const unsigned n = std::max(2u, std::thread::hardware_concurrency());
    for (unsigned i = 0; i < n; ++i) {
      workers_.emplace_back([this] {
        for (;;) {
          std::function<void()> job;
          {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
            if (stop_ && jobs_.empty()) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
          }
          try {
            job();
          } catch (const std::exception& ex) {
            std::cout << "[CESIUM] task " << ex.what() << "\n";
          }
        }
      });
    }
  }

  ~ThreadPoolTaskProcessor() override {
    {
      std::lock_guard<std::mutex> lock(mu_);
      stop_ = true;
    }
    cv_.notify_all();
    for (auto& worker : workers_)
      if (worker.joinable()) worker.join();
  }

  void startTask(std::function<void()> f) override {
    {
      std::lock_guard<std::mutex> lock(mu_);
      jobs_.push_back(std::move(f));
    }
    cv_.notify_one();
  }

private:
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::function<void()>> jobs_;
  std::vector<std::thread> workers_;
  bool stop_ = false;
};

glm::dvec3 normalizedOr(glm::dvec3 v, const glm::dvec3& fallback) {
  const double len = glm::length(v);
  if (len < 1e-8) return fallback;
  return v / len;
}

} // namespace

struct CesiumGlobe::Impl {
  CesiumGlobe::Options options;
  std::mutex tilesetsMu;
  std::array<std::vector<CesiumTilesetState>, 2> tilesets;
  std::array<std::uint64_t, 2> nextGeneration{};

  mutable std::mutex layersMu;
  std::deque<CesiumTilesetLayer> registeredLayers;

  const CesiumTilesetLayer* findLayer(const std::string& id) const {
    std::lock_guard<std::mutex> lock(layersMu);
    for (auto it = registeredLayers.rbegin(); it != registeredLayers.rend(); ++it)
      if (it->id == id) return &*it;
    const auto& layers = options.runtimeTilesets;
    const auto found = std::find_if(layers.begin(), layers.end(), [&](const auto& layer) { return layer.id == id; });
    return found == layers.end() ? nullptr : &*found;
  }

  void resetTileset(int slot) {
    tilesets[slot].clear();
  }

  void finishTilesetLoad(int slot, std::uint64_t generation, std::string error,
                         bool hasBounds = false,
                         std::array<double, 3> centerEcef = {},
                         double radiusM = 0.0) {
    std::lock_guard<std::mutex> lock(tilesetsMu);
    const auto it = std::find_if(tilesets[slot].begin(), tilesets[slot].end(), [&](const CesiumTilesetState& state) {
      return state.generation == generation;
    });
    if (it == tilesets[slot].end() || it->phase == CesiumTilesetPhase::Absent ||
        (error.empty() && it->phase != CesiumTilesetPhase::Loading)) return;
    it->phase = error.empty() ? CesiumTilesetPhase::Ready : CesiumTilesetPhase::Failed;
    it->error = std::move(error);
    if (it->phase == CesiumTilesetPhase::Ready && hasBounds) {
      it->hasBounds = true;
      it->centerEcef = centerEcef;
      it->radiusM = radiusM;
    }
  }

  std::shared_ptr<VsgTileRenderer> renderer;
  std::array<vsg::ref_ptr<vsg::Group>, 2> roots;
  std::array<CesiumViewPose, 2> poses{};
  std::mutex poseMu;
  mutable std::mutex stateMu;
  std::vector<CesiumImageryInfo> imageryInfos;
  bool imageryDirty = false;
  bool terrainDirty = false;
  std::string pendingTerrainUrl;
  std::int64_t pendingTerrainAssetId = 0;
  std::mutex creditMu;
  std::string creditMessage;
  std::atomic<bool> stop{false};
  std::mutex wakeMu;
  std::condition_variable wakeCv;
  std::thread thread;
};

CesiumGlobe::CesiumGlobe(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

CesiumGlobe::~CesiumGlobe() {
  if (!impl_) return;
  impl_->stop.store(true);
  impl_->wakeCv.notify_all();
  if (impl_->thread.joinable()) impl_->thread.join();
}

std::unique_ptr<CesiumGlobe> CesiumGlobe::open(const Options& options) {
  static std::once_flag converters;
  std::call_once(converters, CesiumGltfConverters::registerAllConverterTypes);
  auto impl = std::make_unique<Impl>();
  impl->options = options;
  if (!options.imageryUrl.empty() || options.ionImageryAssetId > 0) {
    impl->imageryInfos.push_back(CesiumImageryInfo{
        "base",
        options.imageryUrl,
        options.ionImageryAssetId > 0 ? options.ionImageryAssetId : 0,
        options.imageryCredit,
        1.0f,
        true});
    impl->imageryDirty = true;
  }
  impl->renderer = std::make_shared<VsgTileRenderer>(options.originX, options.originY, options.originZ);
  impl->renderer->setHasActiveImagery(!impl->imageryInfos.empty());
  for (auto& root : impl->roots) root = vsg::Group::create();
  Impl* raw = impl.get();
  raw->thread = std::thread([raw] {
    try {
      auto tasks = std::make_shared<ThreadPoolTaskProcessor>();
      auto accessor = std::make_shared<CesiumCurl::CurlAssetAccessor>(CesiumCurl::CurlAssetAccessorOptions{});
      auto credits = std::make_shared<CesiumUtility::CreditSystem>();
      CesiumAsync::AsyncSystem asyncSystem(tasks);
      Cesium3DTilesSelection::TilesetExternals externals{
          accessor, raw->renderer, asyncSystem, credits};
      // 与 CesiumJS 一致：子瓦片未就绪时继续画父瓦片。REPLACE 数据集在放大时
      // 否则会立刻卸掉当前层级，画面变成空白，直到缩回父瓦片的误差范围。
      Cesium3DTilesSelection::TilesetOptions tilesetOptions;
      tilesetOptions.forbidHoles = true;
      tilesetOptions.maximumScreenSpaceError = raw->options.maximumScreenSpaceError;
      tilesetOptions.maximumCachedBytes = 256LL * 1024 * 1024;
      tilesetOptions.preloadAncestors = true;
      tilesetOptions.preloadSiblings = true;
      tilesetOptions.enableLodTransitionPeriod = false;
      CesiumImage::SupportedGpuCompressedPixelFormats gpuFormats;
      gpuFormats.BC7_RGBA = true;
      tilesetOptions.contentOptions.ktx2TranscodeTargets =
          CesiumImage::Ktx2TranscodeTargets(gpuFormats, true);
      std::cout << "[CESIUM] KTX2 textures stay BC7" << std::endl;

      // 地球主地形/椭球开启 forbidHoles = true 与更大缓存（512 MB）：
      // 对齐 CesiumJS 原子替换策略，子瓦片未全部就绪前始终保留粗级别父瓦片，避免视野内出现黑洞/空白。
      Cesium3DTilesSelection::TilesetOptions globeTilesetOptions = tilesetOptions;
      globeTilesetOptions.forbidHoles = true;
      globeTilesetOptions.maximumCachedBytes = 512LL * 1024 * 1024;
      globeTilesetOptions.loadingDescendantLimit = 20;

      std::unique_ptr<Cesium3DTilesSelection::Tileset> tileset;
      std::unique_ptr<Cesium3DTilesSelection::Tileset> fallback;
      bool hasIonTerrain = false;
      bool mainIsEllipsoid = true;
      bool pickMain = false;

      const auto buildTerrainTileset = [&] {
        fallback.reset();
        tileset.reset();
        hasIonTerrain = raw->options.ionAssetId > 0 && !raw->options.ionToken.empty();
        mainIsEllipsoid = raw->options.tilesetUrl.empty() && !hasIonTerrain;
        pickMain = false;
        if (!raw->options.tilesetUrl.empty()) {
          std::cout << "[CESIUM] configured tileset URL\n";
          const auto url = tilesetUri(raw->options.tilesetUrl);
          pickMain = CesiumUtility::Uri(url).getFileName() == "tileset.json";
          tileset = std::make_unique<Cesium3DTilesSelection::Tileset>(
              externals, url, pickMain ? tilesetOptions : globeTilesetOptions);
        } else if (hasIonTerrain) {
          std::cout << "[CESIUM] ion asset " << raw->options.ionAssetId << "\n";
          tileset = std::make_unique<Cesium3DTilesSelection::Tileset>(
              externals, raw->options.ionAssetId, raw->options.ionToken, globeTilesetOptions);
        } else {
          std::cout << "[CESIUM] WGS84 ellipsoid tileset\n";
          tileset = Cesium3DTilesSelection::EllipsoidTilesetLoader::createTileset(externals, globeTilesetOptions);
        }
        if (!mainIsEllipsoid) {
          fallback = Cesium3DTilesSelection::EllipsoidTilesetLoader::createTileset(externals, globeTilesetOptions);
        }
      };

      buildTerrainTileset();

      using namespace CesiumRasterOverlays;
      RasterOverlayOptions overlayOptions;
      overlayOptions.maximumSimultaneousTileLoads = 8;
      CesiumUtility::IntrusivePointer<RasterOverlay> activeOverlayMain;
      CesiumUtility::IntrusivePointer<RasterOverlay> activeOverlayFallback;
      std::string activeOverlayKey;
      bool activeUsesIonImagery = false;

      const auto makeOverlay = [&](const CesiumImageryInfo& info) -> CesiumUtility::IntrusivePointer<RasterOverlay> {
        if (!info.url.empty()) {
          UrlTemplateRasterOverlayOptions sourceOptions;
          if (!info.credit.empty()) sourceOptions.credit = info.credit;
          return new UrlTemplateRasterOverlay("geocloud-imagery-" + info.id, info.url, {},
                                              sourceOptions, overlayOptions);
        }
        if (info.assetId > 0 && !raw->options.ionToken.empty()) {
          return new IonRasterOverlay("geocloud-imagery-" + info.id, info.assetId,
                                      raw->options.ionToken, overlayOptions);
        }
        return {};
      };

      const auto syncOverlays = [&](bool forceReattach) {
        std::optional<CesiumImageryInfo> top;
        {
          std::lock_guard<std::mutex> lock(raw->stateMu);
          raw->imageryDirty = false;
          for (auto it = raw->imageryInfos.rbegin(); it != raw->imageryInfos.rend(); ++it) {
            if (it->visible && it->alpha > 0.0f) {
              top = *it;
              break;
            }
          }
        }
        raw->renderer->setHasActiveImagery(top.has_value());
        raw->renderer->setImageryAlpha(top ? top->alpha : 1.0f);
        const std::string nextKey = top
            ? (top->id + "|" + top->url + "|" + std::to_string(top->assetId) + "|" + top->credit)
            : std::string();
        if (!forceReattach && nextKey == activeOverlayKey) return;

        if (activeOverlayMain && tileset) tileset->getOverlays().remove(activeOverlayMain);
        if (activeOverlayFallback && fallback) fallback->getOverlays().remove(activeOverlayFallback);
        activeOverlayMain = nullptr;
        activeOverlayFallback = nullptr;
        activeOverlayKey = nextKey;
        activeUsesIonImagery = top && top->url.empty() && top->assetId > 0;
        if (top) {
          if (tileset) {
            activeOverlayMain = makeOverlay(*top);
            if (activeOverlayMain) tileset->getOverlays().add(activeOverlayMain);
          }
          if (fallback) {
            activeOverlayFallback = makeOverlay(*top);
            if (activeOverlayFallback) fallback->getOverlays().add(activeOverlayFallback);
          }
        }
      };

      syncOverlays(true);
      if (activeOverlayKey.empty()) {
        std::cout << "[CESIUM] no imagery configured; using white globe\n";
      }

      std::unique_ptr<Cesium3DTilesSelection::Tileset> fusedTileset;
      if (!raw->options.fusedTileset.empty() && raw->options.fusedTileset != raw->options.tilesetUrl) {
        std::cout << "[CESIUM] additional 3D Tiles dataset\n";
        fusedTileset = std::make_unique<Cesium3DTilesSelection::Tileset>(
            externals, tilesetUri(raw->options.fusedTileset), tilesetOptions);
      }
      std::array<std::optional<Cesium3DTilesSelection::TilesetViewGroup>, 2> groups;
      std::array<Cesium3DTilesSelection::TilesetViewGroup, 2> fusedGroups;
      std::array<std::optional<Cesium3DTilesSelection::TilesetViewGroup>, 2> fallbackGroups;
      struct RuntimeSource {
        std::unique_ptr<Cesium3DTilesSelection::Tileset> tileset;
        std::array<std::optional<Cesium3DTilesSelection::TilesetViewGroup>, 2> groups;
        std::array<bool, 2> used{};
        std::array<std::uint64_t, 2> generation{};
        std::chrono::steady_clock::time_point deadline;
      };
      // Both slots may reference the same loader. Each keeps its own view group and height.
      std::map<std::string, RuntimeSource> runtimeSources;
      auto last = std::chrono::steady_clock::now();
      auto lastLog = last;
      bool usesIon = hasIonTerrain || activeUsesIonImagery;
      std::map<std::string, bool> lastCredits;
      const auto hasSurface = [](const Cesium3DTilesSelection::ViewUpdateResult& result) {
        return std::any_of(result.tilesToRenderThisFrame.cbegin(), result.tilesToRenderThisFrame.cend(),
            [](const auto& tile) {
              if (!tile) return false;
              const auto* content = tile->getContent().getRenderContent();
              return content && content->getRenderResources();
            });
      };
      bool fallbackLogged = false;
      while (!raw->stop.load()) {
        // updateViewGroup leaves async completion dispatch to its caller.
        asyncSystem.dispatchMainThreadTasks();
        {
          bool terrainSwap = false;
          bool imagerySwap = false;
          std::string nextUrl;
          std::int64_t nextAsset = 0;
          {
            std::lock_guard<std::mutex> lock(raw->stateMu);
            if (raw->terrainDirty) {
              terrainSwap = true;
              raw->terrainDirty = false;
              nextUrl = std::move(raw->pendingTerrainUrl);
              nextAsset = raw->pendingTerrainAssetId;
            }
            imagerySwap = raw->imageryDirty;
          }
          if (terrainSwap) {
            if (activeOverlayMain && tileset) tileset->getOverlays().remove(activeOverlayMain);
            if (activeOverlayFallback && fallback) fallback->getOverlays().remove(activeOverlayFallback);
            activeOverlayMain = nullptr;
            activeOverlayFallback = nullptr;
            activeOverlayKey.clear();
            for (auto& g : groups) g.reset();
            for (auto& g : fallbackGroups) g.reset();
            fallbackLogged = false;
            raw->options.tilesetUrl = std::move(nextUrl);
            raw->options.ionAssetId = nextAsset;
            buildTerrainTileset();
            syncOverlays(true);
            usesIon = hasIonTerrain || activeUsesIonImagery;
          } else if (imagerySwap) {
            syncOverlays(false);
            usesIon = hasIonTerrain || activeUsesIonImagery;
          }
        }
        const auto now = std::chrono::steady_clock::now();
        const float dt = std::chrono::duration<float>(now - last).count();
        last = now;
        std::array<CesiumViewPose, 2> poses;
        {
          std::lock_guard<std::mutex> lock(raw->poseMu);
          poses = raw->poses;
        }
        std::array<std::vector<CesiumTilesetState>, 2> requests;
        {
          std::lock_guard<std::mutex> lock(raw->tilesetsMu);
          requests = raw->tilesets;
        }
        for (auto& entry : runtimeSources) entry.second.used = {};
        auto makeState = [](const CesiumViewPose& pose, const glm::dvec3& offset = glm::dvec3(0.0)) {
          glm::dvec3 direction = normalizedOr({pose.dx, pose.dy, pose.dz}, {0.0, 0.0, -1.0});
          glm::dvec3 up = normalizedOr({pose.ux, pose.uy, pose.uz}, {0.0, 1.0, 0.0});
          up = up - direction * glm::dot(direction, up);
          up = normalizedOr(up, {0.0, 1.0, 0.0});
          const double vfov = glm::radians(pose.vfovDeg);
          const double aspect = std::max(1.0, static_cast<double>(pose.width)) /
                                std::max(1.0, static_cast<double>(pose.height));
          const double hfov = 2.0 * std::atan(std::tan(vfov * 0.5) * aspect);
          return Cesium3DTilesSelection::ViewState(
              glm::dvec3(pose.ex, pose.ey, pose.ez) - offset, direction, up,
              glm::dvec2(std::max(1, pose.width), std::max(1, pose.height)), hfov, vfov,
              CesiumGeospatial::Ellipsoid::WGS84);
        };
        for (int slot = 0; slot < static_cast<int>(poses.size()); ++slot) {
          std::vector<VsgTileRenderer::RuntimeDraw> runtimeDraws;
          for (const auto& request : requests[slot]) {
            if (!request.layer || request.phase == CesiumTilesetPhase::Failed) continue;
            const auto& config = *request.layer;
            if (config.ionAssetId > 0 && raw->options.ionToken.empty()) {
              raw->finishTilesetLoad(slot, request.generation, "tileset-ion-token-missing");
              continue;
            }
            try {
              auto [it, inserted] = runtimeSources.try_emplace(config.source);
              auto& source = it->second;
              if (inserted) {
                source.deadline = now + std::chrono::seconds(20);
                if (config.ionAssetId > 0) {
                  source.tileset = std::make_unique<Cesium3DTilesSelection::Tileset>(
                      externals, config.ionAssetId, raw->options.ionToken, tilesetOptions);
                } else {
                  source.tileset = std::make_unique<Cesium3DTilesSelection::Tileset>(
                      externals, tilesetUri(config.source), tilesetOptions);
                }
              }
              if (!source.tileset || (source.tileset->getRootTileAvailableEvent().isReady() &&
                                      !source.tileset->getRootTile())) {
                raw->finishTilesetLoad(slot, request.generation, "tileset-load-failed");
              } else if (!source.tileset->getRootTile() && now >= source.deadline) {
                raw->finishTilesetLoad(slot, request.generation, "tileset-load-timeout");
              } else {
                source.used[slot] = true;
                source.generation[slot] = request.generation;
                if (auto* root = source.tileset->getRootTile()) {
                  if (request.visible && poses[slot].valid) {
                    const glm::dvec3 offset = request.heightM * glm::dvec3(config.up[0], config.up[1], config.up[2]);
                    auto& viewGroup = source.groups[slot];
                    if (!viewGroup) viewGroup.emplace();
                    runtimeDraws.push_back({
                        &source.tileset->updateViewGroup(*viewGroup, {makeState(poses[slot], offset)}, dt),
                        offset});
                  }
                  if (request.phase == CesiumTilesetPhase::Loading) {
                    const auto obb = Cesium3DTiles::getOrientedBoundingBoxFromBoundingVolume(
                        root->getBoundingVolume());
                    const auto& center = obb.getCenter();
                    const auto& half = obb.getHalfAxes();
                    const double radius = glm::length(glm::dvec3(
                        glm::length(half[0]), glm::length(half[1]), glm::length(half[2])));
                    const bool validBounds = std::isfinite(center.x) && std::isfinite(center.y) &&
                        std::isfinite(center.z) && std::isfinite(radius) && radius > 0.0;
                    raw->finishTilesetLoad(
                        slot, request.generation, {}, validBounds,
                        {center.x, center.y, center.z}, radius);
                  }
                }
              }
            } catch (const std::exception& ex) {
              std::cout << "[CESIUM] runtime tileset " << config.id << ": " << ex.what() << "\n";
              raw->finishTilesetLoad(slot, request.generation, "tileset-load-failed");
            }
          }
          if (!poses[slot].valid) continue;
          const std::vector<Cesium3DTilesSelection::ViewState> views{makeState(poses[slot])};
          if (!groups[slot]) groups[slot].emplace();
          const auto& result = tileset->updateViewGroup(*groups[slot], views, dt);
          const auto* fused = fusedTileset ? &fusedTileset->updateViewGroup(fusedGroups[slot], views, dt) : nullptr;
          if (fallback && !hasSurface(result)) {
            if (!fallbackGroups[slot]) fallbackGroups[slot].emplace();
            const auto& ellipsoid = fallback->updateViewGroup(*fallbackGroups[slot], views, dt);
            raw->renderer->publish(slot, ellipsoid, fused, false, runtimeDraws);
            if (!fallbackLogged && hasSurface(ellipsoid)) {
              std::cout << "[CESIUM] local ellipsoid visible while the configured tileset is unavailable\n";
              fallbackLogged = true;
            }
          } else {
            raw->renderer->publish(slot, result, fused, pickMain, runtimeDraws);
          }
        }
        std::map<std::string, bool> visibleCredits;
        for (const auto& id : credits->getSnapshot().currentCredits) {
          visibleCredits.emplace(credits->getHtml(id), credits->shouldBeShownOnScreen(id));
        }
        if (visibleCredits != lastCredits) {
          auto message = nlohmann::json{
              {"type", "geo-imagery-credit"},
              {"cesiumIon", usesIon && !visibleCredits.empty()},
              {"onScreen", nlohmann::json::array()},
              {"details", nlohmann::json::array()}};
          std::string text;
          for (const auto& [html, onScreen] : visibleCredits) {
            message[onScreen ? "onScreen" : "details"].push_back(html);
            if (auto label = plainCredit(html); !label.empty()) {
              if (!text.empty()) text += " | ";
              text += label;
            }
          }
          message["text"] = std::move(text);
          auto encoded = message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
          {
            std::lock_guard<std::mutex> lock(raw->creditMu);
            raw->creditMessage = std::move(encoded);
          }
          lastCredits = std::move(visibleCredits);
        }
        asyncSystem.dispatchMainThreadTasks();
        tileset->loadTiles();
        if (fallback) fallback->loadTiles();
        if (fusedTileset) fusedTileset->loadTiles();
        for (auto it = runtimeSources.begin(); it != runtimeSources.end();) {
          auto& source = it->second;
          if (!source.used[0] && !source.used[1]) {
            it = runtimeSources.erase(it);
          } else {
            for (size_t slot = 0; slot < source.used.size(); ++slot)
              if (!source.used[slot]) source.groups[slot].reset();
            try {
              source.tileset->loadTiles();
              ++it;
            } catch (const std::exception& ex) {
              std::cout << "[CESIUM] runtime tile load: " << ex.what() << "\n";
              for (size_t slot = 0; slot < source.used.size(); ++slot)
                if (source.used[slot])
                  raw->finishTilesetLoad(static_cast<int>(slot), source.generation[slot], "tileset-load-failed");
              it = runtimeSources.erase(it);
            }
          }
        }
        if (now - lastLog > std::chrono::seconds(2)) {
          lastLog = now;
          std::cout << "[CESIUM] loaded=" << tileset->getNumberOfTilesLoaded()
                    << " bytes=" << tileset->getTotalDataBytes() << "\n";
        }
        std::unique_lock<std::mutex> lock(raw->wakeMu);
        raw->wakeCv.wait_for(lock, std::chrono::milliseconds(8), [&] { return raw->stop.load(); });
      }
    } catch (const std::exception& ex) {
      std::cout << "[CESIUM] thread stopped: " << ex.what() << "\n";
    }
  });
  return std::unique_ptr<CesiumGlobe>(new CesiumGlobe(std::move(impl)));
}

vsg::ref_ptr<vsg::Group> CesiumGlobe::root(int slot) const {
  if (!impl_ || slot < 0 || slot > 1) return {};
  return impl_->roots[static_cast<size_t>(slot)];
}

bool CesiumGlobe::hasImagery() const {
  return impl_ && (!impl_->options.imageryUrl.empty() || impl_->options.ionImageryAssetId > 0);
}

std::string CesiumGlobe::creditMessage() const {
  if (!impl_) return {};
  std::lock_guard<std::mutex> lock(impl_->creditMu);
  return impl_->creditMessage;
}

std::uint64_t CesiumGlobe::revision(int slot) const {
  return impl_ && slot >= 0 && slot < 2 ? impl_->renderer->revision(slot) : 0;
}

std::vector<geo::WorldAabb> CesiumGlobe::pickBounds(int slot) const {
  return impl_ && slot >= 0 && slot < 2 ? impl_->renderer->pickBounds(slot) : std::vector<geo::WorldAabb>{};
}

void CesiumGlobe::setSurfaceShown(int slot, bool shown) {
  if (!impl_ || !impl_->renderer) return;
  impl_->renderer->setSurfaceShown(slot, shown);
}

void CesiumGlobe::setView(int slot, const CesiumViewPose& pose) {
  if (!impl_ || slot < 0 || slot > 1) return;
  std::lock_guard<std::mutex> lock(impl_->poseMu);
  impl_->poses[static_cast<size_t>(slot)] = pose;
}

CesiumTilesetState CesiumGlobe::tilesetState(int slot) const {
  const auto states = tilesetStates(slot);
  return states.empty() ? CesiumTilesetState{} : states.front();
}

std::vector<CesiumTilesetState> CesiumGlobe::tilesetStates(int slot) const {
  if (!impl_ || slot < 0 || slot > 1) return {};
  std::lock_guard<std::mutex> lock(impl_->tilesetsMu);
  return impl_->tilesets[slot];
}

void CesiumGlobe::registerTileset(const CesiumTilesetLayer& layer) {
  if (!impl_) return;
  if (const auto* current = impl_->findLayer(layer.id)) {
    if (current->source == layer.source && current->ionAssetId == layer.ionAssetId &&
        current->defaultHeightM == layer.defaultHeightM &&
        current->up == layer.up && current->supportsHeight == layer.supportsHeight &&
        current->error == layer.error) return;
  }
  std::lock_guard<std::mutex> lock(impl_->layersMu);
  impl_->registeredLayers.push_back(layer);
}

std::string CesiumGlobe::addTileset(int slot, const std::string& id) {
  if (!impl_ || slot < 0 || slot > 1) return "tileset-unavailable";
  const auto* layer = impl_->findLayer(id);
  if (!layer) return "unknown-layer";
  if (!layer->error.empty()) return layer->error;
  std::lock_guard<std::mutex> lock(impl_->tilesetsMu);
  auto& list = impl_->tilesets[slot];
  for (const auto& state : list) {
    if (state.phase != CesiumTilesetPhase::Loading && state.phase != CesiumTilesetPhase::Ready) continue;
    if (state.layer == layer || (state.layer && state.layer->id == id)) return {};
    if (state.layer && state.layer->source == layer->source && state.layer->ionAssetId == layer->ionAssetId)
      return "tileset-already-active";
  }
  list.erase(std::remove_if(list.begin(), list.end(), [&](const CesiumTilesetState& state) {
    return state.layer && state.layer->id == id;
  }), list.end());
  CesiumTilesetState state;
  state.layer = layer;
  state.phase = CesiumTilesetPhase::Loading;
  state.heightM = layer->defaultHeightM;
  state.generation = ++impl_->nextGeneration[slot];
  state.visible = true;
  list.push_back(state);
  return {};
}

std::string CesiumGlobe::removeTileset(int slot, const std::string& id) {
  if (!impl_ || slot < 0 || slot > 1) return "tileset-unavailable";
  if (!impl_->findLayer(id)) return "unknown-layer";
  std::lock_guard<std::mutex> lock(impl_->tilesetsMu);
  auto& list = impl_->tilesets[slot];
  list.erase(std::remove_if(list.begin(), list.end(), [&](const CesiumTilesetState& state) {
    return state.layer && state.layer->id == id;
  }), list.end());
  return {};
}

std::string CesiumGlobe::setTilesetHeight(int slot, const std::string& id, double metres) {
  if (!impl_ || slot < 0 || slot > 1) return "tileset-unavailable";
  if (!std::isfinite(metres) || std::abs(metres) > 100000.0) return "invalid-height-offset";
  std::lock_guard<std::mutex> lock(impl_->tilesetsMu);
  auto& list = impl_->tilesets[slot];
  const auto it = std::find_if(list.begin(), list.end(), [&](const CesiumTilesetState& state) {
    return state.layer && state.layer->id == id;
  });
  if (it == list.end() || it->phase != CesiumTilesetPhase::Ready) return "tileset-not-ready";
  if (!it->layer->supportsHeight) return "tileset-no-height-anchor";
  it->heightM = metres;
  return {};
}

std::string CesiumGlobe::setTilesetVisible(int slot, const std::string& id, bool visible) {
  if (!impl_ || slot < 0 || slot > 1) return "tileset-unavailable";
  std::lock_guard<std::mutex> lock(impl_->tilesetsMu);
  auto& list = impl_->tilesets[slot];
  const auto it = std::find_if(list.begin(), list.end(), [&](const CesiumTilesetState& state) {
    return state.layer && state.layer->id == id;
  });
  if (it == list.end() || it->phase != CesiumTilesetPhase::Ready) return "tileset-not-ready";
  it->visible = visible;
  return {};
}

void CesiumGlobe::resetTilesets(int slot) {
  if (!impl_ || slot < 0 || slot > 1) return;
  std::lock_guard<std::mutex> lock(impl_->tilesetsMu);
  impl_->resetTileset(slot);
}

std::vector<CesiumImageryInfo> CesiumGlobe::imageryLayers() const {
  if (!impl_) return {};
  std::lock_guard<std::mutex> lock(impl_->stateMu);
  return impl_->imageryInfos;
}

std::string CesiumGlobe::addImageryLayer(const std::string& id, const std::string& url,
                                         std::int64_t assetId, const std::string& credit, float alpha) {
  if (!impl_) return "imagery-unavailable";
  if (id.empty()) return "invalid-layer-id";
  if (url.empty() && assetId < 1) return "invalid-imagery-source";
  if (url.empty() && assetId > 0 && impl_->options.ionToken.empty()) return "imagery-ion-token-missing";
  if (!std::isfinite(alpha) || alpha < 0.0f || alpha > 1.0f) return "invalid-alpha";
  std::lock_guard<std::mutex> lock(impl_->stateMu);
  for (const auto& entry : impl_->imageryInfos) {
    if (entry.id == id) return "duplicate-layer-id";
  }
  impl_->imageryInfos.push_back(CesiumImageryInfo{id, url, assetId, credit, alpha, true});
  impl_->imageryDirty = true;
  impl_->wakeCv.notify_all();
  return {};
}

std::string CesiumGlobe::removeImageryLayer(const std::string& id) {
  if (!impl_) return "imagery-unavailable";
  std::lock_guard<std::mutex> lock(impl_->stateMu);
  const auto it = std::find_if(impl_->imageryInfos.begin(), impl_->imageryInfos.end(),
                               [&](const CesiumImageryInfo& entry) { return entry.id == id; });
  if (it == impl_->imageryInfos.end()) return "unknown-layer";
  impl_->imageryInfos.erase(it);
  impl_->imageryDirty = true;
  impl_->wakeCv.notify_all();
  return {};
}

std::string CesiumGlobe::setImageryAlpha(int index, float alpha) {
  if (!impl_) return "imagery-unavailable";
  if (!std::isfinite(alpha) || alpha < 0.0f || alpha > 1.0f) return "invalid-alpha";
  std::lock_guard<std::mutex> lock(impl_->stateMu);
  if (index < 0 || index >= static_cast<int>(impl_->imageryInfos.size())) return "bad-index";
  impl_->imageryInfos[static_cast<size_t>(index)].alpha = alpha;
  impl_->imageryDirty = true;
  impl_->wakeCv.notify_all();
  return {};
}

std::string CesiumGlobe::setImageryVisible(const std::string& id, bool visible) {
  if (!impl_) return "imagery-unavailable";
  std::lock_guard<std::mutex> lock(impl_->stateMu);
  const auto it = std::find_if(impl_->imageryInfos.begin(), impl_->imageryInfos.end(),
                               [&](const CesiumImageryInfo& entry) { return entry.id == id; });
  if (it == impl_->imageryInfos.end()) return "unknown-layer";
  it->visible = visible;
  impl_->imageryDirty = true;
  impl_->wakeCv.notify_all();
  return {};
}

std::string CesiumGlobe::moveImageryLayer(int from, int to) {
  if (!impl_) return "imagery-unavailable";
  std::lock_guard<std::mutex> lock(impl_->stateMu);
  const int count = static_cast<int>(impl_->imageryInfos.size());
  if (from < 0 || from >= count || to < 0 || to >= count) return "bad-index";
  if (from != to) {
    auto item = std::move(impl_->imageryInfos[static_cast<size_t>(from)]);
    impl_->imageryInfos.erase(impl_->imageryInfos.begin() + from);
    impl_->imageryInfos.insert(impl_->imageryInfos.begin() + to, std::move(item));
    impl_->imageryDirty = true;
    impl_->wakeCv.notify_all();
  }
  return {};
}

std::string CesiumGlobe::setTerrainSource(const std::string& url, std::int64_t assetId) {
  if (!impl_) return "terrain-unavailable";
  if (url.empty() && assetId > 0 && impl_->options.ionToken.empty()) return "terrain-ion-token-missing";
  std::lock_guard<std::mutex> lock(impl_->stateMu);
  impl_->pendingTerrainUrl = url;
  impl_->pendingTerrainAssetId = url.empty() ? std::max<std::int64_t>(0, assetId) : 0;
  impl_->terrainDirty = true;
  impl_->wakeCv.notify_all();
  return {};
}

CesiumSlotUpdate CesiumGlobe::syncSlot(int slot, vsg::Viewer& viewer) {
  if (!impl_ || !impl_->renderer || slot < 0 || slot > 1) return {};
  return impl_->renderer->syncSlot(slot, *impl_->roots[static_cast<size_t>(slot)], viewer);
}

void CesiumGlobe::setSharedQueueMutex(std::mutex* mutex) {
  if (impl_ && impl_->renderer) impl_->renderer->setSharedQueueMutex(mutex);
}

void CesiumGlobe::drainViewer(vsg::Viewer& viewer) {
  if (impl_ && impl_->renderer) impl_->renderer->drainViewer(viewer);
}

void CesiumGlobe::stopCompile() {
  if (impl_ && impl_->renderer) impl_->renderer->stopCompile();
}

std::optional<geo::Ecef> CesiumGlobe::pickSurface(int slot, const geo::Ecef& rayOrigin,
                                                  const geo::Ecef& rayDir) const {
  if (!impl_ || !impl_->renderer || slot < 0 || slot > 1) return std::nullopt;
  return impl_->renderer->raycastSlot(slot, rayOrigin, rayDir, false);
}

std::optional<double> CesiumGlobe::sampleTerrainHeight(int slot, double lonDeg, double latDeg) const {
  if (!impl_ || !impl_->renderer || slot < 0 || slot > 1) return std::nullopt;
  const geo::Ecef start = geo::lonLatHeightToEcef({lonDeg, latDeg, 30000.0});
  const geo::Ecef surface = geo::lonLatHeightToEcef({lonDeg, latDeg, 0.0});
  const geo::Ecef dir = geo::normalizeEcef({surface.x - start.x, surface.y - start.y, surface.z - start.z});
  const auto hit = impl_->renderer->raycastSlot(slot, start, dir, true);
  if (!hit) return std::nullopt;
  return geo::ecefToLonLatHeight(*hit).h;
}

#endif

} // namespace geocloud
