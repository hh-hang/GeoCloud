#include "globe/globe_mesh.h"
#include "terrain/quantized_mesh_provider.h"
#include "terrain/terrain_engine.h"
#if defined(GEOCLOUD_HAS_GDAL) && GEOCLOUD_HAS_GDAL
#include "terrain/geotiff_height_provider.h"
#endif
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

static int gFails = 0;

static void expect(bool ok, const char* name){
  if (!ok) {
    std::printf("[FAIL] %s\n", name);
    ++gFails;
  } else {
    std::printf("[PASS] %s\n", name);
  }
}

static std::string findDemCsv(const char* argv0){
  namespace fs = std::filesystem;
  const char* env = std::getenv("GEOCLOUD_DEM_CSV");
  if (env && *env && fs::exists(env)) return env;

  std::vector<fs::path> candidates;
  if (argv0) {
    fs::path base = fs::absolute(fs::path(argv0)).parent_path();
    candidates.push_back(base / "assets" / "demo" / "dem.csv");
    candidates.push_back(base / ".." / ".." / "assets" / "demo" / "dem.csv");
    candidates.push_back(base / ".." / ".." / ".." / "assets" / "demo" / "dem.csv");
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
  using namespace terrain;
  // Synthetic 3x3 ramp: west-east increases, north row = 10/20/30
  LonLatBounds synB{0.0, 0.0, 2.0, 2.0};
  std::vector<double> syn{
    10, 20, 30,  // north (lat=2)
    40, 50, 60,  // mid
    70, 80, 90   // south (lat=0)
  };
  auto synGrid = std::make_shared<CsvHeightGrid>("syn-3x3", synB, syn, 3, 3);
  TerrainEngine eng;
  eng.addProvider(synGrid);

  auto mid = eng.sampleHeight(1.0, 1.0);
  expect(mid.status == HeightStatus::Ok, "syn-center-ok");
  expect(mid.source == HeightSourceKind::GridBilinear, "syn-center-bilinear-tag");
  expect(std::fabs(mid.heightM - 50.0) < 1e-9, "syn-center-height-50");

  auto nw = eng.sampleHeight(0.0, 2.0);
  expect(nw.status == HeightStatus::Ok && std::fabs(nw.heightM - 10.0) < 1e-9, "syn-nw-corner-10");

  auto oob = eng.sampleHeight(9.0, 9.0);
  expect(oob.status == HeightStatus::Ok && oob.source == HeightSourceKind::EllipsoidFallback, "oob-ellipsoid-fallback");
  expect(std::fabs(oob.heightM) < 1e-12, "oob-fallback-height-0");

  auto res = eng.queryTerrainResolution(1.0, 1.0);
  expect(res.ok && res.approxMeters > 0, "syn-resolution-ok");

  auto batch = eng.sampleHeightBatch({{1.0,1.0},{0.0,2.0},{9.0,9.0}});
  expect(batch.size() == 3 && batch[0].source == HeightSourceKind::GridBilinear
         && batch[2].source == HeightSourceKind::EllipsoidFallback, "batch-mixed-sources");

  // Real fixture dem.csv (demo Changsha-ish bounds).
  const std::string demPath = findDemCsv(argc > 0 ? argv[0] : nullptr);
  expect(!demPath.empty(), "dem-csv-found");
  if (!demPath.empty()) {
    LonLatBounds demB{112.937, 28.227, 112.943, 28.233};
    auto dem = std::make_shared<CsvHeightGrid>(CsvHeightGrid::loadFile(demPath, demB, "geocloud-demo-dem"));
    expect(dem->cols() == 65 && dem->rows() == 65, "dem-65x65");

    TerrainEngine demEng;
    demEng.addProvider(dem);

    const double lonC = 0.5 * (demB.westDeg + demB.eastDeg);
    const double latC = 0.5 * (demB.southDeg + demB.northDeg);
    auto c = demEng.sampleHeight(lonC, latC);
    expect(c.status == HeightStatus::Ok, "dem-center-ok");
    expect(c.source == HeightSourceKind::GridBilinear, "dem-center-tag-bilinear");
    expect(std::fabs(c.heightM - 32.0) < 1e-6, "dem-center-height-32");
    expect(c.vertical == geo::VerticalDatum::Ellipsoidal, "dem-ellipsoidal-vertical");
    expect(c.resolutionM > 0 && c.resolutionM < 50.0, "dem-resolution-plausible");

    auto corner = demEng.sampleHeight(demB.westDeg, demB.northDeg);
    expect(corner.status == HeightStatus::Ok && corner.heightM > 19.0 && corner.heightM < 21.0,
           "dem-nw-corner-approx-20");

    auto outside = demEng.sampleHeight(120.0, 30.0);
    expect(outside.source == HeightSourceKind::EllipsoidFallback, "dem-outside-fallback");

    auto demRes = demEng.queryTerrainResolution(lonC, latC);
    expect(demRes.ok && demRes.datasetId == "geocloud-demo-dem", "dem-resolution-dataset");

    // B4: DEM-deformed globe mesh over the fixture bounds.
    {
      using namespace globe;
      GlobeTile demTile;
      demTile.id = {12, 0, 0};
      demTile.westDeg = demB.westDeg;
      demTile.southDeg = demB.southDeg;
      demTile.eastDeg = demB.eastDeg;
      demTile.northDeg = demB.northDeg;

      geo::CameraRelativeOrigin origin;
      origin.setFromLonLatHeight({lonC, latC, 0.0});

      GlobeMeshOptions flatOpt;
      flatOpt.samplesPerEdge = 9;
      flatOpt.skirt = true;
      flatOpt.skirtDepthM = 20.0;
      GlobeMesh flat = buildEllipsoidTileMesh(demTile, origin, flatOpt);
      expect(!flat.demDeformed, "mesh-flat-not-dem-flag");
      expect(maxRadialErrorMeters(flat, origin) < 2.0, "mesh-flat-on-ellipsoid");

      GlobeMeshOptions demOpt = flatOpt;
      demOpt.terrain = &demEng;
      GlobeMesh demMesh = buildEllipsoidTileMesh(demTile, origin, demOpt);
      expect(demMesh.demDeformed, "mesh-dem-flag");
      expect(demMesh.gridN == flat.gridN, "mesh-dem-same-grid");
      expect(demMesh.indices.size() == flat.indices.size(), "mesh-dem-same-topology");

      const double meanH = meanInteriorHeightMeters(demMesh, origin);
      expect(meanH > 21.0 && meanH < 40.0, "mesh-dem-mean-height-plausible");
      expect(meanH > meanInteriorHeightMeters(flat, origin) + 15.0, "mesh-dem-taller-than-ellipsoid");

      const size_t mid = static_cast<size_t>((demMesh.gridN / 2) * demMesh.gridN + (demMesh.gridN / 2));
      const auto midLlh = interiorVertexLlh(demMesh, origin, mid);
      expect(std::fabs(midLlh.h - 32.0) < 1.0, "mesh-dem-center-near-32");

      // Compare against DEM at construction lon/lat (avoid edge float OOB -> fallback 0).
      double maxVs = 0;
      const int n = demMesh.gridN;
      for (int j = 0; j < n; ++j) {
        const double vv = (n == 1) ? 0.0 : static_cast<double>(j) / static_cast<double>(n - 1);
        const double lat = demTile.southDeg + vv * demTile.latSpanDeg();
        for (int i = 0; i < n; ++i) {
          const double uu = (n == 1) ? 0.0 : static_cast<double>(i) / static_cast<double>(n - 1);
          const double lon = demTile.westDeg + uu * demTile.lonSpanDeg();
          const size_t vi = static_cast<size_t>(j * n + i);
          const double hMesh = interiorVertexLlh(demMesh, origin, vi).h;
          const double hDem = demEng.sampleHeight(lon, lat).heightM;
          const double err = std::fabs(hMesh - hDem);
          if (err > maxVs) maxVs = err;
        }
      }
      expect(maxVs < 0.05, "mesh-dem-matches-terrain-sample");

      // Skirt bottoms sit below surface by skirtDepth.
      const size_t interiorN = static_cast<size_t>(demMesh.gridN * demMesh.gridN);
      expect(vertexCount(demMesh) > interiorN, "mesh-dem-has-skirt");
      bool skirtBelow = true;
      for (size_t vi = interiorN; vi < vertexCount(demMesh); ++vi) {
        if (interiorVertexLlh(demMesh, origin, vi).h >
            meanInteriorHeightMeters(demMesh, origin) - 5.0) {
          skirtBelow = false;
          break;
        }
      }
      expect(skirtBelow, "mesh-dem-skirt-below-surface");
    }

#if defined(GEOCLOUD_HAS_GDAL) && GEOCLOUD_HAS_GDAL
    // GeoTIFF fixture (generated next to dem.csv). Optional until csv_dem_to_geotiff runs.
    namespace fs = std::filesystem;
    fs::path tifPath = fs::path(demPath).replace_extension(".tif");
    const char* envTif = std::getenv("GEOCLOUD_DEM_TIF");
    if (envTif && *envTif) tifPath = envTif;
    if (fs::exists(tifPath)) {
      auto tif = std::make_shared<GeoTiffHeightProvider>(tifPath.string(), "geocloud-demo-dem-tif");
      expect(tif->cols() == 65 && tif->rows() == 65, "tif-65x65");
      expect(tif->pixelIsPoint(), "tif-pixel-is-point");
      TerrainEngine tifEng;
      tifEng.addProvider(tif);
      auto tc = tifEng.sampleHeight(lonC, latC);
      expect(tc.status == HeightStatus::Ok, "tif-center-ok");
      expect(tc.source == HeightSourceKind::GeoTiff, "tif-center-tag-geotiff");
      expect(std::fabs(tc.heightM - 32.0) < 1e-3, "tif-center-height-32");
      expect(std::fabs(tc.heightM - c.heightM) < 1e-2, "tif-matches-csv-center");
      auto tcorner = tifEng.sampleHeight(demB.westDeg, demB.northDeg);
      expect(tcorner.status == HeightStatus::Ok && std::fabs(tcorner.heightM - corner.heightM) < 1e-2,
             "tif-matches-csv-nw");
      auto tout = tifEng.sampleHeight(120.0, 30.0);
      expect(tout.source == HeightSourceKind::EllipsoidFallback, "tif-outside-fallback");
    } else {
      std::printf("[SKIP] geotiff-fixture-missing (%s) - run csv_dem_to_geotiff\n",
                  tifPath.string().c_str());
    }
#else
    std::printf("[SKIP] geotiff - GEOCLOUD_HAS_GDAL not set\n");
#endif

    // B6: Quantized Mesh encode/decode round-trip + local pack height tag.
    {
      LonLatBounds qb = demB;
      const int n = 5;
      std::vector<double> grid(static_cast<size_t>(n * n));
      for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
          const double u = static_cast<double>(i) / (n - 1);
          const double v = static_cast<double>(j) / (n - 1);
          const double r2 = (u - 0.5) * (u - 0.5) + (v - 0.5) * (v - 0.5);
          grid[static_cast<size_t>(j * n + i)] = 20.0 + 12.0 * std::exp(-r2 * 10.0);
        }
      auto bytes = encodeQuantizedMeshGrid(qb, n, n, grid);
      auto decoded = decodeQuantizedMesh(bytes.data(), bytes.size(), qb);
      expect(decoded.vertexCount() == static_cast<size_t>(n * n), "qm-roundtrip-verts");
      expect(decoded.triangleCount() == static_cast<size_t>((n - 1) * (n - 1) * 2), "qm-roundtrip-tris");

      bool idxOk = true;
      for (auto id : decoded.indices) if (id >= decoded.vertexCount()) idxOk = false;
      expect(idxOk, "qm-indices-in-range");

      auto qm = std::make_shared<QuantizedMeshProvider>("qm-synth", std::move(decoded));
      TerrainEngine qmEng;
      qmEng.addProvider(qm);
      auto qc = qmEng.sampleHeight(lonC, latC);
      expect(qc.status == HeightStatus::Ok, "qm-center-ok");
      expect(qc.source == HeightSourceKind::QuantizedMesh, "qm-center-tag");
      expect(qc.heightM > 28.0 && qc.heightM < 33.0, "qm-center-near-peak");

      auto qout = qmEng.sampleHeight(120.0, 30.0);
      expect(qout.source == HeightSourceKind::EllipsoidFallback, "qm-outside-fallback");

      namespace fs = std::filesystem;
      fs::path qmRoot = fs::path(demPath).parent_path() / "qm";
      if (const char* envQm = std::getenv("GEOCLOUD_QM_ROOT"); envQm && *envQm) qmRoot = envQm;
      if (fs::exists(qmRoot / "layer.json") && fs::exists(qmRoot / "0" / "0" / "0.terrain")) {
        auto pack = std::make_shared<QuantizedMeshProvider>(
          QuantizedMeshProvider::loadLocalPack(qmRoot.string(), "geocloud-demo-qm"));
        expect(pack->tile().vertexCount() > 0, "qm-pack-has-verts");
        bool packIdxOk = true;
        for (auto id : pack->tile().indices) if (id >= pack->tile().vertexCount()) packIdxOk = false;
        expect(packIdxOk, "qm-pack-indices-in-range");
        TerrainEngine packEng;
        packEng.addProvider(pack);
        auto pc = packEng.sampleHeight(lonC, latC);
        expect(pc.status == HeightStatus::Ok, "qm-pack-center-ok");
        expect(pc.source == HeightSourceKind::QuantizedMesh, "qm-pack-tag");
        expect(std::fabs(pc.heightM - 32.0) < 1.5, "qm-pack-center-near-32");

        using namespace globe;
        GlobeTile demTile;
        demTile.id = {12, 0, 0};
        demTile.westDeg = demB.westDeg; demTile.southDeg = demB.southDeg;
        demTile.eastDeg = demB.eastDeg; demTile.northDeg = demB.northDeg;
        geo::CameraRelativeOrigin origin;
        origin.setFromLonLatHeight({lonC, latC, 0.0});
        GlobeMeshOptions opt;
        opt.samplesPerEdge = 7;
        opt.skirt = true;
        opt.skirtDepthM = 20.0;
        opt.terrain = &packEng;
        GlobeMesh mesh = buildEllipsoidTileMesh(demTile, origin, opt);
        expect(mesh.demDeformed, "qm-mesh-dem-flag");
        const size_t midVi = static_cast<size_t>((mesh.gridN / 2) * mesh.gridN + (mesh.gridN / 2));
        expect(std::fabs(interiorVertexLlh(mesh, origin, midVi).h - 32.0) < 2.0, "qm-mesh-center-near-32");
      } else {
        std::printf("[SKIP] qm-pack-missing (%s)\n", qmRoot.string().c_str());
      }
    }
  }

  if (gFails) {
    std::printf("[GEOCLOUD TERRAIN] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD TERRAIN] PASS\n");
  return 0;
}
