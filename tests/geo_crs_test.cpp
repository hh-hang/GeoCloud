#include "geo/camera_relative_origin.h"
#include "geo/coordinate_system.h"
#include "geo/geo_transform.h"
#include <GeographicLib/Geocentric.hpp>
#include <GeographicLib/LocalCartesian.hpp>
#include <GeographicLib/Constants.hpp>
#include <cmath>
#include <cstdio>
#include <cstdlib>

static int gFails = 0;

static void expect(bool ok, const char* name){
  if (!ok) {
    std::printf("[FAIL] %s\n", name);
    ++gFails;
  } else {
    std::printf("[PASS] %s\n", name);
  }
}

static bool near(double a, double b, double eps){
  return std::fabs(a - b) <= eps;
}

int main(){
  using namespace geo;

  // Conventions: unknown CRS must stay Unknown (no silent WGS84 default).
  CrsDescriptor unknown;
  expect(unknown.horizontal == HorizontalCrs::Unknown, "crs-unknown-default");
  expect(!unknown.hasHorizontal(), "crs-unknown-hasHorizontal-false");

  // EPSG metadata wiring (algorithm accuracy != survey accuracy).
  CrsDescriptor epsg4326;
  epsg4326.horizontal = HorizontalCrs::Wgs84Geographic;
  epsg4326.vertical = VerticalDatum::Ellipsoidal;
  epsg4326.epsg = 4326;
  expect(epsg4326.epsg == 4326 && epsg4326.horizontal == HorizontalCrs::Wgs84Geographic,
         "epsg-4326-wgs84-geographic");

  CrsDescriptor epsg4978;
  epsg4978.horizontal = HorizontalCrs::Wgs84Ecef;
  epsg4978.vertical = VerticalDatum::Ellipsoidal;
  epsg4978.epsg = 4978;
  expect(epsg4978.epsg == 4978 && epsg4978.horizontal == HorizontalCrs::Wgs84Ecef,
         "epsg-4978-wgs84-ecef");

  CrsDescriptor epsg4490;
  epsg4490.horizontal = HorizontalCrs::Cgcs2000Geographic;
  epsg4490.vertical = VerticalDatum::Ellipsoidal;
  epsg4490.epsg = 4490;
  expect(epsg4490.epsg == 4490 && epsg4490.horizontal == HorizontalCrs::Cgcs2000Geographic,
         "epsg-4490-cgcs2000-geographic");

  // Equator Greenwich on ellipsoid surface.
  LonLatHeight eq{0.0, 0.0, 0.0};
  Ecef e0 = lonLatHeightToEcef(eq);
  expect(near(e0.x, kWgs84.a, 1e-6) && near(e0.y, 0.0, 1e-6) && near(e0.z, 0.0, 1e-3),
         "llh-to-ecef-equator");

  // North pole.
  LonLatHeight np{0.0, 90.0, 0.0};
  Ecef ep = lonLatHeightToEcef(np);
  expect(near(ep.x, 0.0, 1e-3) && near(ep.y, 0.0, 1e-3) && near(ep.z, kWgs84.b(), 1e-3),
         "llh-to-ecef-north-pole");

  // Round-trip mid-latitude (algorithm error only; not survey accuracy).
  LonLatHeight mid{116.3912, 39.9075, 50.0}; // near Beijing, synthetic
  Ecef em = lonLatHeightToEcef(mid);
  LonLatHeight back = ecefToLonLatHeight(em);
  expect(near(back.lonDeg, mid.lonDeg, 1e-8) &&
         near(back.latDeg, mid.latDeg, 1e-8) &&
         near(back.h, mid.h, 1e-4),
         "ecef-roundtrip-beijing-ish");

  // Date line: lon +/-180 same ECEF point on equator.
  Ecef east = lonLatHeightToEcef({180.0, 0.0, 0.0});
  Ecef west = lonLatHeightToEcef({-180.0, 0.0, 0.0});
  expect(near(east.x, west.x, 1e-6) && near(east.y, west.y, 1e-6) && near(east.z, west.z, 1e-6),
         "dateline-lon-pm180-same-ecef");

  // ENU: east step from lon=0 lat=0.
  Ecef origin = lonLatHeightToEcef({0.0, 0.0, 0.0});
  const Ecef dEast = enuToEcefDelta({100.0, 0.0, 0.0}, 0.0, 0.0);
  Ecef eastPt{origin.x + dEast.x, origin.y + dEast.y, origin.z + dEast.z};
  Ecef d{eastPt.x - origin.x, eastPt.y - origin.y, eastPt.z - origin.z};
  Enu enu = ecefDeltaToEnu(d, 0.0, 0.0);
  expect(near(enu.e, 100.0, 1e-6) && near(enu.n, 0.0, 1e-4) && near(enu.u, 0.0, 1e-4),
         "enu-east-100m-at-equator");

  // Offset vertical datum must remain tagged Offset (not Orthometric).
  CrsDescriptor offsetCrs;
  offsetCrs.horizontal = HorizontalCrs::Wgs84Geographic;
  offsetCrs.vertical = VerticalDatum::Offset;
  offsetCrs.verticalOffsetM = 12.5;
  expect(offsetCrs.vertical == VerticalDatum::Offset &&
         offsetCrs.vertical != VerticalDatum::Orthometric,
         "vertical-offset-not-orthometric");

  // --- GeographicLib independent reference (locked dep) ---
  const auto& earth = GeographicLib::Geocentric::WGS84();
  double gx=0, gy=0, gz=0;
  earth.Forward(mid.latDeg, mid.lonDeg, mid.h, gx, gy, gz);
  expect(near(em.x, gx, 1e-4) && near(em.y, gy, 1e-4) && near(em.z, gz, 1e-4),
         "geo-vs-geographiclib-wgs84-ecef");

  double latB=0, lonB=0, hB=0;
  earth.Reverse(gx, gy, gz, latB, lonB, hB);
  LonLatHeight oursBack = ecefToLonLatHeight({gx, gy, gz});
  expect(near(oursBack.latDeg, latB, 1e-9) &&
         near(oursBack.lonDeg, lonB, 1e-9) &&
         near(oursBack.h, hB, 1e-6),
         "geo-vs-geographiclib-wgs84-reverse");

  GeographicLib::LocalCartesian local(mid.latDeg, mid.lonDeg, mid.h, earth);
  double le=0, ln=0, lu=0;
  // Point 100m east in our ENU of mid -> ECEF -> geodetic (GeographicLib) -> LocalCartesian ENU.
  Ecef midEcef = lonLatHeightToEcef(mid);
  Ecef delta = enuToEcefDelta({100.0, 0.0, 0.0}, mid.lonDeg, mid.latDeg);
  Ecef p2{midEcef.x + delta.x, midEcef.y + delta.y, midEcef.z + delta.z};
  double lat2=0, lon2=0, h2=0;
  earth.Reverse(p2.x, p2.y, p2.z, lat2, lon2, h2);
  local.Forward(lat2, lon2, h2, le, ln, lu);
  expect(near(le, 100.0, 1e-3) && near(ln, 0.0, 1e-2) && near(lu, 0.0, 1e-2),
         "geo-enu-vs-geographiclib-localcartesian");

  // CGCS2000 / GRS80 ellipsoid vs GeographicLib custom Geocentric.
  // Note: EPSG:4490 datum shifts vs EPSG:4326 require PROJ; this is ellipsoid-only.
  const double grs80_f = 1.0 / 298.257222101;
  GeographicLib::Geocentric cgcsEarth(GeographicLib::Constants::GRS80_a(),
                                      grs80_f);
  LonLatHeight sample{121.4737, 31.2304, 10.0}; // Shanghai-ish synthetic
  Ecef oursCgcs = lonLatHeightToEcef(sample, kCgcs2000);
  double cx=0, cy=0, cz=0;
  cgcsEarth.Forward(sample.latDeg, sample.lonDeg, sample.h, cx, cy, cz);
  expect(near(oursCgcs.x, cx, 1e-4) && near(oursCgcs.y, cy, 1e-4) && near(oursCgcs.z, cz, 1e-4),
         "cgcs2000-ellipsoid-vs-geographiclib-grs80");

  // Same lon/lat: WGS84 vs CGCS2000 ellipsoids differ at mm-class (f differs; not datum grid).
  Ecef wgsSame = lonLatHeightToEcef(sample, kWgs84);
  const double dEcef = std::sqrt(
    (wgsSame.x - oursCgcs.x) * (wgsSame.x - oursCgcs.x) +
    (wgsSame.y - oursCgcs.y) * (wgsSame.y - oursCgcs.y) +
    (wgsSame.z - oursCgcs.z) * (wgsSame.z - oursCgcs.z));
  expect(dEcef > 1e-6 && dEcef < 0.5,
         "wgs84-vs-cgcs2000-ellipsoid-delta-mm-class");

  // --- Session camera-relative origin (Stage A gate) ---
  CameraRelativeOrigin originA;
  originA.setFromLonLatHeight({116.3912, 39.9075, 100.0});
  CameraRelativeOrigin originB;
  originB.setFromLonLatHeight({121.4737, 31.2304, 80.0}); // different session
  expect(originA.revision == 1 && originB.revision == 1 &&
         !(near(originA.ecef.x, originB.ecef.x, 1.0)),
         "camera-origin-per-session-independent");

  const std::string keyA = sharedContentKey("tileset", "D:/data/tile.glb", 7);
  const std::string keyB = sharedContentKey("tileset", "D:/data/tile.glb", 7);
  expect(keyA == keyB, "shared-content-key-ignores-camera-origin");
  // Shared identity must not embed ECEF origin coordinates (revision alone can collide with "dev7").
  char ecefBuf[64];
  std::snprintf(ecefBuf, sizeof(ecefBuf), "%.3f", originA.ecef.x);
  expect(keyA.find(ecefBuf) == std::string::npos &&
         keyA.find("CameraRelative") == std::string::npos,
         "shared-content-key-no-origin-fields");

  LonLatHeight feature{116.40, 39.91, 50.0};
  Ecef featureEcef = lonLatHeightToEcef(feature);
  Vec3f relA = toCameraRelativeFloat(featureEcef, originA);
  Vec3f relB = toCameraRelativeFloat(featureEcef, originB);
  expect(!(near(relA.x, relB.x, 1.0f) && near(relA.y, relB.y, 1.0f) && near(relA.z, relB.z, 1.0f)),
         "same-feature-different-session-relative-float");

  // Absolute float ECEF loses meters of precision at Earth scale; relative float stays fine.
  const double absErr = floatAbsEcefErrorMeters(featureEcef);
  const double relErr = floatRelativeErrorMeters(featureEcef, originA);
  expect(absErr > 0.05, "float-absolute-ecef-loses-precision");
  expect(relErr < 0.01, "float-camera-relative-keeps-cm-class");
  expect(relErr * 10.0 < absErr, "camera-relative-float-beats-absolute-ecef-float");

  // Re-set origin bumps revision only; shared key unchanged.
  const std::uint64_t revBefore = originA.revision;
  originA.set(originA.ecef); // same position, still a set()
  expect(originA.revision == revBefore + 1, "origin-set-bumps-revision");
  expect(sharedContentKey("tileset", "D:/data/tile.glb", 7) == keyA,
         "origin-set-does-not-change-shared-key");

  if (gFails) {
    std::printf("[GEOCLOUD CRS] FAIL fails=%d\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD CRS] PASS (GeographicLib %d.%d.%d locked; Stage A origin gate)\n",
              GEOGRAPHICLIB_VERSION_MAJOR,
              GEOGRAPHICLIB_VERSION_MINOR,
              GEOGRAPHICLIB_VERSION_PATCH);
  return 0;
}
