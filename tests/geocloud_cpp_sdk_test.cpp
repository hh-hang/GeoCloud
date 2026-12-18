#include "geocloud/sdk.hpp"
#include <iostream>

static int gFails = 0;
static void expect(bool ok, const char* name) {
  if (ok) std::cout << "[PASS] " << name << "\n";
  else { std::cout << "[FAIL] " << name << "\n"; ++gFails; }
}

int main() {
  using namespace geocloud;

  EngineConfig cfg;
  cfg.bootstrapModel = "assets/demo/models/geo_demo.glb";
  Engine engine;
  expect(static_cast<bool>(engine.initialize(cfg)), "init");

  Camera cam(&engine);
  expect(static_cast<bool>(cam.flyTo(112.94, 28.23, 0, 1200)), "camera-fly");
  expect(cam.state().lon > 112.0 && cam.state().rangeM == 1200, "camera-state");
  expect(static_cast<bool>(cam.orbit(10, -5)), "camera-orbit");

  Scene scene(&engine);
  expect(static_cast<bool>(scene.load("sdk-demo")), "scene-id");
  expect(static_cast<bool>(scene.loadTileset("assets/demo/tileset.json")), "load-tileset");
  expect(static_cast<bool>(scene.unload()), "unload");

  // start 需要本机 GPU；无设备时允许跳过后续。
  auto st = engine.start();
  if (!st) {
    std::cout << "[SKIP] start (no GPU or driver): " << st.message << "\n";
    expect(static_cast<bool>(engine.shutdown()), "shutdown-without-start");
  } else {
    expect(true, "start");
    SessionHandle h;
    expect(static_cast<bool>(engine.createSession("sdk-A", h)), "create");
    Session session(&engine, h);
    expect(session.valid() && session.id() == "sdk-A", "session-wrap");
    expect(static_cast<bool>(scene.loadModel("assets/demo/models/geo_demo.glb")), "load-model");
    expect(static_cast<bool>(session.destroy()), "session-destroy");
    expect(static_cast<bool>(engine.stop()), "stop");
    expect(static_cast<bool>(engine.shutdown()), "shutdown");
  }

  auto caps = engine.getCapabilities();
  expect(caps.thinSceneApi, "caps-thin-api");

  if (gFails) {
    std::cerr << "[GEOCLOUD CPP SDK] FAIL count=" << gFails << "\n";
    return 1;
  }
  std::cout << "[GEOCLOUD CPP SDK] PASS\n";
  return 0;
}
