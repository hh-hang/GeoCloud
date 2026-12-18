#include "geocloud/render_effects.hpp"

namespace geocloud {

Status RenderEffectsController::setForceBaseline(bool on) {
  cfg_.forceBaselinePath = on;
  return Ok();
}

Status RenderEffectsController::enable(const std::string& name, bool on) {
  if (cfg_.forceBaselinePath && on) {
    return Fail(ErrorCode::InvalidState, "forceBaselinePath=1; disable it before enabling effects");
  }
  if (name == "pbr") cfg_.pbr.enabled = on;
  else if (name == "sky") cfg_.sky.skyEnabled = on;
  else if (name == "skybox") cfg_.sky.skyboxEnabled = on;
  else if (name == "atmosphere") cfg_.sky.atmosphereEnabled = on;
  else if (name == "fog") cfg_.sky.distanceFogEnabled = on;
  else if (name == "sun") cfg_.sky.sunEnabled = on;
  else if (name == "water") cfg_.water.enabled = on;
  else if (name == "water.ripple") cfg_.water.dynamicRipple = on;
  else if (name == "water.fresnel") cfg_.water.fresnel = on;
  else if (name == "water.reflection") cfg_.water.reflectionPass = on;
  else if (name == "shadows") cfg_.shadows.enabled = on;
  else if (name == "shadows.csm") { cfg_.shadows.cascaded = on; if (on) cfg_.shadows.cascadeCount = 3; else cfg_.shadows.cascadeCount = 0; }
  else if (name == "post.tone") cfg_.post.toneMapping = on;
  else if (name == "post.exposure") cfg_.post.exposure = on;
  else if (name == "post.gamma") cfg_.post.gamma = on;
  else if (name == "post.fxaa") cfg_.post.fxaa = on;
  else if (name == "post.msaa") { cfg_.post.msaa = on; cfg_.post.msaaSamples = on ? 4 : 1; }
  else if (name == "post.taa") cfg_.post.taa = on;
  else return Fail(ErrorCode::InvalidArgument, "unknown effect: " + name);
  return Ok();
}

bool RenderEffectsController::isEffectActive(const std::string& name) const {
  if (cfg_.forceBaselinePath) return false;
  if (name == "pbr") return cfg_.pbr.enabled;
  if (name == "sky") return cfg_.sky.skyEnabled;
  if (name == "skybox") return cfg_.sky.skyboxEnabled;
  if (name == "atmosphere") return cfg_.sky.atmosphereEnabled;
  if (name == "fog") return cfg_.sky.distanceFogEnabled;
  if (name == "sun") return cfg_.sky.sunEnabled;
  if (name == "water") return cfg_.water.enabled;
  if (name == "water.ripple") return cfg_.water.dynamicRipple;
  if (name == "water.fresnel") return cfg_.water.fresnel;
  if (name == "water.reflection") return cfg_.water.reflectionPass;
  if (name == "shadows") return cfg_.shadows.enabled;
  if (name == "shadows.csm") return cfg_.shadows.cascaded;
  if (name == "post.tone") return cfg_.post.toneMapping;
  if (name == "post.exposure") return cfg_.post.exposure;
  if (name == "post.gamma") return cfg_.post.gamma;
  if (name == "post.fxaa") return cfg_.post.fxaa;
  if (name == "post.msaa") return cfg_.post.msaa;
  if (name == "post.taa") return cfg_.post.taa;
  return false;
}

EffectBudget RenderEffectsController::budget() const {
  EffectBudget b;
  b.baselineDirectExternalAttachment = true;
  b.extraRgbaCopies = 0;
  if (cfg_.forceBaselinePath) {
    b.note = "baseline path: forceBaselinePath=1; zero extra passes/copies";
    return b;
  }
  auto add = [&](const char* name, int passes, double vramMb, int rgbaCopies = 0) {
    b.enabledEffects.push_back(name);
    b.extraRenderPasses += passes;
    b.estimatedExtraVramMb += vramMb;
    b.extraRgbaCopies += rgbaCopies;
  };
  if (cfg_.pbr.enabled) add("pbr", 0, 0); // 材质参数；无强制额外通道
  if (cfg_.sky.skyEnabled) add("sky", 1, 8);
  if (cfg_.sky.skyboxEnabled) add("skybox", 1, 16);
  if (cfg_.sky.atmosphereEnabled) add("atmosphere", 1, 12);
  if (cfg_.sky.distanceFogEnabled) add("fog", 0, 0);
  if (cfg_.sky.sunEnabled) add("sun", 0, 0);
  if (cfg_.water.enabled) add("water", 1, 24);
  if (cfg_.water.dynamicRipple) add("water.ripple", 0, 4);
  if (cfg_.water.fresnel) add("water.fresnel", 0, 0);
  if (cfg_.water.reflectionPass) add("water.reflection", 1, 32, 0); // 额外通道，仍无 CPU RGBA 回读
  if (cfg_.shadows.enabled) add("shadows", cfg_.shadows.cascaded ? cfg_.shadows.cascadeCount : 1, 48);
  if (cfg_.post.toneMapping) add("post.tone", 1, 8);
  if (cfg_.post.exposure) add("post.exposure", 0, 0);
  if (cfg_.post.gamma) add("post.gamma", 0, 0);
  if (cfg_.post.fxaa) add("post.fxaa", 1, 8);
  if (cfg_.post.msaa) add("post.msaa", 0, 16.0 * cfg_.post.msaaSamples);
  if (cfg_.post.taa) add("post.taa", 1, 24);
  if (b.extraRenderPasses == 0 && b.enabledEffects.empty()) {
    b.note = "no effects enabled";
  } else {
    b.note = "effect budget is accounting only; GPU shaders may be Experimental until wired";
  }
  // 基线约束：控制器不注入 CPU RGBA 回读。
  b.extraRgbaCopies = 0;
  return b;
}

} // namespace geocloud
