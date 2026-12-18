#include "geo/proj_transform.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

static int gFails = 0;
static void expect(bool ok, const char* name){
  if (!ok) { std::printf("[FAIL] %s\n", name); ++gFails; }
  else std::printf("[PASS] %s\n", name);
}
static bool near(double a, double b, double eps){
  return std::fabs(a - b) <= eps;
}

int main(){
  using namespace geo;

  const std::string projData = defaultVcpkgProjData();
  std::printf("[PROJ_DATA] %s\n", projData.c_str());

  ProjContext ctx(projData.c_str());
  expect(ctx.ok(), "proj-context");
  if (!ctx.ok()) {
    std::printf("[GEOCLOUD PROJ] FAIL (no context)\n");
    return 1;
  }

  // Identity sanity: 4326 -> 4326 must be ellipsoid-approx and near-exact.
  {
    ProjCrsTransform id(ctx, "EPSG:4326", "EPSG:4326");
    expect(id.ok(), "4326-to-4326-create");
    if (id.ok()) {
      expect(id.honesty() == ProjHonesty::EllipsoidApprox ||
             id.honesty() == ProjHonesty::Helmert ||
             id.honesty() == ProjHonesty::Grid,
             "4326-honesty-classified");
      LonLatHeight p{116.3912, 39.9075, 50.0};
      auto r = id.forward(p);
      expect(r.ok, "4326-forward-ok");
      expect(near(r.out.lonDeg, p.lonDeg, 1e-9) && near(r.out.latDeg, p.latDeg, 1e-9),
             "4326-identity-lonlat");
      std::printf("[HONESTY] 4326->4326 tag=%s\n", projHonestyName(r.honesty));
    }
  }

  // Stage A.1 primary: EPSG:4490 (CGCS2000) <-> EPSG:4326 (WGS84).
  ProjCrsTransform toWgs(ctx, "EPSG:4490", "EPSG:4326");
  expect(toWgs.ok(), "4490-to-4326-create");
  if (!toWgs.ok()) {
    std::printf("[INFO] create error: %s\n", toWgs.error().c_str());
    std::printf("[GEOCLOUD PROJ] FAIL (cannot create 4490->4326)\n");
    return 1;
  }

  const ProjHonesty honesty = toWgs.honesty();
  std::printf("[HONESTY] 4490->4326 tag=%s\n", projHonestyName(honesty));
  std::printf("[PIPELINE]\n%s\n", toWgs.pipeline().c_str());
  expect(honesty != ProjHonesty::Unavailable, "4490-honesty-not-unavailable");

  // Do NOT claim survey accuracy. For ellipsoid-approx, expect near-identity
  // (PROJ ballpark / null between CGCS2000 geographic and WGS84 geographic).
  LonLatHeight beijing4490{116.3912, 39.9075, 50.0};
  auto fwd = toWgs.forward(beijing4490);
  expect(fwd.ok, "4490-forward-ok");
  if (fwd.ok) {
    std::printf("[FWD] lon=%.10f lat=%.10f h=%.4f honesty=%s\n",
                fwd.out.lonDeg, fwd.out.latDeg, fwd.out.h, projHonestyName(fwd.honesty));
    if (honesty == ProjHonesty::EllipsoidApprox) {
      expect(near(fwd.out.lonDeg, beijing4490.lonDeg, 1e-5) &&
             near(fwd.out.latDeg, beijing4490.latDeg, 1e-5),
             "4490-ellipsoid-approx-near-identity");
    } else if (honesty == ProjHonesty::Grid || honesty == ProjHonesty::Helmert) {
      // Grid/Helmert present: only require finite, in-China ballpark (not survey cm).
      expect(std::isfinite(fwd.out.lonDeg) && std::isfinite(fwd.out.latDeg),
             "4490-grid-finite");
      expect(fwd.out.lonDeg > 70.0 && fwd.out.lonDeg < 140.0 &&
             fwd.out.latDeg > 15.0 && fwd.out.latDeg < 55.0,
             "4490-grid-in-china-ballpark");
      std::printf("[INFO] grid/helmert shift dlon=%.6f dlat=%.6f (meters-class not asserted)\n",
                  fwd.out.lonDeg - beijing4490.lonDeg,
                  fwd.out.latDeg - beijing4490.latDeg);
    }
  }

  auto back = toWgs.inverse(fwd.out);
  expect(back.ok, "4490-inverse-ok");
  if (back.ok) {
    expect(near(back.out.lonDeg, beijing4490.lonDeg, 1e-6) &&
           near(back.out.latDeg, beijing4490.latDeg, 1e-6),
           "4490-roundtrip");
  }

  // WKT path: create from EPSG WKT-ish authority strings already covered;
  // also accept PROJJSON-less "EPSG:4326" as WKT alternative via same API.
  ProjCrsTransform fromWgs(ctx, "EPSG:4326", "EPSG:4490");
  expect(fromWgs.ok(), "4326-to-4490-create");
  if (fromWgs.ok()) {
    auto r = fromWgs.forward(beijing4490);
    expect(r.ok, "4326-to-4490-forward");
    std::printf("[HONESTY] 4326->4490 tag=%s\n", projHonestyName(fromWgs.honesty()));
  }

  // Unknown EPSG should fail cleanly (honesty unavailable).
  ProjCrsTransform bad(ctx, "EPSG:999999", "EPSG:4326");
  expect(!bad.ok(), "bad-epsg-create-fails");

  if (gFails) {
    std::printf("[GEOCLOUD PROJ] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD PROJ] PASS honesty=%s (Stage A.1; not survey-grade claim)\n",
              projHonestyName(honesty));
  return 0;
}
