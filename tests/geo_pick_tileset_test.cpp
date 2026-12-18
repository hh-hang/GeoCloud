#include "geo/geo_camera.h"
#include "geo/geo_control_protocol.h"
#include "geo/geo_pick.h"
#include "geo/presented_frame_camera.h"
#include <array>
#include <cmath>
#include <cstdio>

static int gFails = 0;
static void expect(bool ok, const char* name){
  if (!ok) { std::printf("[FAIL] %s\n", name); ++gFails; }
  else std::printf("[PASS] %s\n", name);
}

int main(){
  using namespace geo;

  // OBB → ECEF AABB (identity root).
  {
    std::array<double, 12> box{
      0, 0, 0,
      10, 0, 0,
      0, 5, 0,
      0, 0, 2
    };
    std::array<double, 16> I{
      1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1
    };
    auto aabb = tilesetObbToEcefAabb(box, I);
    expect(aabb.valid, "obb-aabb-valid");
    expect(std::fabs(aabb.min.x + 10) < 1e-9 && std::fabs(aabb.max.x - 10) < 1e-9, "obb-aabb-x");
    expect(std::fabs(aabb.min.y + 5) < 1e-9 && std::fabs(aabb.max.y - 5) < 1e-9, "obb-aabb-y");
    expect(std::fabs(aabb.min.z + 2) < 1e-9 && std::fabs(aabb.max.z - 2) < 1e-9, "obb-aabb-z");
  }

  GeoCameraController cam;
  cam.flyTo({112.94, 28.23, 0.0}, 800.0);
  PresentedFrameCameraRing ring{8};
  const std::uint64_t fid = 42;
  ring.present(makeSnapshot(cam, fid, 1280, 720, 45.0));
  auto snap = ring.lookup(fid);
  expect(snap.has_value(), "snap-present");

  const PickRay ray = screenToWorldRay(*snap, 0.5, 0.5);
  const double tBox = 120.0;
  const Ecef c{
    ray.origin.x + ray.dir.x * tBox,
    ray.origin.y + ray.dir.y * tBox,
    ray.origin.z + ray.dir.z * tBox
  };
  WorldAabb nearBox;
  nearBox.min = {c.x - 25, c.y - 25, c.z - 25};
  nearBox.max = {c.x + 25, c.y + 25, c.z + 25};
  nearBox.valid = true;

  auto hitTile = pickPresented(ring, fid, 0.5, 0.5, nullptr, &nearBox, 1);
  expect(hitTile.ok, "tileset-hit-ok");
  expect(hitTile.kind == PickHitKind::Tileset, "tileset-hit-kind");
  // Slab hit is the near face (~tBox - halfExtent), not the box center.
  expect(hitTile.t > 50.0 && hitTile.t < tBox + 5.0, "tileset-hit-t");

  auto j = geoPickResultToJson(hitTile);
  expect(j.value("kind", "") == "tileset", "json-kind-tileset");

  // Far-away AABB should lose to ellipsoid (or miss → ellipsoid).
  WorldAabb farBox = nearBox;
  farBox.min.x += 5.0e6;
  farBox.max.x += 5.0e6;
  auto hitGround = pickPresented(ring, fid, 0.5, 0.5, nullptr, &farBox, 1);
  expect(hitGround.ok, "ground-fallback-ok");
  expect(hitGround.kind == PickHitKind::Ellipsoid, "ground-fallback-ellipsoid");
  expect(hitGround.t > hitTile.t, "ground-farther-than-tileset");

  // Closest wins: near tileset vs ellipsoid.
  auto hitCompete = pickWithTilesetAabbs(*snap, 0.5, 0.5, nullptr, &nearBox, 1);
  expect(hitCompete.kind == PickHitKind::Tileset, "closest-tileset-wins");

  if (gFails) {
    std::printf("[GEOCLOUD PICK TILESET] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD PICK TILESET] PASS\n");
  return 0;
}
