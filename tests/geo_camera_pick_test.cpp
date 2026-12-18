#include "geo/ephemeris.h"
#include "geo/geo_camera.h"
#include "geo/vsg_map_camera.h"
#include "geo/geo_control_protocol.h"
#include "geo/geo_pick.h"
#include "geo/presented_frame_camera.h"
#include "terrain/terrain_engine.h"
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

static int gFails = 0;
static void expect(bool ok, const char* name){
  if (!ok) { std::printf("[FAIL] %s\n", name); ++gFails; }
  else std::printf("[PASS] %s\n", name);
}

static std::string findDemCsv(const char* argv0){
  namespace fs = std::filesystem;
  if (const char* env = std::getenv("GEOCLOUD_DEM_CSV"); env && *env && fs::exists(env)) return env;
  std::vector<fs::path> candidates;
  if (argv0) {
    fs::path base = fs::absolute(fs::path(argv0)).parent_path();
    candidates.push_back(base / ".." / ".." / "assets" / "demo" / "dem.csv");
  }
  candidates.push_back(fs::current_path() / "assets" / "demo" / "dem.csv");
  for (const auto& c : candidates) {
    std::error_code ec;
    auto canon = fs::weakly_canonical(c, ec);
    if (!ec && fs::exists(canon)) return canon.string();
  }
  return {};
}

int main(int argc, char** argv){
  using namespace geo;

  // GeoCamera orbit / flyTo / relative look-at.
  {
    GeoCameraController cam;
    cam.flyTo({112.94, 28.23, 0.0}, 1200.0);
    expect(std::fabs(cam.target.lonDeg - 112.94) < 1e-9, "cam-flyto-lon");
    expect(cam.rangeM == 1200.0, "cam-flyto-range");
    const Ecef eye0 = cam.eyeEcef();
    cam.orbit(0.2, 0.0);
    const Ecef eye1 = cam.eyeEcef();
    const double dEye = std::sqrt(
      (eye1.x-eye0.x)*(eye1.x-eye0.x)+(eye1.y-eye0.y)*(eye1.y-eye0.y)+(eye1.z-eye0.z)*(eye1.z-eye0.z));
    expect(dEye > 1.0, "cam-orbit-moves-eye");
    cam.zoom(0.5);
    expect(std::fabs(cam.rangeM - 600.0) < 1e-9, "cam-zoom-half");
    cam.panEnu(50.0, 0.0);
    expect(std::fabs(cam.target.lonDeg - 112.94) > 1e-6 || std::fabs(cam.target.latDeg - 28.23) > 1e-6,
           "cam-pan-moves-target");

    CameraRelativeOrigin origin;
    origin.setFromLonLatHeight({112.94, 28.23, 0.0});
    double ex,ey,ez,cx,cy,cz;
    cam.toRelativeLookAt(origin, ex,ey,ez, cx,cy,cz);
    const double er = std::sqrt(ex*ex+ey*ey+ez*ez);
    expect(er < 5000.0, "cam-relative-eye-local");
  }

  // presentedFrameId ring: pick must use presented, not live.
  {
    GeoCameraController live;
    live.flyTo({112.94, 28.23, 0.0}, 1500.0);
    PresentedFrameCameraRing ring(8);
    auto snap42 = makeSnapshot(live, 42);
    ring.present(snap42);
    live.orbit(1.0, 0.3); // live moves away
    expect(ring.lookup(42).has_value(), "ring-lookup-42");
    expect(!ring.lookup(99).has_value(), "ring-miss-99");

    auto hit = pickPresented(ring, 42, 0.5, 0.5, nullptr);
    expect(hit.ok, "pick-center-ok");
    expect(hit.kind == PickHitKind::Ellipsoid, "pick-ellipsoid-kind");
    expect(std::fabs(hit.llh.lonDeg - 112.94) < 0.5, "pick-center-near-target-lon");
    expect(std::fabs(hit.llh.latDeg - 28.23) < 0.5, "pick-center-near-target-lat");

    auto stale = pickPresented(ring, 7, 0.5, 0.5, nullptr);
    expect(!stale.ok && stale.error == "unknown-presentedFrameId", "pick-rejects-unknown-frame");
  }

  // Protocol JSON.
  {
    GeoCameraController cam;
    std::string err;
    Json j = Json::parse(R"({"type":"geo-camera","operation":"flyTo","lon":112.94,"lat":28.23,"heightM":10,"rangeM":800})");
    expect(applyGeoCameraJson(j, cam, err), "proto-flyto");
    expect(std::fabs(cam.rangeM - 800.0) < 1e-9 && std::fabs(cam.target.h - 10.0) < 1e-9, "proto-flyto-values");

    std::uint64_t fid = 0; double nx=0, ny=0;
    Json pj = Json::parse(R"({"type":"geo-pick","presentedFrameId":42,"normalizedScreenX":0.5,"normalizedScreenY":0.5})");
    expect(parseGeoPickJson(pj, fid, nx, ny, err) && fid == 42 && nx == 0.5, "proto-pick-parse");

    PresentedFrameCameraRing ring;
    ring.present(makeSnapshot(cam, 42));
    auto hit = pickPresented(ring, fid, nx, ny, nullptr);
    auto out = geoPickResultToJson(hit);
    expect(out["ok"] == true && out["type"] == "geo-pick-result", "proto-pick-result-json");
  }

  // Optional DEM clamp.
  {
    const std::string demPath = findDemCsv(argc > 0 ? argv[0] : nullptr);
    expect(!demPath.empty(), "dem-csv-found");
    if (!demPath.empty()) {
      terrain::LonLatBounds b{112.937, 28.227, 112.943, 28.233};
      terrain::TerrainEngine terrain;
      terrain.addProvider(std::make_shared<terrain::CsvHeightGrid>(
        terrain::CsvHeightGrid::loadFile(demPath, b, "geocloud-demo-dem")));
      GeoCameraController cam;
      cam.flyTo({112.94, 28.23, 0.0}, 1200.0);
      PresentedFrameCameraRing ring;
      ring.present(makeSnapshot(cam, 100));
      auto hit = pickPresented(ring, 100, 0.5, 0.5, &terrain);
      expect(hit.ok, "pick-dem-ok");
      expect(hit.kind == PickHitKind::Dem, "pick-dem-kind");
      expect(std::fabs(hit.llh.h - 32.0) < 2.0, "pick-dem-height-near-32");
    }
  }

  {
    VsgMapCamera a, b;
    a.bindScene({}, {});
    b.bindScene({}, {});
    a.resize(1280, 720, 45);
    a.place(0, 0, 1.6e7, 0.7, 1.25);
    b.place(120, 20, 2000, 2.2, 1.15);
    const auto distance = [](const Ecef& a, const Ecef& b) {
      return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
    };
    const auto initial = a.snapshot(1);
    const auto other = b.snapshot(1);
    const auto offset = enuToEcefDelta({1.6e7 * std::cos(1.25) * std::cos(0.7),
                                        1.6e7 * std::cos(1.25) * std::sin(0.7),
                                        1.6e7 * std::sin(1.25)}, 0, 0);
    expect(distance(initial.eyeEcef, {kWgs84.a + offset.x, offset.y, offset.z}) < 0.01,
           "map-home-uses-geocloud-ecef-viewpoint");
    expect(initial.widthPx == 1280 && initial.heightPx == 720, "map-uses-stream-viewport");
    expect(pickEllipsoid(initial, 0.5, 0.5).ok, "map-center-picks-earth");
    expect(pickEllipsoid(other, 0.5, 0.5).ok, "map-near-view-picks-earth");

    std::string error;
    using namespace std::chrono_literals;
    auto now = vsg::clock::now();
    auto ctrl = [&](Json command) {
      now += 16ms;
      command["operation"] = "controller";
      return a.apply(command, error, now);
    };

    // 1. Rotate (spin3D): surface point under cursor stays locked (within WGS84 oblateness) & preserves range, plus inertia on quick release
    {
      const auto grabbedBefore = pickEllipsoid(initial, 0.5, 0.5);
      expect(grabbedBefore.ok, "ctrl-rotate-grab-start");
      expect(ctrl({{"action", "rotate"}, {"phase", "start"}, {"nx", 0.5}, {"ny", 0.5}}), "ctrl-rotate-start");
      expect(ctrl({{"action", "rotate"}, {"phase", "move"}, {"nx", 0.58}, {"ny", 0.50},
                   {"prevNx", 0.5}, {"prevNy", 0.5}}), "ctrl-rotate-move");
      const auto lockedAtNewCursor = pickEllipsoid(a.snapshot(2), 0.58, 0.50);
      expect(lockedAtNewCursor.ok && distance(lockedAtNewCursor.ecef, grabbedBefore.ecef) < 50.0,
             "ctrl-rotate-locks-surface-point-1to1");
      const auto beforeRelease = a.snapshot(2);
      expect(ctrl({{"action", "rotate"}, {"phase", "end"}}), "ctrl-rotate-end");
      expect(a.tick(now += 16ms), "ctrl-rotate-has-inertia");
      expect(distance(a.snapshot(2).eyeEcef, beforeRelease.eyeEcef) > 1000.0, "ctrl-rotate-inertia-moves-eye");
      for (int i = 0; i < 400; ++i) { a.tick(now += 16ms); }
      expect(!a.tick(now += 16ms), "ctrl-rotate-inertia-settles");
    }

    // 2. Tilt (tilt3D): middle drag tilts around picked surface anchor without spinning horizon away
    {
      const auto preTilt = a.snapshot(3);
      const auto anchor = pickEllipsoid(preTilt, 0.5, 0.5);
      expect(anchor.ok, "ctrl-tilt-anchor-hit");
      expect(ctrl({{"action", "tilt"}, {"phase", "start"}, {"nx", 0.5}, {"ny", 0.5}}), "ctrl-tilt-start");
      expect(ctrl({{"action", "tilt"}, {"phase", "move"}, {"nx", 0.55}, {"ny", 0.38},
                   {"prevNx", 0.5}, {"prevNy", 0.5}}), "ctrl-tilt-move");
      const auto tilted = a.snapshot(3);
      expect(distance(tilted.eyeEcef, preTilt.eyeEcef) > 1000.0, "ctrl-tilt-moves-eye");
      expect(distance(tilted.centerEcef, anchor.ecef) < 50.0, "ctrl-tilt-pivots-around-anchor");
      expect(ctrl({{"action", "tilt"}, {"phase", "end"}}), "ctrl-tilt-end");
    }

    // 3. Look (look3D): Shift+left drag rotates view around fixed eye position
    {
      const auto preLook = a.snapshot(4);
      expect(ctrl({{"action", "look"}, {"phase", "start"}, {"nx", 0.5}, {"ny", 0.5}}), "ctrl-look-start");
      expect(ctrl({{"action", "look"}, {"phase", "move"}, {"nx", 0.6}, {"ny", 0.52},
                   {"prevNx", 0.5}, {"prevNy", 0.5}}), "ctrl-look-move");
      const auto looked = a.snapshot(4);
      expect(distance(looked.eyeEcef, preLook.eyeEcef) < 1e-6, "ctrl-look-keeps-eye-fixed");
      expect(distance(looked.centerEcef, preLook.centerEcef) > 1000.0, "ctrl-look-rotates-target");
      expect(ctrl({{"action", "look"}, {"phase", "end"}}), "ctrl-look-end");
    }

    // 4. Right drag zoom & wheel zoom + minimumZoomDistance / inertia
    {
      a.place(0, 0, 10000, 0.7, 1.25);
      const auto preDragZoom = a.snapshot(5);
      expect(ctrl({{"action", "zoom"}, {"phase", "start"}, {"nx", 0.5}, {"ny", 0.5}}), "ctrl-zoom-start");
      expect(ctrl({{"action", "zoom"}, {"phase", "move"}, {"nx", 0.5}, {"ny", 0.4},
                   {"prevNx", 0.5}, {"prevNy", 0.5}}), "ctrl-zoom-drag-up-in");
      const auto dragged = a.snapshot(5);
      expect(dragged.rangeM < preDragZoom.rangeM, "ctrl-right-drag-up-zooms-in");
      expect(ctrl({{"action", "zoom"}, {"phase", "end"}}), "ctrl-zoom-end");
      expect(a.tick(now += 16ms) && a.snapshot(5).rangeM < dragged.rangeM, "ctrl-zoom-continues-on-release");

      a.place(0, 0, 10000, 0.7, 1.25);
      const Json wheel{{"operation", "controller"}, {"action", "zoom"}, {"phase", "wheel"},
                       {"nx", 0.5}, {"ny", 0.5}, {"delta", 0.1}};
      expect(a.apply(wheel, error, now), "ctrl-wheel-input");
      expect(a.snapshot(5).rangeM < 10000.0, "ctrl-wheel-responds-immediately");
      const auto immediateRange = a.snapshot(5).rangeM;
      a.tick(now += 600ms);
      const auto settledRange = a.snapshot(5).rangeM;
      expect(settledRange < immediateRange, "ctrl-wheel-has-inertia");
      for (int i = 0; i < 40; ++i) { a.tick(now += 16ms); }
      expect(!a.tick(now += 16ms), "ctrl-wheel-inertia-settles");
    }

    // 5. Pause before release kills inertia
    {
      a.place(0, 0, 10000, 0.7, 1.25);
      expect(ctrl({{"action", "rotate"}, {"phase", "start"}, {"nx", 0.5}, {"ny", 0.5}}), "ctrl-slow-down");
      expect(ctrl({{"action", "rotate"}, {"phase", "move"}, {"nx", 0.55}, {"ny", 0.5},
                   {"prevNx", 0.5}, {"prevNy", 0.5}}), "ctrl-slow-move");
      now += 150ms;
      expect(ctrl({{"action", "rotate"}, {"phase", "end"}}), "ctrl-slow-up");
      expect(!a.tick(now += 16ms), "ctrl-release-after-pause-stays-still");
    }

    // 6. controllerConfig limits & flyTo cancels inertia
    {
      expect(a.apply(Json{{"operation", "controllerConfig"}, {"minimumZoomDistance", 50.0}}, error, now),
             "ctrl-config-min-zoom");
      expect(a.apply(Json{{"operation", "flyTo"}, {"lon", 33.0}, {"lat", 12.0}, {"rangeM", 1.0}}, error, now),
             "ctrl-flyto-input");
      expect(!a.tick(now += 16ms), "ctrl-flyto-cancels-inertia");
      const auto reset = a.snapshot(6);
      const auto hit = pickEllipsoid(reset, 0.5, 0.5);
      expect(reset.rangeM >= 50.0 && hit.ok && std::abs(hit.llh.lonDeg - 33.0) < 0.01,
             "ctrl-flyto-and-range-limit");
      expect(distance(b.snapshot(6).eyeEcef, other.eyeEcef) == 0, "ctrl-sessions-are-independent");
    }

    a.resize(1920, 1080, 45);
    b.resize(720, 1080, 45);
    a.setOverview(0, 0, 1.6e7);
    b.setOverview(-15, -30, 1.6e7);
    const auto overviewA = a.snapshot(7);
    const auto overviewB = b.snapshot(7);
    const auto isCentered = [](const GeoCameraSnapshot& view) {
      const auto ray = screenToWorldRay(view, 0.5, 0.5);
      const auto toEarth = normalizeEcef({-ray.origin.x, -ray.origin.y, -ray.origin.z});
      const auto cross = crossEcef(ray.dir, toEarth);
      return std::hypot(cross.x, cross.y, cross.z) < 1e-8 && dotEcef(ray.dir, toEarth) > 0;
    };
    const auto hasMargin = [](const GeoCameraSnapshot& view) {
      return !pickEllipsoid(view, 0.04, 0.5).ok && !pickEllipsoid(view, 0.96, 0.5).ok &&
             !pickEllipsoid(view, 0.5, 0.04).ok && !pickEllipsoid(view, 0.5, 0.96).ok;
    };
    expect(isCentered(overviewA) && isCentered(overviewB), "map-overview-centers-earth-in-both-views");
    expect(hasMargin(overviewA) && hasMargin(overviewB), "map-overview-fits-landscape-and-narrow-view");
    const auto overviewHit = pickEllipsoid(overviewB, 0.5, 0.5);
    expect(overviewHit.ok && distance(overviewHit.ecef, lonLatHeightToEcef({-15, -30, 0})) < 0.1,
           "map-overview-keeps-its-center-ray-on-the-surface-pivot");
    expect(distance(overviewA.eyeEcef, overviewB.eyeEcef) > 1000, "map-overview-keeps-per-session-viewpoints");

    expect(a.apply(Json{{"operation", "controller"}, {"action", "zoom"}, {"phase", "wheel"},
                        {"nx", 0.5}, {"ny", 0.5}, {"delta", -0.05}}, error, now += 16ms),
           "map-overview-before-reset-zoom");
    expect(a.apply(Json{{"operation", "overview"}}, error, now += 16ms), "map-overview-reset-command");
    expect(!a.tick(now += 16ms) && distance(a.snapshot(8).eyeEcef, overviewA.eyeEcef) < 0.1,
           "map-overview-reset-restores-opening-pose-and-stops-inertia");
    expect(distance(b.snapshot(8).eyeEcef, overviewB.eyeEcef) == 0, "map-overview-reset-affects-one-session");

    // 7. Regression: zooming off-center from global view down near ground must keep zero horizon roll
    {
      a.setOverview(0, 0, 1.6e7);
      for (int i = 0; i < 16; ++i) {
        expect(a.apply(Json{{"operation", "controller"}, {"action", "zoom"}, {"phase", "wheel"},
                            {"nx", 0.78}, {"ny", 0.28}, {"delta", 0.18}}, error, now += 16ms),
               "ctrl-offcenter-zoom-step");
      }
      for (int i = 0; i < 30; ++i) { a.tick(now += 16ms); }
      const auto lowSnap = a.snapshot(9);
      const Ecef fwd = normalizeEcef({lowSnap.centerEcef.x - lowSnap.eyeEcef.x,
                                      lowSnap.centerEcef.y - lowSnap.eyeEcef.y,
                                      lowSnap.centerEcef.z - lowSnap.eyeEcef.z});
      const Ecef right = normalizeEcef(crossEcef(fwd, lowSnap.upEcef));
      const double a2 = kWgs84.a * kWgs84.a;
      const double b2 = kWgs84.b() * kWgs84.b();
      const Ecef nEye = normalizeEcef({lowSnap.eyeEcef.x / a2, lowSnap.eyeEcef.y / a2, lowSnap.eyeEcef.z / b2});
      const double rollError = std::abs(dotEcef(right, nEye));
      expect(rollError < 1e-6, "ctrl-zoom-offcenter-preserves-level-horizon");
    }

    // 8. Regression: loaded terrain query prevents zooming below mountain peak height
    {
      double peakHeightM = 2500.0;
      a.setSurfaceQuery({
        [&](const Ecef& origin, const Ecef& dir) -> std::optional<Ecef> {
          Ellipsoid raised{kWgs84.a + peakHeightM, kWgs84.f};
          auto t = intersectEllipsoidT({origin, dir}, raised);
          if (!t) return std::nullopt;
          return Ecef{origin.x + dir.x * *t, origin.y + dir.y * *t, origin.z + dir.z * *t};
        },
        [&](double, double) -> std::optional<double> { return peakHeightM; },
      });
      expect(a.apply(Json{{"operation", "controllerConfig"}, {"minimumZoomDistance", 10.0}}, error, now),
             "ctrl-terrain-config-min-zoom");
      a.place(90.0, 28.0, 6000.0, 0.0, 1.0);
      for (int i = 0; i < 12; ++i) {
        expect(a.apply(Json{{"operation", "controller"}, {"action", "zoom"}, {"phase", "wheel"},
                            {"nx", 0.5}, {"ny", 0.5}, {"delta", 0.35}}, error, now += 16ms),
               "ctrl-terrain-zoom-step");
      }
      for (int i = 0; i < 40; ++i) { a.tick(now += 16ms); }
      const auto eyeLlh = ecefToLonLatHeight(a.snapshot(10).eyeEcef);
      expect(eyeLlh.h >= peakHeightM + 10.0 - 1e-3, "ctrl-terrain-surface-prevents-underground");

      // Late terrain refinement raising surface underneath camera rescues eye on next tick
      peakHeightM = eyeLlh.h + 500.0;
      expect(a.tick(now += 16ms), "ctrl-terrain-late-load-updates-camera");
      expect(ecefToLonLatHeight(a.snapshot(11).eyeEcef).h >= peakHeightM + 10.0 - 1e-3,
             "ctrl-terrain-late-load-rescues-above-ground");
    }

    // 9. Regression: closed circular drag loop with UNIT_Z constraint accumulates zero roll twist
    {
      a.setSurfaceQuery({});
      a.setOverview(0, 0, 1.6e7);
      const std::array<std::pair<double, double>, 5> loop{{{0.5, 0.5}, {0.62, 0.5}, {0.62, 0.62}, {0.5, 0.62}, {0.5, 0.5}}};
      for (int c = 0; c < 3; ++c) {
        expect(ctrl({{"action", "rotate"}, {"phase", "start"}, {"nx", loop[0].first}, {"ny", loop[0].second}}),
               "ctrl-loop-start");
        for (size_t i = 1; i < loop.size(); ++i) {
          expect(ctrl({{"action", "rotate"}, {"phase", "move"},
                       {"nx", loop[i].first}, {"ny", loop[i].second},
                       {"prevNx", loop[i - 1].first}, {"prevNy", loop[i - 1].second}}),
                 "ctrl-loop-step");
        }
        now += 150ms;
        expect(ctrl({{"action", "rotate"}, {"phase", "end"}}), "ctrl-loop-end");
      }
      const auto loopSnap = a.snapshot(12);
      const Ecef fwd = normalizeEcef({loopSnap.centerEcef.x - loopSnap.eyeEcef.x,
                                      loopSnap.centerEcef.y - loopSnap.eyeEcef.y,
                                      loopSnap.centerEcef.z - loopSnap.eyeEcef.z});
      const Ecef right = normalizeEcef(crossEcef(fwd, loopSnap.upEcef));
      const double a2 = kWgs84.a * kWgs84.a;
      const double b2 = kWgs84.b() * kWgs84.b();
      const Ecef nEye = normalizeEcef({loopSnap.eyeEcef.x / a2, loopSnap.eyeEcef.y / a2, loopSnap.eyeEcef.z / b2});
      expect(std::abs(dotEcef(right, nEye)) < 0.005, "ctrl-rotate-loop-zero-roll");
    }

    // 10. Astronomical ephemeris sanity checks (solstices, equinox, Beijing noon, Moon motion)
    {
      constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
      auto subsolarLonLatDeg = [&](double unixSec) {
        const auto c = geo::computeCelestialState(unixSec);
        const double latDeg = std::asin(std::clamp(c.sunEcef[2], -1.0, 1.0)) * kRadToDeg;
        const double lonDeg = std::atan2(c.sunEcef[1], c.sunEcef[0]) * kRadToDeg;
        return std::pair<double, double>{lonDeg, latDeg};
      };
      // 2026-06-21T12:00:00Z (Summer Solstice, Greenwich noon)
      const auto june = subsolarLonLatDeg(1782043200.0);
      expect(std::abs(june.second - 23.44) < 0.5, "ephemeris-june-solstice-lat");
      expect(std::abs(june.first) < 4.0, "ephemeris-greenwich-noon-lon");
      // 2026-12-21T12:00:00Z (Winter Solstice)
      const auto dec = subsolarLonLatDeg(1797854400.0);
      expect(std::abs(dec.second + 23.44) < 0.5, "ephemeris-dec-solstice-lat");
      // 2026-03-20T12:00:00Z (March Equinox)
      const auto mar = subsolarLonLatDeg(1774008000.0);
      expect(std::abs(mar.second) < 0.5, "ephemeris-march-equinox-lat");
      // 2026-06-21T04:00:00Z (Beijing 12:00 CST -> subsolar lon near +120E)
      const auto bj = subsolarLonLatDeg(1782014400.0);
      expect(std::abs(bj.first - 120.0) < 4.0, "ephemeris-beijing-noon-lon");
      // Moon vector normalized and advances relative to stars over 1 day
      const auto c0 = geo::computeCelestialState(1782043200.0);
      const auto c1 = geo::computeCelestialState(1782043200.0 + 86400.0);
      const double mLen = std::sqrt(c0.moonEcef[0] * c0.moonEcef[0] +
                                    c0.moonEcef[1] * c0.moonEcef[1] +
                                    c0.moonEcef[2] * c0.moonEcef[2]);
      expect(std::abs(mLen - 1.0) < 1e-6, "ephemeris-moon-unit-length");
      const double mDot = c0.moonEcef[0] * c1.moonEcef[0] +
                          c0.moonEcef[1] * c1.moonEcef[1] +
                          c0.moonEcef[2] * c1.moonEcef[2];
      expect(mDot < 0.995, "ephemeris-moon-advances-daily");
    }

    // 11. Regression: off-center zoom in & out from nadir overview must NOT spin globe around screen center
    {
      a.setSurfaceQuery({});
      a.resize(1280, 720, 45);
      a.setOverview(0, 0, 1.6e7);
      double minNorthDot = 1.0;
      auto checkNorthAlignment = [&]() {
        const auto s = a.snapshot(13);
        const auto llh = ecefToLonLatHeight(s.eyeEcef);
        const Ecef localNorth = normalizeEcef(enuToEcefDelta({0.0, 1.0, 0.0}, llh.lonDeg, llh.latDeg));
        minNorthDot = std::min(minNorthDot, dotEcef(normalizeEcef(s.upEcef), localNorth));
      };
      for (int i = 0; i < 10; ++i) {
        expect(a.apply(Json{{"operation", "controller"}, {"action", "zoom"}, {"phase", "wheel"},
                            {"nx", 0.72}, {"ny", 0.34}, {"arcLengthPx", 15.7}, {"height", 720}}, error, now += 16ms),
               "ctrl-zoom-no-spin-in");
        for (int k = 0; k < 4; ++k) { a.tick(now += 16ms); checkNorthAlignment(); }
      }
      for (int i = 0; i < 6; ++i) {
        expect(a.apply(Json{{"operation", "controller"}, {"action", "zoom"}, {"phase", "wheel"},
                            {"nx", 0.30}, {"ny", 0.65}, {"arcLengthPx", -15.7}, {"height", 720}}, error, now += 16ms),
               "ctrl-zoom-no-spin-out");
        for (int k = 0; k < 4; ++k) { a.tick(now += 16ms); checkNorthAlignment(); }
      }
      expect(minNorthDot > 0.92, "ctrl-zoom-offcenter-no-screen-center-spin");
    }

    // 12. Regression: CesiumJS smooth wheel inertia (first frame is a gentle fraction, majority glides smoothly)
    {
      a.place(0, 0, 50000.0, 0.7, 1.25);
      const double startRange = a.snapshot(14).rangeM;
      expect(a.apply(Json{{"operation", "controller"}, {"action", "zoom"}, {"phase", "wheel"},
                          {"nx", 0.5}, {"ny", 0.5}, {"arcLengthPx", 15.7}, {"height", 720}}, error, now += 16ms),
             "ctrl-smooth-wheel-start");
      const double afterFirst = a.snapshot(14).rangeM;
      int glideFrames = 0;
      for (int i = 0; i < 80; ++i) {
        if (a.tick(now += 16ms)) ++glideFrames;
      }
      const double afterGlide = a.snapshot(14).rangeM;
      const double firstStep = startRange - afterFirst;
      const double totalStep = startRange - afterGlide;
      expect(firstStep > 0.0 && totalStep > firstStep * 2.0 && glideFrames >= 15,
             "ctrl-wheel-smooth-cesiumjs-glide");

      // Slow drag (>= 0.4s) stops immediately on release without unwanted inertia drift
      expect(ctrl({{"action", "rotate"}, {"phase", "start"}, {"nx", 0.5}, {"ny", 0.5}}), "ctrl-long-drag-start");
      now += 450ms;
      expect(ctrl({{"action", "rotate"}, {"phase", "move"}, {"nx", 0.54}, {"ny", 0.5},
                   {"prevNx", 0.5}, {"prevNy", 0.5}}), "ctrl-long-drag-move");
      expect(ctrl({{"action", "rotate"}, {"phase", "end"}}), "ctrl-long-drag-end");
      expect(!a.tick(now += 16ms), "ctrl-long-drag-no-inertia");
    }
  }

  if (gFails) {
    std::printf("[GEOCLOUD CAMERA PICK] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD CAMERA PICK] PASS\n");
  return 0;
}
