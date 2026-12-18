#pragma once
#include "error.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace geocloud {

// 默认关闭所有效果，使 Direct External Attachment 基线零额外 RGBA 拷贝。
struct PbrMaterialDesc {
  bool enabled = false; // false 时：保留烘焙/摄影测量纹理不变
  float metallic = 0.0f;
  float roughness = 1.0f;
  float occlusion = 1.0f;
  float emissive = 0.0f;
  bool doubleSided = false;
  std::string alphaMode = "OPAQUE"; // 模式：OPAQUE|MASK|BLEND
  bool skipRelightForBakedImagery = true; // 倾斜摄影测量安全策略
};

struct SkyAtmosphereDesc {
  bool skyEnabled = false;
  bool skyboxEnabled = false;
  bool atmosphereEnabled = false;
  bool distanceFogEnabled = false;
  bool sunEnabled = false;
  float sunAzimuthDeg = 135.0f;
  float sunElevationDeg = 45.0f;
  float fogDensity = 0.0f;
};

struct WaterDesc {
  bool enabled = false;
  bool dynamicRipple = false;   // GIS 俯视场景默认关闭
  bool fresnel = false;
  bool reflectionPass = false;  // 多通道；计入预算
  float levelM = 0.0f;
};

struct ShadowDesc {
  bool enabled = false;
  bool cascaded = false;
  int cascadeCount = 0;
};

struct PostProcessDesc {
  bool toneMapping = false;
  bool exposure = false;
  bool gamma = false;
  bool colorAdjust = false;
  bool fxaa = false;
  bool msaa = false;
  bool taa = false;
  int msaaSamples = 1;
};

struct RenderEffectsConfig {
  PbrMaterialDesc pbr{};
  SkyAtmosphereDesc sky{};
  WaterDesc water{};
  ShadowDesc shadows{};
  PostProcessDesc post{};
  // 硬开关：为 true 时忽略所有效果启用（走基线路径）。
  bool forceBaselinePath = true;
};

struct EffectBudget {
  int extraRenderPasses = 0;
  double estimatedExtraVramMb = 0;
  int extraRgbaCopies = 0; // 基线上必须保持为 0
  bool baselineDirectExternalAttachment = true;
  std::vector<std::string> enabledEffects;
  std::string note;
};

class RenderEffectsController {
public:
  void setConfig(const RenderEffectsConfig& cfg) { cfg_ = cfg; }
  const RenderEffectsConfig& config() const { return cfg_; }

  Status enable(const std::string& effectName, bool on);
  Status setForceBaseline(bool on);

  EffectBudget budget() const;
  bool isEffectActive(const std::string& effectName) const;

private:
  RenderEffectsConfig cfg_{};
};

} // namespace geocloud
