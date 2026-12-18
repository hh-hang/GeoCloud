#include "geocloud/engine.hpp"
#include <cstdlib>
#include <iostream>
#include <string>

static int gFails = 0;
static void expect(bool ok, const char* name) {
  if (ok) std::cout << "[PASS] " << name << "\n";
  else {
    std::cout << "[FAIL] " << name << "\n";
    ++gFails;
  }
}

int main() {
  using namespace geocloud;
  Engine engine;
  expect(!engine.isInitialized(), "not-initialized-before");
  expect(!engine.isStarted(), "not-started-before");

  EngineConfig cfg;
  cfg.bootstrapModel = "assets/demo/models/geo_demo.glb";
  cfg.tileSoftLimit = 64;

  auto st = engine.initialize(cfg);
  expect(static_cast<bool>(st) && engine.isInitialized(), "initialize");
  {
    SessionHandle h;
    auto bad = engine.createSession("A", h);
    expect(!static_cast<bool>(bad) && bad.code == ErrorCode::NotStarted, "create-before-start-NotStarted");
  }

  st = engine.start();
  expect(static_cast<bool>(st) && engine.isStarted(), "start");

  auto caps = engine.getCapabilities();
  expect(caps.singleVkDevice && caps.sharedSceneResources, "caps-single-device");
  expect(caps.tileSoftLimit == 64, "caps-softlimit-64");
  expect(caps.thinSceneApi, "caps-thin-api");

  st = engine.loadScene("demo-globe");
  expect(static_cast<bool>(st), "load-scene");

  SessionHandle a, b;
  expect(static_cast<bool>(engine.createSession("session-A", a)) && a.id == "session-A", "create-A");
  expect(static_cast<bool>(engine.createSession("session-B", b)) && b.id == "session-B", "create-B");
  auto stats = engine.getStatistics();
  expect(stats.sessionCount == 2 && stats.started, "stats-two-sessions");
  expect(stats.activeSceneId == "demo-globe", "stats-scene-id");
  expect(stats.deviceGeneration >= 1, "stats-device-generation");

  expect(static_cast<bool>(engine.destroySession("session-A")), "destroy-A");
  expect(engine.getStatistics().sessionCount == 1, "stats-one-session");
  expect(static_cast<bool>(engine.destroySession("session-B")), "destroy-B");

  st = engine.stop();
  expect(static_cast<bool>(st) && !engine.isStarted(), "stop");
  st = engine.shutdown();
  expect(static_cast<bool>(st) && !engine.isInitialized(), "shutdown");

  if (gFails) {
    std::cerr << "[GEOCLOUD ENGINE LIFECYCLE] FAIL count=" << gFails << "\n";
    return 1;
  }
  std::cout << "[GEOCLOUD ENGINE LIFECYCLE] PASS\n";
  return 0;
}
