#include "vector/font_face.h"
#include "vector/label.h"
#include "vector/label_bake.h"
#include "vector/label_conflict.h"
#include "vector/label_vsg.h"
#include "geo/camera_relative_origin.h"
#include "terrain/csv_height_grid.h"
#include "terrain/terrain_engine.h"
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

static std::string findAsset(const char* argv0, const char* relUnderAssets){
  namespace fs = std::filesystem;
  std::vector<fs::path> candidates;
  if (argv0) {
    fs::path base = fs::absolute(fs::path(argv0)).parent_path();
    candidates.push_back(base / ".." / ".." / "assets" / relUnderAssets);
  }
  candidates.push_back(fs::current_path() / "assets" / relUnderAssets);
  for (const auto& c : candidates) {
    std::error_code ec;
    auto canon = fs::weakly_canonical(c, ec);
    if (!ec && fs::exists(canon)) return canon.string();
  }
  return {};
}

int main(int argc, char** argv){
  using namespace vector;
  using namespace terrain;

  const std::string fontPath = resolveFontPath();
  expect(!fontPath.empty(), "font-found");
  std::printf("[INFO] font=%s\n", fontPath.c_str());
  if (fontPath.empty()) {
    std::printf("[GEOCLOUD LABEL] FAIL (no font; set GEOCLOUD_FONT)\n");
    return 1;
  }

  FontFace font(fontPath, 0, 48);

  // UTF-8 CJK bake (u长沙 = E9 95 BF E6 B2 99) — written as UTF-8 bytes to avoid MSVC codepage issues.
  const std::string cjk = "\xE9\x95\xBF\xE6\xB2\x99"; // 长沙
  BakedLabel baked;
  try {
    baked = bakeLabelTexture(font, cjk);
  } catch (const std::exception& e) {
    std::printf("[FAIL] bake-cjk: %s\n", e.what());
    std::printf("[GEOCLOUD LABEL] FAIL\n");
    return 1;
  }
  expect(baked.width > 8 && baked.height > 8, "bake-size");
  const size_t opaque = countOpaquePixels(baked);
  std::printf("[INFO] bake %dx%d opaque=%zu\n", baked.width, baked.height, opaque);
  expect(opaque > 20, "bake-opaque-pixels");

  // ASCII bake still works.
  auto ascii = bakeLabelTexture(font, "ABC");
  expect(countOpaquePixels(ascii) > 10, "bake-ascii");

  const char* argv0 = argc > 0 ? argv[0] : nullptr;
  const std::string demPath = findAsset(argv0, "demo/dem.csv");
  const std::string gjPath = findAsset(argv0, "demo/vectors/demo.geojson");
  expect(!demPath.empty() && !gjPath.empty(), "fixtures-found");
  if (demPath.empty() || gjPath.empty()) {
    std::printf("[GEOCLOUD LABEL] FAIL (missing fixtures)\n");
    return 1;
  }

  LonLatBounds demB{112.937, 28.227, 112.943, 28.233};
  auto dem = std::make_shared<CsvHeightGrid>(CsvHeightGrid::loadFile(demPath, demB, "geocloud-demo-dem"));
  TerrainEngine terrain;
  terrain.addProvider(dem);

  auto loaded = loadGeoJsonFile(gjPath);
  auto labels = collectLabels(loaded.features);
  expect(!labels.empty(), "labels-nonempty");
  bool hasCjk = false;
  for (const auto& a : labels) {
    for (unsigned char c : a.text) if (c >= 0x80) { hasCjk = true; break; }
    if (hasCjk) break;
  }
  expect(hasCjk, "demo-has-cjk-label");
  clampLabels(labels, terrain, 1.0);

  // E3: two Point anchors almost coincident → keep 1 drop 1 (Point vs Point, shorter wins).
  {
    LabelAnchor a, b;
    a.text = "A";
    a.sourceKind = GeomKind::Point;
    a.llh = {112.9400, 28.2300, 33.0};
    b.text = "BB";
    b.sourceKind = GeomKind::Point;
    b.llh = {112.94001, 28.23001, 33.0}; // ~1–2 m apart, inside default boxes
    auto r = resolveLabelConflicts({a, b});
    expect(r.kept.size() == 1 && r.dropped.size() == 1, "conflict-overlap-drop1");
    expect(r.kept[0].text == "A", "conflict-keep-shorter");
  }
  {
    LabelAnchor p, poly;
    p.text = "P";
    p.sourceKind = GeomKind::Point;
    p.llh = {112.940, 28.230, 33.0};
    poly.text = "X";
    poly.sourceKind = GeomKind::Polygon;
    poly.llh = {112.940, 28.230, 33.0};
    auto r = resolveLabelConflicts({poly, p});
    expect(r.kept.size() == 1 && r.kept[0].sourceKind == GeomKind::Point, "conflict-point-beats-poly");
  }

  auto resolved = resolveLabelConflicts(labels);
  std::printf("[INFO] conflict kept=%zu dropped=%zu\n", resolved.kept.size(), resolved.dropped.size());
  expect(resolved.kept.size() + resolved.dropped.size() == labels.size(), "conflict-partition");
  expect(!resolved.kept.empty(), "conflict-kept-nonempty");

  const auto demH = terrain.sampleHeight(112.940, 28.230);
  geo::CameraRelativeOrigin origin;
  origin.setFromLonLatHeight({112.940, 28.230, demH.heightM});

  auto root = buildLabelBillboards(font, resolved.kept, origin);
  expect(!!root, "vsg-root");
  auto* g = dynamic_cast<vsg::Group*>(root.get());
  expect(g && !g->children.empty(), "vsg-billboards-nonempty");
  std::printf("[INFO] billboard children=%zu\n", g ? g->children.size() : 0);

  // RTC 精度校验：远原点 (0°, 0°) 下每个标注都应由 MatrixTransform 承载双精度平移，四边形顶点位于局部原点附近。
  {
    geo::CameraRelativeOrigin farOrigin;
    farOrigin.setFromLonLatHeight({0.0, 0.0, 0.0});
    auto farRoot = buildLabelBillboards(font, resolved.kept, farOrigin);
    auto* fg = dynamic_cast<vsg::Group*>(farRoot.get());
    expect(fg && !fg->children.empty(), "rtc-labels-nonempty");
    if (fg) {
      bool allRtc = true;
      for (const auto& child : fg->children) {
        auto* mt = dynamic_cast<vsg::MatrixTransform*>(child.get());
        if (!mt) { allRtc = false; break; }
        const vsg::dvec3 t{mt->matrix[3][0], mt->matrix[3][1], mt->matrix[3][2]};
        if (vsg::length(t) < 1.0e6) { allRtc = false; break; }
        vsg::ComputeBounds localBounds;
        for (const auto& inner : mt->children) inner->accept(localBounds);
        if (!localBounds.bounds.valid()) { allRtc = false; break; }
        const vsg::dvec3 localCenter = (localBounds.bounds.min + localBounds.bounds.max) * 0.5;
        if (vsg::length(localCenter) > 100.0) { allRtc = false; break; }
      }
      expect(allRtc, "rtc-label-double-xform-and-local-quad");
    }
  }

  if (gFails) {
    std::printf("[GEOCLOUD LABEL] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD LABEL] PASS\n");
  return 0;
}
