#pragma once
// Cesium Native 官方集成面：本头不包含 Cesium 头文件。
// 瓦片线程调用 updateViewGroup / loadTiles；编码线程只 syncSlot。
#include "../geo/geo_camera.h"
#include "../geo/geo_pick.h"
#include <vsg/core/ref_ptr.h>
#include <vsg/nodes/Group.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace vsg { class Viewer; }

#if defined(geocloud_cesium_EXPORTS)
#define GEOCLOUD_CESIUM_API __declspec(dllexport)
#elif defined(GEOCLOUD_CESIUM_SHARED)
#define GEOCLOUD_CESIUM_API __declspec(dllimport)
#else
#define GEOCLOUD_CESIUM_API
#endif

namespace geocloud {

struct CesiumViewPose {
  double ex = 0, ey = 0, ez = 0;
  double dx = 0, dy = 0, dz = -1;
  double ux = 0, uy = 1, uz = 0;
  int width = 1280;
  int height = 720;
  double vfovDeg = 45;
  bool valid = false;
};

struct CesiumSlotUpdate {
  std::uint64_t revision = 0;
  std::size_t compiledNodes = 0;
};

inline CesiumViewPose cesiumPoseFromSnapshot(const geo::GeoCameraSnapshot& camera) {
  CesiumViewPose pose;
  const auto& eye = camera.eyeEcef;
  const auto& center = camera.centerEcef;
  const auto& up = camera.upEcef;
  pose.ex = eye.x;
  pose.ey = eye.y;
  pose.ez = eye.z;
  pose.dx = center.x - eye.x;
  pose.dy = center.y - eye.y;
  pose.dz = center.z - eye.z;
  pose.ux = up.x;
  pose.uy = up.y;
  pose.uz = up.z;
  pose.width = camera.widthPx;
  pose.height = camera.heightPx;
  pose.vfovDeg = camera.vfovDeg;
  pose.valid = true;
  return pose;
}

struct CesiumTilesetLayer {
  std::string id;
  std::string datasetId;
  std::string source;
  std::int64_t ionAssetId = 0;
  std::array<double, 3> up{};
  double defaultHeightM = 0;
  bool supportsHeight = false;
  std::string error;
};

enum class CesiumTilesetPhase { Absent, Loading, Ready, Failed };

struct CesiumTilesetState {
  const CesiumTilesetLayer* layer = nullptr;
  CesiumTilesetPhase phase = CesiumTilesetPhase::Absent;
  double heightM = 0;
  std::uint64_t generation = 0;
  std::string error;
  bool visible = true;
  bool hasBounds = false;
  std::array<double, 3> centerEcef{};
  double radiusM = 0;
};

struct CesiumImageryInfo {
  std::string id;
  std::string url;
  std::int64_t assetId = 0;
  std::string credit;
  float alpha = 1.0f;
  bool visible = true;
};

// 官方 TilesetExternals 适配。未指定主瓦片源时使用 Cesium Native 椭球。
class CesiumGlobe {
public:
  struct Options {
    std::string tilesetUrl;
    std::string fusedTileset;
    std::vector<CesiumTilesetLayer> runtimeTilesets;
    std::string ionToken;
    std::int64_t ionAssetId = 0;
    std::int64_t ionImageryAssetId = 0;
    // UrlTemplateRasterOverlay。{y} 为 TMS（南边为 0）；XYZ/OSM 用 {reverseY}。
    std::string imageryUrl;
    std::string imageryCredit;
    double originX = 0;
    double originY = 0;
    double originZ = 0;
    double maximumScreenSpaceError = 16.0;
  };

  GEOCLOUD_CESIUM_API static Options optionsFromEnv(double originX, double originY, double originZ);
  GEOCLOUD_CESIUM_API static std::unique_ptr<CesiumGlobe> open(const Options& options);

  GEOCLOUD_CESIUM_API ~CesiumGlobe();

  CesiumGlobe(const CesiumGlobe&) = delete;
  CesiumGlobe& operator=(const CesiumGlobe&) = delete;

  GEOCLOUD_CESIUM_API vsg::ref_ptr<vsg::Group> root(int slot) const;
  GEOCLOUD_CESIUM_API bool hasImagery() const;
  GEOCLOUD_CESIUM_API std::string creditMessage() const;
  GEOCLOUD_CESIUM_API std::uint64_t revision(int slot) const;
  GEOCLOUD_CESIUM_API std::vector<geo::WorldAabb> pickBounds(int slot) const;
  GEOCLOUD_CESIUM_API std::optional<geo::Ecef> pickSurface(int slot, const geo::Ecef& rayOrigin, const geo::Ecef& rayDir) const;
  GEOCLOUD_CESIUM_API std::optional<double> sampleTerrainHeight(int slot, double lonDeg, double latDeg) const;
  GEOCLOUD_CESIUM_API void setView(int slot, const CesiumViewPose& pose);
  // 对齐 CesiumJS globe.show：false 时不绘制地球表面，已挂载的 3D Tiles 仍保留。
  GEOCLOUD_CESIUM_API void setSurfaceShown(int slot, bool shown);
  GEOCLOUD_CESIUM_API CesiumTilesetState tilesetState(int slot) const;
  GEOCLOUD_CESIUM_API std::vector<CesiumTilesetState> tilesetStates(int slot) const;
  GEOCLOUD_CESIUM_API void registerTileset(const CesiumTilesetLayer& layer);
  GEOCLOUD_CESIUM_API std::string addTileset(int slot, const std::string& id);
  GEOCLOUD_CESIUM_API std::string removeTileset(int slot, const std::string& id);
  GEOCLOUD_CESIUM_API std::string setTilesetHeight(int slot, const std::string& id, double metres);
  GEOCLOUD_CESIUM_API std::string setTilesetVisible(int slot, const std::string& id, bool visible);
  GEOCLOUD_CESIUM_API void resetTilesets(int slot);
  GEOCLOUD_CESIUM_API std::vector<CesiumImageryInfo> imageryLayers() const;
  GEOCLOUD_CESIUM_API std::string addImageryLayer(const std::string& id, const std::string& url,
                                                   std::int64_t assetId, const std::string& credit,
                                                   float alpha = 1.0f);
  GEOCLOUD_CESIUM_API std::string removeImageryLayer(const std::string& id);
  GEOCLOUD_CESIUM_API std::string setImageryAlpha(int index, float alpha);
  GEOCLOUD_CESIUM_API std::string setImageryVisible(const std::string& id, bool visible);
  GEOCLOUD_CESIUM_API std::string moveImageryLayer(int from, int to);
  GEOCLOUD_CESIUM_API std::string setTerrainSource(const std::string& url, std::int64_t assetId);
  // 编码线程在录制前调用。新瓦片的上传在编译线程完成，这一帧仍画上一套已编译的模型。
  GEOCLOUD_CESIUM_API CesiumSlotUpdate syncSlot(int slot, vsg::Viewer& viewer);
  GEOCLOUD_CESIUM_API void setSharedQueueMutex(std::mutex* mutex);
  GEOCLOUD_CESIUM_API void drainViewer(vsg::Viewer& viewer);
  GEOCLOUD_CESIUM_API void stopCompile();

private:
  struct Impl;
  explicit CesiumGlobe(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

} // namespace geocloud

#undef GEOCLOUD_CESIUM_API
