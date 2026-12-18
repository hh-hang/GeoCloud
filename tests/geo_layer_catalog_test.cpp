#include "geo/geo_layer_protocol.h"
#include "imagery/imagery_engine.h"
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

static int gFails = 0;
static void expect(bool ok, const char* name){
  if (!ok) { std::printf("[FAIL] %s\n", name); ++gFails; }
  else std::printf("[PASS] %s\n", name);
}

namespace {

// Minimal provider stub for catalog id/name.
class StubImagery final : public imagery::ImageryProvider {
public:
  explicit StubImagery(std::string id) : id_(std::move(id)) {}
  std::string datasetId() const override { return id_; }
  imagery::LonLatBounds bounds() const override { return {}; }
  imagery::ColorQueryResult sampleColor(double, double) const override {
    imagery::ColorQueryResult r;
    r.status = imagery::ColorStatus::Unavailable;
    return r;
  }
  imagery::ImageryResolutionInfo queryResolution(double, double) const override { return {}; }
private:
  std::string id_;
};

} // namespace

int main(){
  using namespace geo;
  using namespace imagery;

  ImageryEngine eng;
  eng.addProvider(std::make_shared<StubImagery>("geocloud-demo-xyz"), 1.f);
  eng.addProvider(std::make_shared<StubImagery>("geocloud-demo-imagery"), 0.65f);

  LayerCatalogOptions opt;
  opt.tilesetFused = true;
  opt.vectorFused = true;
  opt.tilesetPath = "assets/demo/tileset.json";
  opt.vectorPath = "assets/demo/vectors/demo.geojson";

  Json cat = buildGeoLayerCatalog(&eng, opt);
  expect(cat.value("type", "") == "geo-layer-catalog", "type-catalog");
  expect(cat.contains("layers") && cat["layers"].is_array(), "layers-array");
  expect(cat["layers"].size() == 4, "layers-count-4"); // 2 imagery + tileset + vector
  expect(cat.value("imageryCount", 0) == 2, "imagery-count-2");

  bool sawXyz = false, sawTileset = false, sawVector = false;
  for (const auto& L : cat["layers"]) {
    const std::string kind = L.value("kind", "");
    if (kind == "imagery" && L.value("id", "") == "geocloud-demo-xyz") {
      sawXyz = true;
      expect(L.contains("index") && L["index"].is_number(), "imagery-has-index");
      expect(std::fabs(L.value("opacity", 0.0) - 1.0) < 1e-6, "xyz-opacity-1");
    }
    if (kind == "tileset") {
      sawTileset = true;
      expect(L.value("visible", false) == true, "tileset-visible");
    }
    if (kind == "vector") {
      sawVector = true;
      expect(L.value("id", "") == "vector", "vector-id");
    }
  }
  expect(sawXyz && sawTileset && sawVector, "kinds-present");

  Json listReq = Json::parse(R"({"type":"geo-layer","operation":"list"})");
  std::string err;
  expect(!applyGeoLayerJson(listReq, eng, err) && err == "use-build-catalog", "list-not-via-apply");

  Json empty = buildGeoLayerCatalog(nullptr, {});
  expect(empty["layers"].empty() && empty.value("imageryCount", -1) == 0, "empty-catalog");

  if (gFails) {
    std::printf("[GEOCLOUD LAYER CATALOG] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD LAYER CATALOG] PASS\n");
  return 0;
}
