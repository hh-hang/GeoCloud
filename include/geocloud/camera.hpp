#pragma once
#include "engine.hpp"
#include "error.hpp"
#include <string>

namespace geocloud {

// 薄相机 API：写入 Engine 保存的 CameraState（供会话/控制面读取）。
class Camera {
public:
  Camera() = default;
  explicit Camera(Engine* engine) : engine_(engine) {}

  void bind(Engine* engine) { engine_ = engine; }

  Status flyTo(double lon, double lat, double heightM = 0, double rangeM = 1200) {
    if (!engine_) return Fail(ErrorCode::InvalidState, "camera not bound to engine");
    return engine_->flyTo(lon, lat, heightM, rangeM);
  }
  Status orbit(double dYawDeg, double dPitchDeg) {
    if (!engine_) return Fail(ErrorCode::InvalidState, "camera not bound to engine");
    return engine_->orbit(dYawDeg, dPitchDeg);
  }
  CameraState state() const {
    if (!engine_) return {};
    return engine_->camera();
  }

private:
  Engine* engine_ = nullptr;
};

} // namespace geocloud
