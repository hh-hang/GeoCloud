#pragma once
#include "engine_config.hpp"
#include "error.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace geocloud {

struct SessionHandle {
  std::string id;
};

struct CameraState {
  double lon = 0;
  double lat = 0;
  double heightM = 0;
  double rangeM = 1200;
  double yawDeg = 0;
  double pitchDeg = -30;
};

struct EngineCapabilities {
  bool singleVkDevice = true;
  bool sharedSceneResources = true;
  bool globeTerrainImagery = true;
  bool tilesetFuse = true;
  bool vectorOverlay = true;
  bool liveTilesSoftLimit = true;
  bool thinSceneApi = true;
  uint32_t tileSoftLimit = 64;
};

struct EngineStatistics {
  bool started = false;
  uint32_t sessionCount = 0;
  uint64_t deviceGeneration = 0;
  uint32_t pid = 0;
  std::string activeSceneId;
  std::string bootstrapModel;
  std::string activeTileset;
  CameraState camera{};
};

// 薄 Scene API 门面：生命周期 / 会话 / 加载 / 相机。
// 拥有唯一 VkDevice；不暴露 NVENC/WebRTC。
class Engine {
public:
  Engine();
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  Status initialize(const EngineConfig& config);
  Status start();
  Status stop();
  Status shutdown();

  Status createSession(const std::string& sessionId, SessionHandle& out);
  Status destroySession(const std::string& sessionId);

  // 场景语义 id（业务层）；真正 GPU 内容用 loadModel / loadTileset。
  Status loadScene(const std::string& sceneId);

  // 加载/切换共享 GLB 模型。未 start 时只写入配置；已 start 则热切换共享资源。
  Status loadModel(const std::string& modelPath);
  // 登记 tileset.json（校验存在）。渲染侧 live/fuse 路径读取 activeTileset。
  Status loadTileset(const std::string& tilesetJsonPath);
  Status unloadContent();

  Status flyTo(double lon, double lat, double heightM, double rangeM);
  Status orbit(double dYawDeg, double dPitchDeg);
  CameraState camera() const;

  EngineCapabilities getCapabilities() const;
  EngineStatistics getStatistics() const;

  bool isInitialized() const;
  bool isStarted() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace geocloud
