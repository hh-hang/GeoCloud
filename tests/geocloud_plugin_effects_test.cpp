#include "geocloud/sdk.hpp"
#include "geocloud/render_effects.hpp"
#include "geocloud/plugin.hpp"
#include <iostream>

extern int geocloudForceLinkDemoDatasetProvider();
static const int kForceLinkDemoPlugin = geocloudForceLinkDemoDatasetProvider();

static int gFails = 0;
static void expect(bool ok, const char* name) {
  if (ok) std::cout << "[PASS] " << name << "\n";
  else { std::cout << "[FAIL] " << name << "\n"; ++gFails; }
}

int main() {
  using namespace geocloud;

  // --- Render effects: baseline default ---
  RenderEffectsController fx;
  auto b0 = fx.budget();
  expect(b0.extraRenderPasses == 0 && b0.extraRgbaCopies == 0, "baseline-zero-passes");
  expect(b0.baselineDirectExternalAttachment, "baseline-direct-external");
  expect(!fx.isEffectActive("water"), "water-off-default");

  auto st = fx.enable("water", true);
  expect(!static_cast<bool>(st), "enable-blocked-while-baseline");

  expect(static_cast<bool>(fx.setForceBaseline(false)), "unlock-effects");
  expect(static_cast<bool>(fx.enable("water", true)), "enable-water");
  expect(static_cast<bool>(fx.enable("water.reflection", true)), "enable-water-reflection");
  expect(static_cast<bool>(fx.enable("atmosphere", true)), "enable-atmosphere");
  expect(static_cast<bool>(fx.enable("post.fxaa", true)), "enable-fxaa");
  expect(fx.isEffectActive("water"), "water-active");

  auto b1 = fx.budget();
  expect(b1.extraRenderPasses >= 3, "budget-extra-passes");
  expect(b1.estimatedExtraVramMb > 0, "budget-vram");
  expect(b1.extraRgbaCopies == 0, "still-no-cpu-rgba-copies");
  expect(!b1.enabledEffects.empty(), "budget-lists-effects");

  // PBR safety flag present
  RenderEffectsConfig cfg = fx.config();
  expect(cfg.pbr.skipRelightForBakedImagery, "pbr-skip-relight-baked");

  // --- Plugins ---
  auto reject = PluginRegistry::rejectIndependentVkDevice();
  expect(!static_cast<bool>(reject), "reject-plugin-vkdevice");

  DatasetRegistry reg;
  reg.seedDemo();
  PluginContext ctx;
  ctx.datasets = &reg;
  // DemoDatasetProvider auto-registered via GEOCLOUD_REGISTER_PLUGIN
  auto names = PluginRegistry::instance().list();
  expect(!names.empty(), "plugin-factories-listed");
  expect(static_cast<bool>(PluginRegistry::instance().loadAll(ctx)), "plugin-load-all");
  expect(PluginRegistry::instance().loadedCount() >= 1, "plugin-loaded");
  expect(reg.contains("plugin-demo-points"), "plugin-registered-dataset");
  expect(static_cast<bool>(PluginRegistry::instance().unloadAll()), "plugin-unload");

  EngineConfig ecfg;
  ecfg.bootstrapModel = "assets/demo/models/geo_demo.glb";
  Engine engine;
  expect(static_cast<bool>(engine.initialize(ecfg)), "engine-init");
  expect(engine.getCapabilities().thinSceneApi, "caps-thin-api");
  expect(static_cast<bool>(engine.shutdown()), "engine-shutdown");

  if (gFails) {
    std::cerr << "[GEOCLOUD STAGE D] FAIL count=" << gFails << "\n";
    return 1;
  }
  std::cout << "[GEOCLOUD STAGE D] PASS\n";
  return 0;
}
