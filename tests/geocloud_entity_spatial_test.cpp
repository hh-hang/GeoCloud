#include "geocloud/sdk.hpp"
#include "geocloud/entity.hpp"
#include "geocloud/spatial_query.hpp"
#include <iostream>

static int gFails = 0;
static void expect(bool ok, const char* name) {
  if (ok) std::cout << "[PASS] " << name << "\n";
  else { std::cout << "[FAIL] " << name << "\n"; ++gFails; }
}

int main() {
  using namespace geocloud;

  // --- EntityCollection ---
  EntityCollection col;
  Entity p;
  p.kind = EntityKind::Point;
  p.name = "monitor-1";
  p.lon = 112.94; p.lat = 28.23; p.heightM = 50;
  p.heightMode = HeightMode::ClampToTerrain;
  p.scope = EntityScope::Shared;
  p.layerId = "sensors";
  p.properties["kind"] = "monitor";
  Entity added;
  expect(static_cast<bool>(col.add(p, added)) && !added.id.empty(), "entity-add");
  expect(col.size() == 1 && col.dirty() && col.revision() >= 1, "entity-dirty");

  Entity sess;
  sess.kind = EntityKind::Label;
  sess.scope = EntityScope::Session;
  sess.sessionId = "A";
  sess.labelText = "选中";
  sess.lon = 112.941; sess.lat = 28.231;
  Entity sessOut;
  expect(static_cast<bool>(col.add(sess, sessOut)), "session-entity-add");
  expect(col.list(EntityScope::Session, "A").size() == 1, "session-list");
  expect(col.list(EntityScope::Shared).size() == 1, "shared-list");

  Entity badSecret = added;
  badSecret.properties["api_token"] = "nope";
  // secrets blocked at scene validate, not entity add

  added.heightM = 60;
  expect(static_cast<bool>(col.update(added)), "entity-update");
  expect(static_cast<bool>(col.setVisible(added.id, false)), "entity-hide");
  Entity got;
  expect(static_cast<bool>(col.get(added.id, got)) && !got.visible, "entity-get");

  // batch
  got.visible = true;
  got.heightM = 70;
  expect(static_cast<bool>(col.batchUpdate({got}, 123456)), "entity-batch");
  col.clearDirty();
  expect(!col.dirty(), "clear-dirty");

  // --- SpatialQuery honesty ---
  SpatialQueryEngine sq(&col);
  PickRequest req;
  req.presentedFrameId = 100;
  req.currentPresentedFrameId = 100;
  auto honesty = sq.classifyFrameHonesty(req);
  expect(honesty.honesty == PickHonesty::Exact, "pick-exact");
  req.currentPresentedFrameId = 200;
  honesty = sq.classifyFrameHonesty(req);
  expect(honesty.honesty == PickHonesty::Stale, "pick-stale");
  req.currentPresentedFrameId = 105;
  req.presentedFrameId = 100;
  auto hit = sq.pickEntityApproximate(req, 112.94, 28.23, 0.05);
  expect(hit.ok && hit.kind == "entity", "pick-entity");

  // caps flag
  EngineConfig cfg;
  cfg.bootstrapModel = "assets/demo/models/geo_demo.glb";
  Engine engine;
  expect(static_cast<bool>(engine.initialize(cfg)), "engine-init");
  expect(engine.getCapabilities().thinSceneApi, "caps-thin-api");
  expect(static_cast<bool>(engine.shutdown()), "engine-shutdown");

  if (gFails) {
    std::cerr << "[GEOCLOUD STAGE C] FAIL count=" << gFails << "\n";
    return 1;
  }
  std::cout << "[GEOCLOUD STAGE C] PASS\n";
  return 0;
}
