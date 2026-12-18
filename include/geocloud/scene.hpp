#pragma once
#include "engine.hpp"
#include "error.hpp"
#include <string>

namespace geocloud {

// 薄场景加载包装：模型 / tileset / 业务 sceneId。
class Scene {
public:
  explicit Scene(Engine* engine = nullptr) : engine_(engine) {}

  Status load(const std::string& sceneId) {
    if (!engine_) return Fail(ErrorCode::InvalidState, "null engine");
    return engine_->loadScene(sceneId);
  }
  Status loadModel(const std::string& modelPath) {
    if (!engine_) return Fail(ErrorCode::InvalidState, "null engine");
    return engine_->loadModel(modelPath);
  }
  Status loadTileset(const std::string& tilesetJsonPath) {
    if (!engine_) return Fail(ErrorCode::InvalidState, "null engine");
    return engine_->loadTileset(tilesetJsonPath);
  }
  Status unload() {
    if (!engine_) return Fail(ErrorCode::InvalidState, "null engine");
    return engine_->unloadContent();
  }

private:
  Engine* engine_ = nullptr;
};

} // namespace geocloud
