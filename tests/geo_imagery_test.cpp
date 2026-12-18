#include "geo/geo_layer_protocol.h"
#include "globe/globe_mesh.h"
#include "imagery/bake_texture.h"
#include "imagery/imagery_engine.h"
#include "terrain/terrain_engine.h"
#if defined(GEOCLOUD_HAS_GDAL) && GEOCLOUD_HAS_GDAL
#include "imagery/geotiff_imagery_provider.h"
#endif
#include <cmath>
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

static std::string findImageryTif(const char* argv0){
  namespace fs = std::filesystem;
  if (const char* env = std::getenv("GEOCLOUD_IMAGERY_TIF"); env && *env && fs::exists(env)) return env;
  std::vector<fs::path> candidates;
  if (argv0) {
    fs::path base = fs::absolute(fs::path(argv0)).parent_path();
    candidates.push_back(base / ".." / ".." / "assets" / "demo" / "imagery.tif");
  }
  candidates.push_back(fs::current_path() / "assets" / "demo" / "imagery.tif");
  for (const auto& c : candidates) {
    std::error_code ec;
    auto canon = fs::weakly_canonical(c, ec);
    if (!ec && fs::exists(canon)) return canon.string();
  }
  return {};
}

int main(int argc, char** argv){
  using namespace globe;
  using namespace imagery;
  using namespace terrain;
#if !defined(GEOCLOUD_HAS_GDAL) || !GEOCLOUD_HAS_GDAL
  std::printf("[SKIP] GEOCLOUD_HAS_GDAL not set\n");
  std::printf("[GEOCLOUD IMAGERY] PASS (skipped-no-gdal)\n");
  return 0;
#else
  const std::string path = findImageryTif(argc > 0 ? argv[0] : nullptr);
  expect(!path.empty(), "imagery-tif-found");
  if (path.empty()) {
    std::printf("[GEOCLOUD IMAGERY] FAIL (missing fixture)\n");
    return 1;
  }

  auto img = std::make_shared<GeoTiffImageryProvider>(path, "geocloud-demo-imagery");
  expect(img->cols() == 65 && img->rows() == 65, "imagery-65x65");
  expect(img->bands() >= 3, "imagery-rgb-bands");
  expect(img->pixelIsPoint(), "imagery-pixel-is-point");

  ImageryEngine eng;
  eng.addProvider(img);

  const auto b = img->bounds();
  const double lonC = 0.5 * (b.westDeg + b.eastDeg);
  const double latC = 0.5 * (b.southDeg + b.northDeg);
  auto c = eng.sampleColor(lonC, latC);
  expect(c.status == ColorStatus::Ok, "imagery-center-ok");
  expect(c.source == ColorSourceKind::GeoTiff, "imagery-center-tag");
  expect(c.rgba.r == 255 && c.rgba.g == 128 && c.rgba.b == 0, "imagery-center-rgb-255-128-0");
  expect(c.crs == geo::HorizontalCrs::Wgs84Geographic, "imagery-wgs84-crs");

  auto res = eng.queryImageryResolution(lonC, latC);
  expect(res.ok && res.approxMeters > 0, "imagery-resolution-ok");

  auto oob = eng.sampleColor(120.0, 30.0);
  expect(oob.status == ColorStatus::Ok && oob.source == ColorSourceKind::SolidFallback, "imagery-oob-solid-fallback");

  auto batch = eng.sampleColorBatch({{lonC, latC}, {120.0, 30.0}});
  expect(batch.size() == 2 && batch[0].source == ColorSourceKind::GeoTiff
         && batch[1].source == ColorSourceKind::SolidFallback, "imagery-batch-mixed");

  // Corner should be checker red or blue (not center orange).
  auto nw = eng.sampleColor(b.westDeg, b.northDeg);
  expect(nw.status == ColorStatus::Ok, "imagery-nw-ok");
  expect(!(nw.rgba.r == 255 && nw.rgba.g == 128 && nw.rgba.b == 0), "imagery-nw-not-center-color");

  namespace fs = std::filesystem;
  const fs::path demCsv = fs::path(path).parent_path() / "dem.csv";
  expect(fs::exists(demCsv), "drape-dem-csv-found");
  const LonLatBounds demB{b.westDeg, b.southDeg, b.eastDeg, b.northDeg};
  TerrainEngine terrain;
  terrain.addProvider(std::make_shared<CsvHeightGrid>(
    CsvHeightGrid::loadFile(demCsv.string(), demB, "geocloud-demo-dem")));

  GlobeTile tile;
  tile.id = {12, 0, 0};
  tile.westDeg = demB.westDeg; tile.southDeg = demB.southDeg;
  tile.eastDeg = demB.eastDeg; tile.northDeg = demB.northDeg;
  geo::CameraRelativeOrigin origin;
  origin.setFromLonLatHeight({lonC, latC, 0.0});

  // Drape imagery onto the DEM-deformed globe mesh using vertex colors.
  {
    GlobeMeshOptions opt;
    opt.samplesPerEdge = 9; // odd => exact center sample
    opt.skirt = true;
    opt.skirtDepthM = 20.0;
    opt.terrain = &terrain;
    opt.imagery = &eng;
    GlobeMesh mesh = buildEllipsoidTileMesh(tile, origin, opt);
    expect(mesh.demDeformed && mesh.imageryDraped, "drape-flags");
    expect(hasVertexColors(mesh), "drape-has-vertex-colors");
    expect(mesh.colors.size() == vertexCount(mesh) * 4, "drape-color-size");

    const size_t midVi = static_cast<size_t>((mesh.gridN / 2) * mesh.gridN + (mesh.gridN / 2));
    float r,g,bb,a;
    vertexColorRgba(mesh, midVi, r,g,bb,a);
    expect(std::fabs(r - 1.0f) < 0.02f && std::fabs(g - 128.f/255.f) < 0.02f && bb < 0.05f,
           "drape-center-vertex-orange");
    expect(std::fabs(interiorVertexLlh(mesh, origin, midVi).h - 32.0) < 1.0, "drape-center-still-dem-height");
  }

  // Bake a GPU texture and check layer opacity and ordering through the protocol.
  const auto baked = bakeImageryTexture(eng, b, 65, 65);
  expect(baked.width == 65 && baked.height == 65, "bake-size");
  expect(baked.rgba.size() == 65u * 65u * 4u, "bake-bytes");
  const size_t mid = ((65 / 2) * 65 + (65 / 2)) * 4;
  expect(baked.rgba.size() > mid + 2 && baked.rgba[mid] == 255 && baked.rgba[mid + 1] == 128 &&
         baked.rgba[mid + 2] == 0, "bake-center-orange");

  expect(eng.setOpacity(0, 0.0f), "set-opacity-0");
  const auto transparent = bakeImageryTexture(eng, b, 33, 33);
  const size_t alpha = ((33 / 2) * 33 + (33 / 2)) * 4 + 3;
  expect(transparent.rgba.size() > alpha && transparent.rgba[alpha] < 8, "bake-opacity0-alpha-low");

  expect(eng.setOpacity(0, 1.0f), "set-opacity-1");
  eng.addProvider(img, 0.5f);
  expect(eng.providerCount() == 2, "two-layers");
  std::string err;
  const auto opacity = geo::Json::parse(R"({"type":"geo-layer","operation":"setOpacity","index":1,"opacity":0.25})");
  expect(geo::applyGeoLayerJson(opacity, eng, err), "proto-set-opacity");
  expect(eng.layers().size() > 1 && std::fabs(eng.layers()[1].opacity - 0.25f) < 1e-6f, "proto-opacity-value");
  const auto move = geo::Json::parse(R"({"type":"geo-layer","operation":"move","from":1,"to":0})");
  expect(geo::applyGeoLayerJson(move, eng, err), "proto-move");

  // Build the textured mesh from the same terrain fixture and verify its UVs.
  GlobeMeshOptions gpuOpt;
  gpuOpt.samplesPerEdge = 9;
  gpuOpt.skirt = false;
  gpuOpt.terrain = &terrain;
  gpuOpt.textureBounds = &b;
  gpuOpt.preferGpuTexture = true;
  const GlobeMesh mesh = buildEllipsoidTileMesh(tile, origin, gpuOpt);
  expect(mesh.gpuTextured && hasGpuUvs(mesh), "mesh-gpu-uvs");
  const size_t midVi = static_cast<size_t>((mesh.gridN / 2) * mesh.gridN + (mesh.gridN / 2));
  expect(mesh.uvs.size() > midVi * 2 && std::fabs(mesh.uvs[midVi * 2] - 0.5f) < 0.05f, "mesh-uv-u-center");
  expect(mesh.uvs.size() > midVi * 2 + 1 && std::fabs(mesh.uvs[midVi * 2 + 1] - 0.5f) < 0.05f, "mesh-uv-v-center");

  float u = 0, v = 0;
  lonLatToUv(b, lonC, latC, u, v);
  expect(std::fabs(u - 0.5f) < 1e-4f && std::fabs(v - 0.5f) < 1e-4f, "lonlat-to-uv-center");

  if (gFails) {
    std::printf("[GEOCLOUD IMAGERY] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD IMAGERY] PASS\n");
  return 0;
#endif
}
