#include "geocloud/engine.hpp"
#include "../render/gpu_render_engine.h"
#include <filesystem>
#include <mutex>
#include <unordered_set>

namespace geocloud {
namespace fs = std::filesystem;

struct Engine::Impl {
  EngineConfig config{};
  bool initialized = false;
  bool started = false;
  std::string activeSceneId;
  std::string activeTileset;
  CameraState camera{};
  std::unordered_set<std::string> sessions;
  std::unique_ptr<GpuRenderEngine> gpu;
  mutable std::mutex mu;
};

Engine::Engine() : impl_(std::make_unique<Impl>()) {}
Engine::~Engine() {
  if (impl_ && impl_->started) {
    (void)stop();
  }
  if (impl_ && impl_->initialized) {
    (void)shutdown();
  }
}

Status Engine::initialize(const EngineConfig& config) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (impl_->initialized) return Fail(ErrorCode::InvalidState, "already initialized");
  if (config.bootstrapModel.empty()) return Fail(ErrorCode::InvalidArgument, "bootstrapModel empty");
  impl_->config = config;
  if (impl_->config.tileSoftLimit == 0) impl_->config.tileSoftLimit = 64;
  impl_->gpu = std::make_unique<GpuRenderEngine>();
  impl_->initialized = true;
  return Ok();
}

Status Engine::start() {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->initialized) return Fail(ErrorCode::NotInitialized, "call initialize first");
  if (impl_->started) return Fail(ErrorCode::AlreadyStarted, "already started");
  try {
    impl_->gpu->start(impl_->config.bootstrapModel);
  } catch (const std::exception& ex) {
    return Fail(ErrorCode::Internal, ex.what());
  }
  impl_->started = true;
  return Ok();
}

Status Engine::stop() {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->started) return Fail(ErrorCode::NotStarted, "not started");
  for (const auto& id : impl_->sessions) {
    try { impl_->gpu->detachSession(id); } catch (...) {}
  }
  impl_->sessions.clear();
  impl_->gpu.reset();
  impl_->gpu = std::make_unique<GpuRenderEngine>();
  impl_->started = false;
  return Ok();
}

Status Engine::shutdown() {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (impl_->started) {
    for (const auto& id : impl_->sessions) {
      try { impl_->gpu->detachSession(id); } catch (...) {}
    }
    impl_->sessions.clear();
    impl_->gpu.reset();
    impl_->started = false;
  }
  impl_->gpu.reset();
  impl_->initialized = false;
  impl_->activeSceneId.clear();
  impl_->activeTileset.clear();
  return Ok();
}

Status Engine::createSession(const std::string& sessionId, SessionHandle& out) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->started) return Fail(ErrorCode::NotStarted, "start engine first");
  if (sessionId.empty()) return Fail(ErrorCode::InvalidArgument, "sessionId empty");
  if (impl_->sessions.count(sessionId)) return Fail(ErrorCode::InvalidArgument, "session exists");
  try {
    (void)impl_->gpu->attachSharedGlb(sessionId);
  } catch (const std::exception& ex) {
    return Fail(ErrorCode::Internal, ex.what());
  }
  impl_->sessions.insert(sessionId);
  out.id = sessionId;
  return Ok();
}

Status Engine::destroySession(const std::string& sessionId) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->started) return Fail(ErrorCode::NotStarted, "not started");
  if (!impl_->sessions.count(sessionId)) return Fail(ErrorCode::SessionNotFound, "unknown session");
  try {
    impl_->gpu->detachSession(sessionId);
  } catch (const std::exception& ex) {
    return Fail(ErrorCode::Internal, ex.what());
  }
  impl_->sessions.erase(sessionId);
  return Ok();
}

Status Engine::loadScene(const std::string& sceneId) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->initialized) return Fail(ErrorCode::NotInitialized, "call initialize first");
  if (sceneId.empty()) return Fail(ErrorCode::InvalidArgument, "sceneId empty");
  impl_->activeSceneId = sceneId;
  return Ok();
}

Status Engine::loadModel(const std::string& modelPath) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->initialized) return Fail(ErrorCode::NotInitialized, "call initialize first");
  if (modelPath.empty()) return Fail(ErrorCode::InvalidArgument, "modelPath empty");
  if (!fs::exists(modelPath)) return Fail(ErrorCode::InvalidArgument, "model file missing");
  impl_->config.bootstrapModel = modelPath;
  if (impl_->started) {
    try {
      impl_->gpu->loadModel(modelPath);
    } catch (const std::exception& ex) {
      return Fail(ErrorCode::Internal, ex.what());
    }
  }
  return Ok();
}

Status Engine::loadTileset(const std::string& tilesetJsonPath) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->initialized) return Fail(ErrorCode::NotInitialized, "call initialize first");
  if (tilesetJsonPath.empty()) return Fail(ErrorCode::InvalidArgument, "tileset path empty");
  if (!fs::exists(tilesetJsonPath)) return Fail(ErrorCode::InvalidArgument, "tileset file missing");
  impl_->activeTileset = tilesetJsonPath;
  return Ok();
}

Status Engine::unloadContent() {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->initialized) return Fail(ErrorCode::NotInitialized, "call initialize first");
  impl_->activeTileset.clear();
  return Ok();
}

Status Engine::flyTo(double lon, double lat, double heightM, double rangeM) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->initialized) return Fail(ErrorCode::NotInitialized, "call initialize first");
  impl_->camera.lon = lon;
  impl_->camera.lat = lat;
  impl_->camera.heightM = heightM;
  impl_->camera.rangeM = rangeM > 0 ? rangeM : 1200;
  return Ok();
}

Status Engine::orbit(double dYawDeg, double dPitchDeg) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->initialized) return Fail(ErrorCode::NotInitialized, "call initialize first");
  impl_->camera.yawDeg += dYawDeg;
  impl_->camera.pitchDeg += dPitchDeg;
  if (impl_->camera.pitchDeg > 89) impl_->camera.pitchDeg = 89;
  if (impl_->camera.pitchDeg < -89) impl_->camera.pitchDeg = -89;
  return Ok();
}

CameraState Engine::camera() const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  return impl_->camera;
}

EngineCapabilities Engine::getCapabilities() const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  EngineCapabilities c;
  c.tileSoftLimit = impl_->config.tileSoftLimit;
  c.thinSceneApi = true;
  return c;
}

EngineStatistics Engine::getStatistics() const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  EngineStatistics s;
  s.started = impl_->started;
  s.sessionCount = static_cast<uint32_t>(impl_->sessions.size());
  s.activeSceneId = impl_->activeSceneId;
  s.bootstrapModel = impl_->config.bootstrapModel;
  s.activeTileset = impl_->activeTileset;
  s.camera = impl_->camera;
  if (impl_->gpu) {
    s.deviceGeneration = impl_->gpu->info.deviceGeneration;
    s.pid = impl_->gpu->info.pid;
  }
  return s;
}

bool Engine::isInitialized() const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  return impl_->initialized;
}

bool Engine::isStarted() const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  return impl_->started;
}

} // namespace geocloud
