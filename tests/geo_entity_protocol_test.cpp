#include "geo/entity_protocol.h"
#include <cmath>
#include <iostream>
#include <string>

namespace {
int failures = 0;
void expect(bool condition, const char* label) {
  std::cout << (condition ? "[PASS] " : "[FAIL] ") << label << '\n';
  if (!condition) ++failures;
}
}

int main() {
  using namespace geocloud;
  using namespace geo;

  EntityCollection sessionA;
  EntityCollection sessionB;
  Entity point;
  std::string err;
  Json spec = {
    {"collectionId", "viewer"},
    {"name", "设备-1"},
    {"show", true},
    {"properties", {{"status", "online"}, {"count", 3}}},
    {"position", {{"lon", 112.94}, {"lat", 28.23}, {"height", 12.0}}},
    {"point", {{"pixelSize", 16}, {"color", "#ff0000"}}},
    {"label", {{"text", "设备-1"}, {"font", "16px sans-serif"}}}
  };
  expect(entityFromClientJson(spec, "viewer", point, err), "parse-point");
  expect(point.propertiesJson.find("\"count\":3") != std::string::npos, "typed-count");
  expect(point.style.color == "#ff0000" && point.pixelSize == 16, "point-style");
  const std::string heightErr = resolveEntityHeights(point, [](double, double) { return std::optional<double>{}; });
  expect(heightErr.empty() && std::abs(point.heightM - 12.0) < 1e-9, "absolute-keeps-z");
  point.heightMode = HeightMode::ClampToTerrain;
  expect(resolveEntityHeights(point, [](double, double) { return std::optional<double>{}; }) == "height-unavailable",
         "clamp-without-terrain");
  expect(resolveEntityHeights(point, [](double, double) { return std::optional<double>{42.0}; }) .empty() &&
         std::abs(point.heightM - 42.0) < 1e-9, "clamp-uses-sample");

  Entity saved;
  expect(static_cast<bool>(sessionA.add(point, saved)), "session-a-add");
  Entity other = saved;
  other.id.clear();
  other.collectionId = "viewer";
  other.lon = 1;
  Entity savedB;
  expect(static_cast<bool>(sessionB.add(other, savedB)), "session-b-add");
  Entity isolatedA;
  Entity isolatedB;
  expect(sessionA.size() == 1 && sessionB.size() == 1
         && static_cast<bool>(sessionA.get(saved.id, isolatedA))
         && static_cast<bool>(sessionB.get(savedB.id, isolatedB))
         && std::abs(isolatedA.lon - 112.94) < 1e-9
         && std::abs(isolatedB.lon - 1.0) < 1e-9, "sessions-isolated");

  Json moved = spec;
  moved["id"] = saved.id;
  moved["position"]["lon"] = 112.95;
  moved["point"]["color"] = "#00ff00";
  Entity updated;
  expect(entityFromClientJson(moved, "viewer", updated, err), "parse-update");
  updated.heightMode = HeightMode::Absolute;
  updated.heightM = 12;
  const std::string firstId = saved.id;
  expect(static_cast<bool>(sessionA.update(updated)), "update-one");
  Entity got;
  expect(static_cast<bool>(sessionA.get(firstId, got)) && got.style.color == "#00ff00" && std::abs(got.lon - 112.95) < 1e-9,
         "updated-fields");
  expect(static_cast<bool>(sessionB.get(savedB.id, got)) && std::abs(got.lon - 1.0) < 1e-9, "other-session-unchanged");

  Json batchPoint = spec;
  batchPoint["id"] = "keep";
  batchPoint.erase("label");
  Entity keep;
  Entity keepSaved;
  expect(entityFromClientJson(batchPoint, "viewer", keep, err) && static_cast<bool>(sessionA.add(keep, keepSaved)), "batch-seed");
  got.id = "missing";
  auto missing = sessionA.update(got);
  expect(!missing, "missing-update-fails");
  expect(static_cast<bool>(sessionA.get("keep", got)), "partial-failure-keeps-sibling");

  const char* region = R"({
    "type":"FeatureCollection",
    "features":[{
      "type":"Feature","id":"zone","properties":{"name":"厂区","level":1},
      "geometry":{"type":"Polygon","coordinates":[
        [[112.93,28.22,5],[112.95,28.22,5],[112.95,28.24,5],[112.93,28.24,5],[112.93,28.22,5]],
        [[112.935,28.225,5],[112.94,28.225,5],[112.94,28.23,5],[112.935,28.225,5]]
      ]}
    },{
      "type":"Feature","id":"zone","properties":{"name":"重复"},
      "geometry":{"type":"Point","coordinates":[200,10]}
    }]
  })";
  auto loaded = vector::loadGeoJsonString(region);
  std::vector<Entity> imported;
  auto issues = importGeoJson(loaded, "runtime-zone", HeightMode::Absolute, {}, imported);
  expect(imported.size() == 1 && imported[0].ringCounts.size() == 2, "import-polygon-hole");
  expect(imported[0].propertiesJson.find("\"level\":1") != std::string::npos, "import-property");
  bool duplicateOrInvalid = false;
  for (const auto& issue : issues) {
    if (issue.code == "invalid-coordinates" || issue.code == "duplicate-id") duplicateOrInvalid = true;
  }
  expect(duplicateOrInvalid, "import-diagnostic");

  Entity area = imported[0];
  area.scope = EntityScope::Session;
  area.sessionId = "session";
  Entity areaSaved;
  expect(static_cast<bool>(sessionA.add(area, areaSaved)), "add-area");
  expect(polygonContains(areaSaved, 112.945, 28.235), "pick-inside-ring");
  expect(!polygonContains(areaSaved, 112.937, 28.227), "pick-inside-hole");
  expect(!polygonContains(areaSaved, 113.2, 28.5), "pick-outside");

  GeoCameraSnapshot cam;
  cam.presentedFrameId = 7;
  cam.widthPx = 800;
  cam.heightPx = 600;
  cam.vfovDeg = 45;
  const Ecef target = lonLatHeightToEcef({112.95, 28.23, 12});
  const Ecef up = normalizeEcef(target);
  cam.centerEcef = target;
  cam.eyeEcef = {target.x + up.x * 1000.0, target.y + up.y * 1000.0, target.z + up.z * 1000.0};
  Ecef east = normalizeEcef(crossEcef({0, 0, 1}, up));
  if (std::abs(up.z) > 0.9) east = normalizeEcef(crossEcef({0, 1, 0}, up));
  cam.upEcef = normalizeEcef(crossEcef(east, Ecef{cam.centerEcef.x - cam.eyeEcef.x, cam.centerEcef.y - cam.eyeEcef.y, cam.centerEcef.z - cam.eyeEcef.z}));
  auto entities = sessionA.listAll();
  auto hit = pickEntityObject(entities, cam, 0.5, 0.5, false, 0, "none", 0, 0);
  expect(hit.hit && hit.id == firstId, "screen-pick-point");
  expect(static_cast<bool>(sessionA.remove(firstId)), "remove-selected");
  expect(!static_cast<bool>(sessionA.get(firstId, got)), "removed-gone");
  expect(static_cast<bool>(sessionA.get("keep", got)), "sibling-remains");

  Json antimeridian = {
    {"collectionId", "viewer"},
    {"polyline", {{"positions", Json::array({
      Json{{"lon", 179.0}, {"lat", 10.0}, {"height", 0.0}},
      Json{{"lon", -179.0}, {"lat", 10.0}, {"height", 0.0}}
    })}}}
  };
  Entity rejected;
  expect(!entityFromClientJson(antimeridian, "viewer", rejected, err) && err == "antimeridian-unsupported", "reject-antimeridian");
  Json highLat = {
    {"collectionId", "viewer"},
    {"polygon", {{"hierarchy", {{"positions", Json::array({
      Json{{"lon", 0.0}, {"lat", 86.0}, {"height", 0.0}},
      Json{{"lon", 1.0}, {"lat", 86.0}, {"height", 0.0}},
      Json{{"lon", 1.0}, {"lat", 87.0}, {"height", 0.0}}
    })}}}}}
  };
  expect(!entityFromClientJson(highLat, "viewer", rejected, err) && err == "high-latitude-unsupported", "reject-high-latitude");
  Json image = {{"collectionId", "viewer"}, {"position", {{"lon", 1}, {"lat", 2}, {"height", 0}}},
                {"billboard", {{"image", "https://example.com/a.png"}}}};
  expect(!entityFromClientJson(image, "viewer", rejected, err) && err == "unsupported-billboard-image", "reject-billboard-image");

  Json summary = entityToClientJson(areaSaved);
  summary["color"] = "#ff3355";
  Entity recolored;
  expect(entityFromClientJson(summary, "runtime-zone", recolored, err)
         && recolored.kind == EntityKind::Polygon
         && recolored.labelText == "厂区"
         && recolored.ringCounts.size() == 2
         && recolored.style.color == "#ff3355", "polygon-update-keeps-shape");

  auto nearEcef = [](const Ecef& a, const Ecef& b) {
    return std::abs(a.x - b.x) < 1e-8 && std::abs(a.y - b.y) < 1e-8 && std::abs(a.z - b.z) < 1e-8;
  };
  const ModelFrame identity = modelFrame(0, 0, 0, 0, 0, 1, 1, 1);
  expect(nearEcef(identity.x, enuToEcefDelta({1, 0, 0}, 0, 0)), "model-right-east");
  expect(nearEcef(identity.y, enuToEcefDelta({0, 1, 0}, 0, 0)), "model-faces-north");
  expect(nearEcef(identity.z, enuToEcefDelta({0, 0, 1}, 0, 0)), "model-up");
  const ModelFrame headed = modelFrame(0, 0, 1.5707963267948966, 0, 0, 1, 1, 1);
  expect(nearEcef(headed.y, enuToEcefDelta({1, 0, 0}, 0, 0)), "model-heading-east");
  const ModelFrame pitched = modelFrame(0, 0, 0, 1.5707963267948966, 0, 1, 1, 1);
  expect(nearEcef(pitched.y, enuToEcefDelta({0, 0, 1}, 0, 0)), "model-pitch-up");

  Json modelUrl = {{"collectionId", "viewer"}, {"position", {{"lon", 1}, {"lat", 2}, {"height", 3}}},
                   {"model", {{"url", "https://example.com/site.glb"}}}};
  expect(!entityFromClientJson(modelUrl, "viewer", rejected, err) && err == "untrusted-model-source", "reject-model-url");
  Json modelAnim = {{"collectionId", "viewer"}, {"position", {{"lon", 1}, {"lat", 2}, {"height", 3}}},
                    {"model", {{"resourceId", "runtime-model"}, {"runAnimations", true}}}};
  expect(!entityFromClientJson(modelAnim, "viewer", rejected, err) && err == "unsupported-model-animation", "reject-model-animation");
  Json model = {
    {"collectionId", "viewer"},
    {"position", {{"lon", 112.94}, {"lat", 28.23}, {"height", 20.0}}},
    {"orientation", {{"heading", 0.5}, {"pitch", 0.1}, {"roll", 0.0}}},
    {"scale", {{"x", 2.0}, {"y", 2.0}, {"z", 1.0}}},
    {"modelPath", "C:/models/site.glb"},
    {"model", {{"resourceId", "runtime-model"}}}
  };
  Entity placed;
  expect(entityFromClientJson(model, "viewer", placed, err)
         && placed.kind == EntityKind::Model
         && placed.modelDatasetId == "runtime-model"
         && placed.modelPath == "C:/models/site.glb"
         && std::abs(placed.orientation.x - 0.5) < 1e-12
         && std::abs(placed.scale.z - 1.0) < 1e-12, "parse-model");
  Json modelSummary = entityToClientJson(placed);
  modelSummary.erase("model");
  Entity placedAgain;
  expect(entityFromClientJson(modelSummary, "viewer", placedAgain, err)
         && placedAgain.kind == EntityKind::Model
         && placedAgain.modelDatasetId == "runtime-model"
         && std::abs(placedAgain.orientation.y - 0.1) < 1e-12, "model-update-keeps-resource");

  Json rectangle = {
    {"collectionId", "viewer"},
    {"rectangle", {{"coordinates", {{"west", 112.0}, {"south", 28.0}, {"east", 113.0}, {"north", 29.0}}},
                   {"height", 15.0}, {"material", "#2244aa"}}}
  };
  Entity rect;
  expect(entityFromClientJson(rectangle, "viewer", rect, err) && rect.kind == EntityKind::Rectangle && rect.ringCounts.size() == 1 &&
         rect.ringCounts[0] == 4 && polygonContains(rect, 112.5, 28.5) && !polygonContains(rect, 111.0, 28.5), "parse-rectangle");
  Json rectSummary = entityToClientJson(rect);
  rectSummary.erase("rectangle");
  Entity rectAgain;
  expect(entityFromClientJson(rectSummary, "viewer", rectAgain, err) && rectAgain.kind == EntityKind::Rectangle &&
         std::abs(rectAgain.west - 112.0) < 1e-9 && std::abs(rectAgain.east - 113.0) < 1e-9, "rectangle-update-keeps-bounds");
  Json wrapped = {{"collectionId", "viewer"}, {"rectangle", {{"coordinates", {{"west", 179.0}, {"south", 10.0}, {"east", -179.0}, {"north", 11.0}}}}}};
  expect(!entityFromClientJson(wrapped, "viewer", rejected, err) && err == "antimeridian-unsupported", "reject-rectangle-antimeridian");
  Json granular = {{"collectionId", "viewer"}, {"rectangle", {{"coordinates", {{"west", 1.0}, {"south", 2.0}, {"east", 3.0}, {"north", 4.0}}}, {"granularity", 0.1}}}};
  expect(!entityFromClientJson(granular, "viewer", rejected, err) && err == "unsupported-geometry-option", "reject-rectangle-granularity");
  rect.heightMode = HeightMode::ClampToTerrain;
  expect(resolveEntityHeights(rect, [](double, double) { return std::optional<double>{}; }) == "height-unavailable", "rectangle-clamp-without-terrain");

  Json circle = {{"collectionId", "viewer"}, {"position", {{"lon", 112.94}, {"lat", 28.23}, {"height", 5.0}}},
                 {"circle", {{"radius", 80.0}}}};
  Entity round;
  expect(entityFromClientJson(circle, "viewer", round, err) && round.kind == EntityKind::Ellipse &&
         std::abs(round.dimensions.x - 80.0) < 1e-9 && std::abs(round.dimensions.y - 80.0) < 1e-9 &&
         polygonContains(round, 112.94, 28.2302), "parse-circle");

  Json extruded = {{"collectionId", "viewer"}, {"polygon", {{"hierarchy", {{"positions", Json::array({
    Json{{"lon", 112.9}, {"lat", 28.2}, {"height", 10.0}},
    Json{{"lon", 113.0}, {"lat", 28.2}, {"height", 10.0}},
    Json{{"lon", 113.0}, {"lat", 28.3}, {"height", 10.0}}
  })}}}, {"extrudedHeight", 40.0}}}};
  Entity prism;
  expect(entityFromClientJson(extruded, "viewer", prism, err) && prism.hasExtrusion && prism.topHeights.size() == 3 &&
         std::abs(prism.topHeights[0] - 40.0) < 1e-9, "parse-extrusion");
  Json lowTop = extruded;
  lowTop["polygon"]["extrudedHeight"] = 5.0;
  expect(!entityFromClientJson(lowTop, "viewer", rejected, err) && err == "invalid-extrusion", "reject-extrusion-below-base");

  Json box = {{"collectionId", "viewer"}, {"position", {{"lon", 112.94}, {"lat", 28.23}, {"height", 20.0}}},
              {"box", {{"dimensions", {{"x", 12.0}, {"y", 8.0}, {"z", 30.0}}}}}};
  Entity block;
  expect(entityFromClientJson(box, "viewer", block, err) && block.kind == EntityKind::Box &&
         std::abs(block.dimensions.z - 30.0) < 1e-9, "parse-box");
  Json cone = {{"collectionId", "viewer"}, {"position", {{"lon", 112.94}, {"lat", 28.23}, {"height", 0.0}}},
               {"cylinder", {{"length", 25.0}, {"bottomRadius", 6.0}, {"topRadius", 0.0}}}};
  Entity coneEntity;
  expect(entityFromClientJson(cone, "viewer", coneEntity, err) && coneEntity.kind == EntityKind::Cylinder &&
         coneEntity.dimensions.z == 0.0, "parse-cone");
  Json flat = {{"collectionId", "viewer"}, {"position", {{"lon", 1.0}, {"lat", 2.0}, {"height", 0.0}}},
               {"cylinder", {{"length", 10.0}, {"bottomRadius", 0.0}, {"topRadius", 0.0}}}};
  expect(!entityFromClientJson(flat, "viewer", rejected, err) && err == "invalid-cylinder", "reject-empty-cylinder");
  Json both = {{"collectionId", "viewer"}, {"position", {{"lon", 1.0}, {"lat", 2.0}, {"height", 0.0}}},
               {"box", {{"dimensions", {{"x", 1.0}, {"y", 1.0}, {"z", 1.0}}}}},
               {"ellipse", {{"semiMajorAxis", 10.0}, {"semiMinorAxis", 5.0}}}};
  expect(!entityFromClientJson(both, "viewer", rejected, err) && err == "invalid-combination", "reject-mixed-geometry");

  Json pixelLine = {
    {"collectionId", "viewer"},
    {"polyline", {{"positions", Json::array({
      Json{{"lon", 112.0}, {"lat", 28.0}, {"height", 0.0}},
      Json{{"lon", 112.01}, {"lat", 28.0}, {"height", 0.0}}
    })}, {"width", 4.0}}}
  };
  Entity styled;
  expect(entityFromClientJson(pixelLine, "viewer", styled, err) && styled.widthIsPixels && std::abs(styled.style.width - 4.0) < 1e-9,
         "polyline-defaults-to-pixels");
  pixelLine["polyline"]["widthUnit"] = "metres";
  expect(entityFromClientJson(pixelLine, "viewer", styled, err) && !styled.widthIsPixels, "polyline-explicit-metres");
  Json pixelOutline = {
    {"collectionId", "viewer"},
    {"polygon", {{"hierarchy", {{"positions", Json::array({
      Json{{"lon", 112.0}, {"lat", 28.0}, {"height", 0.0}},
      Json{{"lon", 112.01}, {"lat", 28.0}, {"height", 0.0}},
      Json{{"lon", 112.01}, {"lat", 28.01}, {"height", 0.0}}
    })}}}, {"outlineWidth", 3.0}}}
  };
  expect(entityFromClientJson(pixelOutline, "viewer", styled, err) && styled.widthIsPixels && std::abs(styled.style.width - 3.0) < 1e-9,
         "outline-defaults-to-pixels");
  const char* importedLine = R"({"type":"FeatureCollection","features":[{"type":"Feature","id":"ln","properties":{},"geometry":{"type":"LineString","coordinates":[[112.0,28.0],[112.01,28.0]]}}]})";
  std::vector<Entity> lineEntities;
  importGeoJson(vector::loadGeoJsonString(importedLine), "runtime-line", HeightMode::Absolute, {}, lineEntities);
  expect(lineEntities.size() == 1 && lineEntities[0].widthIsPixels && std::abs(lineEntities[0].style.width - 2.0) < 1e-9,
         "import-line-pixels");

  return failures ? 1 : 0;
}
