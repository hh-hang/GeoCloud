#pragma once
#include <cstdint>
#include <string>

namespace geocloud {

struct EngineConfig {
  std::string bootstrapModel = "assets/demo/models/geo_demo.glb";
  // SoftLimit 运维默认值；门面只记录，真正限流仍由 TileContentCache 执行。
  uint32_t tileSoftLimit = 64;
  bool hybridRenderDefault = true;
};

} // namespace geocloud
