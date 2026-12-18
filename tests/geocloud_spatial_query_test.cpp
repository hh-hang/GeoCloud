#include "geocloud/spatial_query.hpp"
#include <cmath>
#include <iostream>
#include <string>
#include <utility>

namespace {
int failures = 0;
void expect(bool condition, const char* label) {
  std::cout << (condition ? "[PASS] " : "[FAIL] ") << label << '\n';
  if (!condition) ++failures;
}
}

int main() {
  using namespace geocloud;
  EntityCollection entities;
  const std::string nearestId = "nearest-" + std::string(256, 'n');
  auto add = [&](std::string id, double lon, bool visible = true,
                 EntityScope scope = EntityScope::Shared,
                 EntityKind kind = EntityKind::Point) {
    Entity entity;
    entity.id = std::move(id);
    entity.kind = kind;
    entity.lon = lon;
    entity.lat = 28.23;
    entity.heightM = 123.5;
    entity.visible = visible;
    entity.scope = scope;
    if (scope == EntityScope::Session) entity.sessionId = "private";
    Entity saved;
    expect(static_cast<bool>(entities.add(std::move(entity), saved)), "add-fixture");
  };
  add("farther", 112.945);
  add(nearestId, 112.941);
  add("hidden", 112.94, false);
  add("private", 112.94, true, EntityScope::Session);
  add("polygon", 112.94, true, EntityScope::Shared, EntityKind::Polygon);

  PickRequest request;
  request.presentedFrameId = 100;
  request.currentPresentedFrameId = 100;
  SpatialQueryEngine query(&entities);
  // A long ID forces heap allocation, so AddressSanitizer detects a freed snapshot.
  auto hit = query.pickEntityApproximate(request, 112.94, 28.23, 0.01);
  expect(hit.ok && hit.kind == "entity" && hit.entityId == nearestId, "nearest-visible-shared-entity");
  expect(std::abs(hit.lon - 112.941) < 1e-9 && std::abs(hit.lat - 28.23) < 1e-9 &&
         std::abs(hit.heightM - 123.5) < 1e-9, "selected-entity-coordinates");
  expect(hit.honesty == PickHonesty::Approximate, "entity-pick-remains-approximate");
  expect(static_cast<bool>(entities.remove(nearestId)), "remove-selected-entity");
  expect(hit.entityId == nearestId, "returned-hit-owns-its-id");

  auto miss = query.pickEntityApproximate(request, 0, 0);
  expect(!miss.ok && miss.kind == "none", "outside-search-distance");
  EntityCollection empty;
  auto emptyHit = SpatialQueryEngine(&empty).pickEntityApproximate(request, 112.94, 28.23);
  expect(!emptyHit.ok && emptyHit.kind == "none", "empty-collection");
  auto unbound = SpatialQueryEngine().pickEntityApproximate(request, 112.94, 28.23);
  expect(!unbound.ok && unbound.kind == "none", "unbound-collection");

  request.currentPresentedFrameId = 200;
  auto stale = query.pickEntityApproximate(request, 112.94, 28.23);
  expect(!stale.ok && stale.honesty == PickHonesty::Stale, "stale-frame-rejected");
  request.presentedFrameId.reset();
  auto missing = query.pickEntityApproximate(request, 112.94, 28.23);
  expect(!missing.ok && missing.honesty == PickHonesty::Unavailable, "missing-frame-rejected");
  return failures ? 1 : 0;
}
