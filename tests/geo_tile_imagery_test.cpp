#include "imagery/imagery_engine.h"
#include "imagery/xyz_imagery_provider.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

static int gFails = 0;
static void expect(bool ok, const char* name){
  if (!ok) { std::printf("[FAIL] %s\n", name); ++gFails; }
  else std::printf("[PASS] %s\n", name);
}

static std::string findTilesRoot(const char* argv0){
  namespace fs = std::filesystem;
  if (const char* env = std::getenv("GEOCLOUD_XYZ_ROOT"); env && *env && fs::exists(env)) return env;
  std::vector<fs::path> candidates;
  if (argv0) {
    fs::path base = fs::absolute(fs::path(argv0)).parent_path();
    candidates.push_back(base / ".." / ".." / "assets" / "demo" / "tiles");
  }
  candidates.push_back(fs::current_path() / "assets" / "demo" / "tiles");
  for (const auto& c : candidates) {
    std::error_code ec;
    auto canon = fs::weakly_canonical(c, ec);
    if (!ec && fs::exists(canon / "layer.json")) return canon.string();
  }
  return {};
}

static bool readSampleLonLat(const std::string& root, double& lon, double& lat, int& zoom){
  namespace fs = std::filesystem;
  std::ifstream in(fs::path(root) / "layer.json");
  if (!in) return false;
  std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  auto grab = [&](const char* key, double& out){
    const auto p = s.find(key);
    if (p == std::string::npos) return false;
    const auto c = s.find(':', p);
    if (c == std::string::npos) return false;
    out = std::atof(s.c_str() + c + 1);
    return true;
  };
  double z = 14;
  if (!grab("\"sampleLon\"", lon)) return false;
  if (!grab("\"sampleLat\"", lat)) return false;
  grab("\"maxZoom\"", z);
  zoom = static_cast<int>(z);
  return true;
}

int main(int argc, char** argv){
  using namespace imagery;
#if !defined(GEOCLOUD_HAS_GDAL) || !GEOCLOUD_HAS_GDAL
  std::printf("[SKIP] GEOCLOUD_HAS_GDAL not set\n");
  std::printf("[GEOCLOUD TILE IMAGERY] PASS (skipped-no-gdal)\n");
  return 0;
#else
  const std::string root = findTilesRoot(argc > 0 ? argv[0] : nullptr);
  expect(!root.empty(), "tiles-root-found");
  if (root.empty()) {
    std::printf("[GEOCLOUD TILE IMAGERY] FAIL (missing fixtures)\n");
    return 1;
  }
  double lon = 0, lat = 0;
  int zoom = 14;
  expect(readSampleLonLat(root, lon, lat, zoom), "layer-json-sample");

  // WebMercator math sanity for Changsha-ish.
  {
    const auto t = lonLatToTileXyz(112.94, 28.23, 10);
    expect(t.x == 833 && t.y == 428, "mercator-z10-changsha");
    expect(xyzToTmsY(10, 428) == (1024 - 1 - 428), "tms-y-flip");
  }

  // Local XYZ
  {
    auto store = std::make_shared<FileTileStore>((std::filesystem::path(root) / "xyz").string(), "{z}/{x}/{y}.tif");
    XyzImageryProvider::Options opt;
    opt.scheme = TileScheme::Xyz;
    opt.minZoom = zoom > 0 ? zoom - 1 : zoom;
    opt.maxZoom = zoom;
    opt.sourceKind = ColorSourceKind::TileXyz;
    XyzImageryProvider xyz(store, "demo-xyz", opt);
    auto c = xyz.sampleColor(lon, lat);
    expect(c.status == ColorStatus::Ok, "xyz-sample-ok");
    expect(c.source == ColorSourceKind::TileXyz, "xyz-source-tag");
    expect(c.rgba.r > 240 && c.rgba.g > 100 && c.rgba.g < 160 && c.rgba.b < 40, "xyz-center-orange");

    // Missing finer zoom falls back to parent leaf.
    opt.maxZoom = zoom + 1;
    XyzImageryProvider xyzFine(store, "demo-xyz-fine", opt);
    auto c2 = xyzFine.sampleColor(lon, lat);
    expect(c2.status == ColorStatus::Ok && c2.rgba.r > 240 && c2.rgba.g > 100, "xyz-parent-fallback-from-missing-child");
  }

  // Local TMS (Y flipped path)
  {
    auto store = std::make_shared<FileTileStore>((std::filesystem::path(root) / "tms").string(), "{z}/{x}/{y}.tif");
    XyzImageryProvider::Options opt;
    opt.scheme = TileScheme::Tms;
    opt.minZoom = zoom;
    opt.maxZoom = zoom;
    XyzImageryProvider tms(store, "demo-tms", opt);
    auto c = tms.sampleColor(lon, lat);
    expect(c.status == ColorStatus::Ok, "tms-sample-ok");
    expect(c.source == ColorSourceKind::TileTms, "tms-source-tag");
    expect(c.rgba.r > 240 && c.rgba.g > 100 && c.rgba.g < 160 && c.rgba.b < 40, "tms-center-orange");
  }

  // Engine opacity on layer.
  {
    auto store = std::make_shared<FileTileStore>((std::filesystem::path(root) / "xyz").string(), "{z}/{x}/{y}.tif");
    XyzImageryProvider::Options opt;
    opt.maxZoom = zoom; opt.minZoom = zoom;
    ImageryEngine eng;
    eng.addProvider(std::make_shared<XyzImageryProvider>(store, "xyz-op", opt), 0.5f);
    auto c = eng.sampleColor(lon, lat);
    expect(c.status == ColorStatus::Ok, "opacity-sample-ok");
    expect(c.rgba.a >= 120 && c.rgba.a <= 135, "opacity-alpha-half");
  }

  // Template placeholder formatting (XYZ & WMTS).
  {
    expect(formatTilePath("https://tiles.example.com/rest/{z}/{y}/{x}.png", 10, 833, 428) ==
           "https://tiles.example.com/rest/10/428/833.png", "format-xyz-template");
    expect(formatTilePath("https://tiles.example.com/wmts/{TileMatrix}/{TileRow}/{TileCol}.png", 10, 833, 428) ==
           "https://tiles.example.com/wmts/10/428/833.png", "format-wmts-template");
  }

  // HTTP kill-switch default off.
  {
    auto http = std::make_shared<HttpTileStore>(
        "https://tiles.example.com/tile/{z}/{y}/{x}.png",
        std::unordered_set<std::string>{"tiles.example.com"});
    expect(!http->fetch(10, 833, 428).has_value(), "http-killswitch-default-off");
  }

  // Whitelist is empty by default and blocks unlisted hosts even with HTTP on.
  {
    _putenv_s("GEOCLOUD_IMAGERY_HTTP", "1");
    expect(defaultImageryHostWhitelist().empty(), "http-default-whitelist-empty");
    HttpTileStore bad("https://evil.example/tile/{z}/{x}/{y}.png");
    expect(!bad.fetch(1, 0, 0).has_value(), "http-whitelist-blocks-unknown-host");
    _putenv_s("GEOCLOUD_IMAGERY_HTTP", "0");
  }

  if (gFails) {
    std::printf("[GEOCLOUD TILE IMAGERY] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD TILE IMAGERY] PASS\n");
  return 0;
#endif
}
