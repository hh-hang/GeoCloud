#pragma once
#include "../geo/entity_protocol.h"
#include "../vector/vector_vsg.h"
#include "entity_mesh.h"
#if defined(GEOCLOUD_HAS_FREETYPE) && GEOCLOUD_HAS_FREETYPE
#include "../vector/font_face.h"
#include "../vector/label.h"
#include "../vector/label_vsg.h"
#endif
#include <vsg/all.h>
#include <vsgXchange/all.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// 每个编码会话一份。节点按实体替换，属性变化不重建同集合里的其他对象。
struct EntityScene {
  struct Bucket {
    vsg::ref_ptr<vsg::Switch> root;
    vsg::ref_ptr<vsg::Group> group;
    std::unordered_map<std::string, vsg::ref_ptr<vsg::Switch>> nodes;
    bool visible = true;
  };

  geocloud::EntityCollection collection;
  std::unordered_map<std::string, Bucket> buckets;
  std::unordered_set<std::string> highlighted;
  std::unordered_map<std::string, vsg::ref_ptr<vsg::Node>> modelCache;
  vsg::ref_ptr<vsg::Group> mount;

  struct Context {
    vsg::ref_ptr<vsg::Group> parent;
    const geo::GeoCameraSnapshot* camera = nullptr;
    int viewportWidth = 0;
    int viewportHeight = 0;
    geo::CameraRelativeOrigin origin{};
    geo::TerrainSampler sample;
    std::function<void(const vsg::ref_ptr<vsg::Node>&)> compile;
  };

  void clear() {
    for (auto& kv : buckets) detach(kv.second);
    buckets.clear();
    highlighted.clear();
    modelCache.clear();
    collection.clear();
    mount = {};
  }

  void dropCollection(const std::string& collectionId) {
    removeCollection({{"collectionId", collectionId}}, {});
  }

  vsg::ref_ptr<vsg::Switch> collectionNode(const std::string& collectionId) const {
    auto it = buckets.find(collectionId);
    return it == buckets.end() ? vsg::ref_ptr<vsg::Switch>{} : it->second.root;
  }

  void annotatePick(nlohmann::json& result, const geo::GeoCameraSnapshot& cam, double nx, double ny) const {
    const auto entities = collection.listAll();
    const bool groundOk = result.value("ok", false);
    double groundT = 0;
    if (groundOk) {
      const geo::Ecef ground = geo::lonLatHeightToEcef({
        result.value("lon", 0.0), result.value("lat", 0.0), result.value("heightM", 0.0)});
      groundT = geo::pointRayT(cam, ground);
    }
    const auto hit = geo::pickEntityObject(entities, cam, nx, ny, groundOk, groundT, result.value("kind", ""),
                                           result.value("lon", 0.0), result.value("lat", 0.0));
    if (!hit.hit) return;
    const geocloud::Entity* found = nullptr;
    for (const auto& e : entities) {
      if (e.id == hit.id) { found = &e; break; }
    }
    if (!found) return;
    result["object"] = geo::objectJson(*found, cam.presentedFrameId);
    result["ok"] = true;
    result["presentedFrameId"] = cam.presentedFrameId;
    if (hit.useEntityPosition) {
      result["kind"] = "entity";
      result["lon"] = found->lon;
      result["lat"] = found->lat;
      result["heightM"] = found->heightM;
      const auto ecef = geo::lonLatHeightToEcef({found->lon, found->lat, found->heightM});
      result["ecef"] = nlohmann::json::array({ecef.x, ecef.y, ecef.z});
    }
    if (result.contains("error")) result.erase("error");
  }

  nlohmann::json apply(const nlohmann::json& msg, const Context& ctx) {
    const std::string op = msg.value("operation", "");
    auto reply = envelope(msg, false, "failed", op);
    if (!ctx.parent) {
      reply["error"] = "no-globe";
      return reply;
    }
    mount = ctx.parent;
    try {
      if (op == "add") return mutateOne(msg, ctx, reply, false);
      if (op == "update") return mutateOne(msg, ctx, reply, true);
      if (op == "remove") return removeOne(msg, reply);
      if (op == "get") return getOne(msg, reply);
      if (op == "list") return listSome(msg, reply);
      if (op == "highlight") return highlightOne(msg, ctx, reply);
      if (op == "mountCollection") return mountCollection(msg, ctx, reply);
      if (op == "setCollectionVisible") return setCollectionVisible(msg, ctx, reply);
      if (op == "removeCollection") return removeCollection(msg, reply);
      if (op == "batch") return applyBatch(msg, ctx, reply);
      reply["error"] = "unknown-operation";
      return reply;
    } catch (const std::exception& ex) {
      reply["error"] = ex.what();
      reply["phase"] = "failed";
      reply["accepted"] = false;
      reply["ok"] = false;
      return reply;
    }
  }

  nlohmann::json importFile(const std::string& path, const std::string& collectionId, bool clamp, const Context& ctx) {
    nlohmann::json reply{{"ok", false}, {"phase", "failed"}, {"accepted", false}, {"presented", false}};
    if (!ctx.parent || !geo::collectionIdOk(collectionId)) {
      reply["error"] = ctx.parent ? "invalid-collection" : "no-globe";
      return reply;
    }
    mount = ctx.parent;
    vector::GeoJsonLoadResult loaded;
    try {
      loaded = vector::loadGeoJsonFile(path);
    } catch (const std::exception& ex) {
      reply["error"] = ex.what();
      reply["diagnostics"] = nlohmann::json::array({{{"code", "parse-error"}, {"message", ex.what()}, {"featureId", ""}, {"index", -1}}});
      return reply;
    }
    std::vector<geocloud::Entity> parsed;
    const auto issues = geo::importGeoJson(loaded, collectionId, clamp ? geocloud::HeightMode::ClampToTerrain : geocloud::HeightMode::Absolute,
                                           ctx.sample, parsed);
    reply["diagnostics"] = geo::issuesToJson(issues);
    std::vector<std::string> warnings;
    int built = 0;
    for (auto entity : parsed) {
      const std::string featureId = entity.featureId;
      geocloud::Entity stored;
      auto st = collection.add(std::move(entity), stored);
      if (!st) {
        reply["diagnostics"].push_back({{"code", "entity-rejected"}, {"message", st.message}, {"featureId", featureId}, {"index", -1}});
        continue;
      }
      try {
        rebuild(stored, ctx, warnings);
        ++built;
      } catch (const std::exception& ex) {
        collection.remove(stored.id);
        reply["diagnostics"].push_back({{"code", "entity-rejected"}, {"message", ex.what()}, {"featureId", stored.featureId}, {"index", -1}});
      }
    }
    const bool anyFailure = !reply["diagnostics"].empty();
    if (built == 0 && anyFailure) dropCollection(collectionId);
    else if (built == 0) ensureBucket(collectionId, ctx);
    reply["ok"] = built > 0 || !anyFailure;
    reply["phase"] = reply["ok"] == true ? "ready" : "failed";
    reply["accepted"] = reply["ok"];
    reply["partial"] = built > 0 && anyFailure;
    reply["entities"] = pageEntities(collectionId, "", 200);
    reply["truncated"] = collection.queryByCollection(collectionId).size() > reply["entities"].size();
    if (!warnings.empty()) reply["warnings"] = warnings;
    return reply;
  }

private:
  static nlohmann::json envelope(const nlohmann::json& msg, bool ok, const std::string& phase, const std::string& op) {
    nlohmann::json reply{
      {"type", "geo-entity-result"},
      {"ok", ok},
      {"phase", phase},
      {"accepted", ok},
      {"presented", false},
      {"operation", op}
    };
    if (msg.contains("requestId") && msg["requestId"].is_number_unsigned()) reply["requestId"] = msg["requestId"];
    return reply;
  }

  void detach(Bucket& bucket) const {
    if (!mount || !bucket.root) return;
    auto& children = mount->children;
    children.erase(std::remove(children.begin(), children.end(), bucket.root), children.end());
  }

  Bucket& ensureBucket(const std::string& collectionId, const Context& ctx) {
    auto it = buckets.find(collectionId);
    if (it != buckets.end()) return it->second;
    Bucket bucket;
    bucket.group = vsg::Group::create();
    bucket.root = vsg::Switch::create();
    bucket.root->addChild(true, bucket.group);
    if (ctx.compile) ctx.compile(bucket.root);
    if (mount) mount->addChild(bucket.root);
    auto inserted = buckets.emplace(collectionId, std::move(bucket));
    return inserted.first->second;
  }

  static vsg::vec4 cssColor(const std::string& css, double opacity, bool highlight) {
    int r = 255, g = 255, b = 255;
    if (css.size() == 7 && css[0] == '#') {
      try {
        r = std::stoi(css.substr(1, 2), nullptr, 16);
        g = std::stoi(css.substr(3, 2), nullptr, 16);
        b = std::stoi(css.substr(5, 2), nullptr, 16);
      } catch (...) {}
    }
    vsg::vec4 color{r / 255.f, g / 255.f, b / 255.f, static_cast<float>(std::clamp(opacity, 0.0, 1.0))};
    if (!highlight) return color;
    return {
      std::min(1.f, color.r * 0.4f + 0.6f),
      std::min(1.f, color.g * 0.4f + 0.6f),
      std::min(1.f, color.b * 0.2f + 0.2f),
      std::max(color.a, 0.9f)
    };
  }

  static double metresPerPixel(const geo::GeoCameraSnapshot* cam, double lon, double lat, double height) {
    if (!cam || cam->heightPx <= 0 || cam->vfovDeg <= 0) return 0;
    const geo::Ecef p = geo::lonLatHeightToEcef({lon, lat, height});
    const double dx = p.x - cam->eyeEcef.x, dy = p.y - cam->eyeEcef.y, dz = p.z - cam->eyeEcef.z;
    const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!(dist > 1.0)) return 0;
    return 2.0 * dist * std::tan(geo::degToRad(cam->vfovDeg) * 0.5) / static_cast<double>(cam->heightPx);
  }

  vsg::ref_ptr<vsg::Node> loadModel(const std::string& path) {
    auto cached = modelCache.find(path);
    if (cached != modelCache.end()) return cached->second;
    auto options = vsg::Options::create();
    options->add(vsgXchange::all::create());
    options->sceneCoordinateConvention = vsg::CoordinateConvention::Z_UP;
    vsg::ref_ptr<vsg::Node> node;
    try {
      node = vsg::read_cast<vsg::Node>(vsg::Path(path), options);
    } catch (...) {
      throw std::runtime_error("model-read-failed");
    }
    if (!node) throw std::runtime_error("model-read-failed");
    modelCache.emplace(path, node);
    return node;
  }

  static int viewportAxis(int fromContext, int fromCamera, int fallback) {
    if (fromContext > 0) return fromContext;
    if (fromCamera > 0) return fromCamera;
    return fallback;
  }

  vsg::ref_ptr<vsg::Node> buildNode(const geocloud::Entity& e, const Context& ctx, std::vector<std::string>& warnings) {
    const bool highlight = highlighted.count(e.id) != 0;
    const int viewportW = viewportAxis(ctx.viewportWidth, ctx.camera ? ctx.camera->widthPx : 0, 1920);
    const int viewportH = viewportAxis(ctx.viewportHeight, ctx.camera ? ctx.camera->heightPx : 0, 1080);
    vsg::ref_ptr<vsg::Node> node;
    if (e.kind == geocloud::EntityKind::Model) {
      if (e.modelPath.empty()) throw std::runtime_error("model-unavailable");
      const double emphasis = highlight ? 1.08 : 1.0;
      const geo::ModelFrame frame = geo::modelFrame(
        e.lon, e.lat, e.orientation.x, e.orientation.y, e.orientation.z,
        e.scale.x * emphasis, e.scale.y * emphasis, e.scale.z * emphasis);
      const geo::Ecef at = geo::lonLatHeightToEcef({e.lon, e.lat, e.heightM});
      auto placed = vsg::MatrixTransform::create(vsg::dmat4(
        frame.x.x, frame.x.y, frame.x.z, 0.0,
        frame.y.x, frame.y.y, frame.y.z, 0.0,
        frame.z.x, frame.z.y, frame.z.z, 0.0,
        at.x - ctx.origin.ecef.x, at.y - ctx.origin.ecef.y, at.z - ctx.origin.ecef.z, 1.0));
      placed->addChild(loadModel(e.modelPath));
      node = placed;
    } else if (e.kind == geocloud::EntityKind::Box || e.kind == geocloud::EntityKind::Cylinder ||
               e.kind == geocloud::EntityKind::Ellipsoid ||
               ((e.kind == geocloud::EntityKind::Polygon || e.kind == geocloud::EntityKind::Rectangle ||
                 e.kind == geocloud::EntityKind::Ellipse) && e.hasExtrusion)) {
      node = geocloud::mesh::buildSolidEntityNode(
        e, ctx.origin, cssColor(e.style.color, e.style.opacity, highlight), cssColor(e.outlineColor, 1.0, highlight),
        viewportW, viewportH);
    } else {
    vector::ClampedFeature feature;
    feature.id = e.id;
    const bool footprint = e.kind == geocloud::EntityKind::Polygon || e.kind == geocloud::EntityKind::Rectangle ||
                           e.kind == geocloud::EntityKind::Ellipse;
    feature.kind = (e.kind == geocloud::EntityKind::Polyline) ? vector::GeomKind::LineString
                  : footprint ? vector::GeomKind::Polygon
                  : vector::GeomKind::Point;
    if (feature.kind == vector::GeomKind::Point) {
      feature.rings.push_back({{e.lon, e.lat, e.heightM}});
    } else {
      std::vector<std::uint32_t> counts = e.ringCounts;
      const size_t total = e.positions.size() / 3;
      if (counts.empty() && total > 0) counts.push_back(static_cast<std::uint32_t>(total));
      size_t cursor = 0;
      for (std::uint32_t n : counts) {
        std::vector<geo::LonLatHeight> ring;
        for (std::uint32_t i = 0; i < n && cursor < total; ++i, ++cursor) {
          ring.push_back({e.positions[cursor * 3], e.positions[cursor * 3 + 1], e.positions[cursor * 3 + 2]});
        }
        if (!ring.empty()) feature.rings.push_back(std::move(ring));
      }
    }
    const vsg::vec4 bodyColor = cssColor(e.style.color, e.style.opacity, highlight);
    const vsg::vec4 outlineColor = cssColor(e.outlineColor, 1.0, highlight);
    const float pixelSize = static_cast<float>(e.pixelSize * (highlight ? 1.35 : 1.0));
    if (e.kind == geocloud::EntityKind::Point || e.kind == geocloud::EntityKind::Billboard ||
        e.kind == geocloud::EntityKind::Label) {
      node = vector::buildScreenMarker({e.lon, e.lat, e.heightM}, pixelSize, bodyColor,
                                       e.kind != geocloud::EntityKind::Billboard, ctx.origin, viewportW, viewportH);
      if (!node) throw std::runtime_error("entity-build-failed");
    } else if (e.kind == geocloud::EntityKind::Polyline && e.widthIsPixels) {
      vector::ScreenStroke stroke;
      if (!feature.rings.empty()) stroke.points = feature.rings[0];
      node = vector::buildScreenLines({stroke}, ctx.origin, static_cast<float>(e.style.width), bodyColor, viewportW, viewportH);
      if (!node) throw std::runtime_error("entity-build-failed");
    } else {
    vector::VectorVsgOptions opt;
    opt.overridePointColor = true;
    opt.overrideLineColor = true;
    opt.overrideOutlineColor = true;
    opt.pointColor = bodyColor;
    opt.lineColor = bodyColor;
    opt.outlineColor = outlineColor;
    opt.fillColor = bodyColor;
    opt.lineWidthM = static_cast<float>(std::clamp(e.style.width, 0.05, 5000.0));
    const bool footprintShape = e.kind == geocloud::EntityKind::Polygon || e.kind == geocloud::EntityKind::Rectangle ||
                                e.kind == geocloud::EntityKind::Ellipse;
    opt.fillPolygons = footprintShape && e.fill;
    opt.drawOutline = e.outline && !e.widthIsPixels;
    auto body = vector::buildVectorVsgNode({feature}, ctx.origin, opt);
    vsg::ref_ptr<vsg::Node> screenOutline;
    if (footprintShape && e.outline && e.widthIsPixels) {
      std::vector<vector::ScreenStroke> strokes;
      for (const auto& ring : feature.rings) {
        vector::ScreenStroke stroke;
        stroke.points = ring;
        stroke.closed = true;
        strokes.push_back(std::move(stroke));
      }
      screenOutline = vector::buildScreenLines(strokes, ctx.origin, static_cast<float>(e.style.width), outlineColor, viewportW, viewportH);
    }
    if (body && screenOutline) {
      auto group = vsg::Group::create();
      group->addChild(body);
      group->addChild(screenOutline);
      node = group;
    } else if (screenOutline) {
      node = screenOutline;
    } else {
      node = body;
    }
    if (!node) throw std::runtime_error("entity-build-failed");
    }
    }
#if defined(GEOCLOUD_HAS_FREETYPE) && GEOCLOUD_HAS_FREETYPE
    if (!e.labelText.empty()) {
      try {
        vector::FontFace font(vector::resolveFontPath(), 0, 48);
        vector::LabelAnchor anchor;
        anchor.text = e.labelText;
        anchor.llh = {e.lon, e.lat, e.heightM};
        anchor.featureId = e.id;
        vector::LabelVsgOptions labelOpt;
        labelOpt.heightM = 28.f;
        const double markerM = (e.kind == geocloud::EntityKind::Point ||
                                 e.kind == geocloud::EntityKind::Billboard ||
                                 e.kind == geocloud::EntityKind::Label)
          ? ([&] {
              const double mpp = metresPerPixel(ctx.camera, e.lon, e.lat, e.heightM);
              return mpp > 0 ? e.pixelSize * mpp : std::max(1.0, e.pixelSize * 0.5);
            })()
          : 6.0;
        labelOpt.extraLiftM = static_cast<float>(std::clamp(markerM * 0.7, 6.0, 40.0));
        if (ctx.camera) {
          geo::Ecef forward{
            ctx.camera->centerEcef.x - ctx.camera->eyeEcef.x,
            ctx.camera->centerEcef.y - ctx.camera->eyeEcef.y,
            ctx.camera->centerEcef.z - ctx.camera->eyeEcef.z};
          const double forwardLen = std::sqrt(geo::dotEcef(forward, forward));
          if (forwardLen > 1e-6) {
            forward = {forward.x / forwardLen, forward.y / forwardLen, forward.z / forwardLen};
            const geo::Ecef right = geo::normalizeEcef(geo::crossEcef(forward, ctx.camera->upEcef));
            if (geo::dotEcef(right, right) > 1e-12) {
              labelOpt.faceCamera = true;
              labelOpt.cameraRight = right;
              labelOpt.cameraUp = geo::crossEcef(right, forward);
            }
          }
        }
        if (auto label = vector::buildLabelBillboards(font, {anchor}, ctx.origin, labelOpt)) {
          auto group = vsg::Group::create();
          group->addChild(node);
          group->addChild(label);
          return group;
        }
        warnings.push_back("label-font-unavailable");
      } catch (...) {
        warnings.push_back("label-font-unavailable");
      }
    }
#else
    if (!e.labelText.empty()) warnings.push_back("label-font-unavailable");
#endif
    return node;
  }

  void rebuild(const geocloud::Entity& e, const Context& ctx, std::vector<std::string>& warnings) {
    auto& bucket = ensureBucket(e.collectionId, ctx);
    auto geometry = buildNode(e, ctx, warnings);
    auto sw = vsg::Switch::create();
    sw->addChild(e.visible && bucket.visible, geometry);
    if (ctx.compile) ctx.compile(sw);
    auto previous = bucket.nodes.find(e.id);
    if (previous != bucket.nodes.end()) {
      auto& children = bucket.group->children;
      children.erase(std::remove(children.begin(), children.end(), previous->second), children.end());
    }
    bucket.group->addChild(sw);
    bucket.nodes[e.id] = sw;
  }

  nlohmann::json mutateOne(const nlohmann::json& msg, const Context& ctx, nlohmann::json reply, bool update) {
    if (!msg.contains("entity") || !msg["entity"].is_object()) {
      reply["error"] = "invalid-entity";
      return reply;
    }
    geocloud::Entity entity;
    std::string err;
    if (!geo::entityFromClientJson(msg["entity"], msg.value("collectionId", "viewer"), entity, err)) {
      reply["error"] = err;
      return reply;
    }
    err = geo::resolveEntityHeights(entity, ctx.sample);
    if (!err.empty()) {
      reply["error"] = err;
      return reply;
    }
    geocloud::Entity stored;
    if (update) {
      geocloud::Entity existing;
      if (!collection.get(entity.id, existing)) { reply["error"] = "entity-not-found"; return reply; }
      if (existing.collectionId != entity.collectionId) { reply["error"] = "collection-mismatch"; return reply; }
      entity.sessionId = existing.sessionId;
      entity.scope = existing.scope;
      if (!collection.update(entity)) { reply["error"] = "entity-not-found"; return reply; }
      collection.get(entity.id, stored);
    } else {
      auto st = collection.add(std::move(entity), stored);
      if (!st) { reply["error"] = st.message.empty() ? "entity-rejected" : st.message; return reply; }
    }
    std::vector<std::string> warnings;
    try {
      rebuild(stored, ctx, warnings);
    } catch (const std::exception& ex) {
      if (!update) collection.remove(stored.id);
      reply["error"] = ex.what();
      return reply;
    }
    reply["ok"] = true;
    reply["phase"] = "ready";
    reply["accepted"] = true;
    reply["entity"] = geo::entityToClientJson(stored);
    if (!warnings.empty()) reply["warnings"] = warnings;
    return reply;
  }

  nlohmann::json removeOne(const nlohmann::json& msg, nlohmann::json reply) {
    const std::string id = msg.value("id", "");
    geocloud::Entity existing;
    if (!collection.get(id, existing)) { reply["error"] = "entity-not-found"; return reply; }
    if (msg.contains("collectionId") && msg.value("collectionId", "") != existing.collectionId) {
      reply["error"] = "collection-mismatch";
      return reply;
    }
    auto bucket = buckets.find(existing.collectionId);
    if (bucket != buckets.end()) {
      auto node = bucket->second.nodes.find(id);
      if (node != bucket->second.nodes.end()) {
        auto& children = bucket->second.group->children;
        children.erase(std::remove(children.begin(), children.end(), node->second), children.end());
        bucket->second.nodes.erase(node);
      }
    }
    highlighted.erase(id);
    collection.remove(id);
    reply["ok"] = true;
    reply["phase"] = "ready";
    reply["accepted"] = true;
    reply["id"] = id;
    return reply;
  }

  nlohmann::json getOne(const nlohmann::json& msg, nlohmann::json reply) {
    geocloud::Entity existing;
    if (!collection.get(msg.value("id", ""), existing)) { reply["error"] = "entity-not-found"; return reply; }
    reply["ok"] = true;
    reply["phase"] = "ready";
    reply["accepted"] = true;
    reply["entity"] = geo::entityToClientJson(existing);
    return reply;
  }

  nlohmann::json pageEntities(const std::string& collectionId, const std::string& cursor, int limit) const {
    auto items = collection.queryByCollection(collectionId);
    std::sort(items.begin(), items.end(), [](const geocloud::Entity& a, const geocloud::Entity& b) { return a.id < b.id; });
    nlohmann::json page = nlohmann::json::array();
    bool seen = cursor.empty();
    for (const auto& e : items) {
      if (!seen) { if (e.id == cursor) seen = true; continue; }
      if (static_cast<int>(page.size()) >= limit) break;
      page.push_back(geo::entityToClientJson(e));
    }
    return page;
  }

  nlohmann::json listSome(const nlohmann::json& msg, nlohmann::json reply) {
    const std::string collectionId = msg.value("collectionId", "");
    if (!geo::collectionIdOk(collectionId)) { reply["error"] = "invalid-collection"; return reply; }
    int limit = msg.value("limit", 100);
    if (limit < 1) limit = 1;
    if (limit > 200) limit = 200;
    const std::string cursor = msg.value("cursor", "");
    auto page = pageEntities(collectionId, cursor, limit);
    reply["ok"] = true;
    reply["phase"] = "ready";
    reply["accepted"] = true;
    reply["entities"] = std::move(page);
    const auto all = collection.queryByCollection(collectionId);
    reply["total"] = all.size();
    if (!reply["entities"].empty()) reply["nextCursor"] = reply["entities"].back().value("id", "");
    return reply;
  }

  nlohmann::json highlightOne(const nlohmann::json& msg, const Context& ctx, nlohmann::json reply) {
    const std::string id = msg.value("id", "");
    if (!msg.contains("enabled") || !msg["enabled"].is_boolean()) { reply["error"] = "invalid-highlight"; return reply; }
    geocloud::Entity existing;
    if (!collection.get(id, existing)) { reply["error"] = "entity-not-found"; return reply; }
    const bool enabled = msg["enabled"].get<bool>();
    std::vector<std::string> refresh;
    if (enabled) {
      for (const auto& old : highlighted) if (old != id) refresh.push_back(old);
      highlighted.clear();
      highlighted.insert(id);
    } else {
      highlighted.erase(id);
    }
    std::vector<std::string> warnings;
    for (const auto& old : refresh) {
      geocloud::Entity prior;
      if (collection.get(old, prior)) rebuild(prior, ctx, warnings);
    }
    rebuild(existing, ctx, warnings);
    reply["ok"] = true;
    reply["phase"] = "ready";
    reply["accepted"] = true;
    reply["id"] = id;
    reply["enabled"] = enabled;
    return reply;
  }

  nlohmann::json setCollectionVisible(const nlohmann::json& msg, const Context& ctx, nlohmann::json reply) {
    const std::string collectionId = msg.value("collectionId", "");
    if (!geo::collectionIdOk(collectionId)) { reply["error"] = "invalid-collection"; return reply; }
    if (!msg.contains("visible") || !msg["visible"].is_boolean()) { reply["error"] = "invalid-visibility"; return reply; }
    auto& bucket = ensureBucket(collectionId, ctx);
    bucket.visible = msg["visible"].get<bool>();
    if (bucket.root) bucket.root->setAllChildren(bucket.visible);
    reply["ok"] = true;
    reply["phase"] = "ready";
    reply["accepted"] = true;
    reply["collectionId"] = collectionId;
    reply["visible"] = bucket.visible;
    return reply;
  }

  nlohmann::json mountCollection(const nlohmann::json& msg, const Context& ctx, nlohmann::json reply) {
    const std::string collectionId = msg.value("collectionId", "");
    if (!geo::collectionIdOk(collectionId)) { reply["error"] = "invalid-collection"; return reply; }
    ensureBucket(collectionId, ctx);
    reply["ok"] = true;
    reply["phase"] = "ready";
    reply["accepted"] = true;
    reply["collectionId"] = collectionId;
    return reply;
  }

  nlohmann::json removeCollection(const nlohmann::json& msg, nlohmann::json reply) {
    const std::string collectionId = msg.value("collectionId", "");
    if (!geo::collectionIdOk(collectionId)) { reply["error"] = "invalid-collection"; return reply; }
    auto items = collection.queryByCollection(collectionId);
    for (const auto& e : items) {
      highlighted.erase(e.id);
      collection.remove(e.id);
    }
    auto bucket = buckets.find(collectionId);
    if (bucket != buckets.end()) {
      detach(bucket->second);
      buckets.erase(bucket);
    }
    reply["ok"] = true;
    reply["phase"] = "ready";
    reply["accepted"] = true;
    reply["collectionId"] = collectionId;
    reply["removed"] = items.size();
    return reply;
  }

  nlohmann::json applyBatch(const nlohmann::json& msg, const Context& ctx, nlohmann::json reply) {
    if (!msg.contains("items") || !msg["items"].is_array() || msg["items"].empty()) {
      reply["error"] = "empty-batch";
      return reply;
    }
    const bool atomic = msg.value("atomic", false);
    if (atomic) {
      for (const auto& item : msg["items"]) {
        const std::string itemOp = item.value("operation", "");
        if (itemOp == "remove") {
          geocloud::Entity existing;
          if (!collection.get(item.value("id", ""), existing)) { reply["error"] = "entity-not-found"; return reply; }
        } else if (itemOp == "add" || itemOp == "update") {
          geocloud::Entity entity;
          std::string err;
          if (!item.contains("entity") || !geo::entityFromClientJson(item["entity"], msg.value("collectionId", "viewer"), entity, err)) {
            reply["error"] = err.empty() ? "invalid-entity" : err;
            return reply;
          }
          geocloud::Entity existing;
          const bool found = static_cast<bool>(collection.get(entity.id, existing));
          if (itemOp == "add" && !entity.id.empty() && found) { reply["error"] = "entity id exists"; return reply; }
          if (itemOp == "update" && !found) { reply["error"] = "entity-not-found"; return reply; }
        } else {
          reply["error"] = "unknown-operation";
          return reply;
        }
      }
    }
    nlohmann::json results = nlohmann::json::array();
    int succeeded = 0;
    int index = 0;
    for (const auto& item : msg["items"]) {
      nlohmann::json one = item;
      if (!one.contains("collectionId") && msg.contains("collectionId")) one["collectionId"] = msg["collectionId"];
      if (msg.contains("requestId")) one["requestId"] = msg["requestId"];
      const std::string itemOp = one.value("operation", "");
      nlohmann::json itemReply = envelope(one, false, "failed", itemOp);
      if (itemOp == "add") itemReply = mutateOne(one, ctx, itemReply, false);
      else if (itemOp == "update") itemReply = mutateOne(one, ctx, itemReply, true);
      else if (itemOp == "remove") itemReply = removeOne(one, itemReply);
      else itemReply["error"] = "unknown-operation";
      const bool ok = itemReply.value("ok", false);
      if (ok) ++succeeded;
      results.push_back({
        {"index", index++},
        {"ok", ok},
        {"phase", itemReply.value("phase", "failed")},
        {"id", itemReply.contains("entity") ? itemReply["entity"].value("id", "") : itemReply.value("id", "")},
        {"error", itemReply.value("error", "")}
      });
    }
    const int total = static_cast<int>(results.size());
    reply["results"] = std::move(results);
    reply["partial"] = succeeded > 0 && succeeded < total;
    reply["ok"] = succeeded == total;
    reply["phase"] = succeeded > 0 ? "ready" : "failed";
    reply["accepted"] = reply["ok"];
    return reply;
  }
};
