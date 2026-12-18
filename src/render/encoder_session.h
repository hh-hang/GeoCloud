#pragma once
// GeoCloud 单会话渲染、硬件编码、WebRTC 与 DataChannel 控制循环实现
#include <windows.h>
#include "nv12_convert.h"
#include "video_backend.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <array>
#include "webrtc_session.h"
#include <thread>
#include <atomic>
#include <deque>
#include <memory>
#include "pipeline_worker.h"
#include "service_stats.h"
#include "scene_jobs.h"
#include "dual_share_smoke.h"
#include "globe_scene.h"
#include "globe_smoke.h"
#include "../cesium/cesium_globe.h"
#include "gpu_render_engine.h"
#include "../geo/geo_dc_session.h"
#include "../geo/geo_layer_protocol.h"
#include "entity_layer.h"
#include "../tileset/tileset_json.h"
#include "../tileset/sse_selector.h"
#include "../tileset/tileset_session.h"
#include "../perf/benchmark_recorder.h"
#include "../perf/gpu_timestamp_profiler.h"
#include "../perf/workload_metrics.h"
#include "desktop_preview.h"
#include "../demand/frame_demand_controller.h"
#include "../demand/live_tile_refresh.h"
#include "../cache/tile_content_cache.h"
#include "../demand/tile_demand_hub.h"
#include <unordered_map>
#include <unordered_set>
#define VKC(x) do { VkResult _r = (x); if (_r != VK_SUCCESS) throw std::runtime_error(std::string(#x) + ": VkResult=" + std::to_string(_r)); } while (0)
using Clock=std::chrono::steady_clock;
double ms(Clock::time_point a,Clock::time_point b){return std::chrono::duration<double,std::milli>(b-a).count();}
void require(bool v,const char* msg){if(!v) throw std::runtime_error(msg);}
static int configuredGpuDevice(){
  if (const char* value = std::getenv("GEOCLOUD_GPU_DEVICE"); value && *value) return std::stoi(value);
  const char* value = std::getenv("GEOCLOUD_CUDA_DEVICE");
  return value && *value ? std::stoi(value) : 0;
}
struct SessionNetwork {
  std::string address="127.0.0.1";
  int udpBase=41000;
  SessionNetwork(){
    if (const char* value=std::getenv("GEOCLOUD_BIND_ADDRESS"); value&&*value) address=value;
    if (const char* value=std::getenv("GEOCLOUD_UDP_BASE"); value&&*value) udpBase=std::stoi(value);
    require(udpBase>=1024&&udpBase<=65336,"Invalid GEOCLOUD_UDP_BASE");
  }
};
double seconds95(){return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();}
void recordPerf98(const std::string& category, Json payload){perf::recordBenchmarkEvent(category, std::move(payload));}
Json qualityJson95(const Adaptive95& a,bool hevc,bool sameSizeOnly=false){
  // 双会话 P0 设 GEOCLOUD_ADAPTIVE_BITRATE=0：仅同分辨率档位（码率/FPS）可调。
  if(const char* ad=std::getenv("GEOCLOUD_ADAPTIVE_BITRATE");ad&&std::string(ad)=="0")sameSizeOnly=true;
  const auto& q=a.current;Json choices=Json::array();
  if(hevc)for(auto& c:a.choices())if(!sameSizeOnly||(c.w==q.w&&c.h==q.h))choices.push_back(c.id);
  return {{"type","quality-state"},{"enabled",hevc},{"automatic",hevc&&a.automatic},{"quality",q.id},{"width",q.w},{"height",q.h},{"targetFps",q.fps},{"targetKbps",q.kbps},{"revision",a.revision},{"choices",choices}};
}
struct LinkCounts95 {uint64_t submitted=0,completed=0,cameraUpdates=0,producerDuringEncode=0,copyFrames=0,perFrameIdle=0;size_t peak=0;};
static geocloud::CesiumTilesetLayer registeredTileset(const Json& source) {
  geocloud::CesiumTilesetLayer layer;
  layer.id = source.at("id").get<std::string>();
  layer.datasetId = source.at("datasetId").get<std::string>();
  layer.ionAssetId = source.value("assetId", std::int64_t{0});
  layer.source = layer.ionAssetId > 0
      ? ("ion://" + std::to_string(layer.ionAssetId))
      : source.at("source").get<std::string>();
  layer.error = source.value("error", "");
  if (source.contains("up")) {
    layer.up = source.at("up").get<std::array<double, 3>>();
    layer.defaultHeightM = source.at("heightOffsetM").get<double>();
    layer.supportsHeight = true;
  }
  return layer;
}

static Json registeredCatalog(const std::string& runtimeLink) {
  const char* path = std::getenv("GEOCLOUD_SCENE_CATALOG");
  if (!path || !*path) return Json();
  std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
  if (!file) throw std::runtime_error("Cannot read the scene catalog");
  Json catalog;
  file >> catalog;
  Json result = catalog.at("native");
  if (!runtimeLink.empty()) {
    std::ifstream link(std::filesystem::u8path(runtimeLink), std::ios::binary);
    if (link) {
      Json pointer;
      link >> pointer;
      std::ifstream transient(std::filesystem::u8path(pointer.at("path").get<std::string>()), std::ios::binary);
      if (transient) {
        Json overlay;
        transient >> overlay;
        for (const auto* section : {"scenes", "tilesets", "vectors", "imagery", "terrain", "models"}) {
          if (overlay.at("native").contains(section)) {
            if (!result.contains(section)) result[section] = Json::object();
            for (const auto& entry : overlay.at("native").at(section).items())
              result[section][entry.key()] = entry.value();
          }
        }
      }
    }
  }
  return result;
}

static bool attachModelPaths(Json& msg, const std::string& runtimeLink, std::string& err) {
  auto resolve = [&](Json& entity) -> bool {
    if (!entity.is_object()) return true;
    entity.erase("modelPath");
    std::string resourceId;
    if (entity.contains("model") && entity["model"].is_object()) {
      const auto& model = entity["model"];
      if (model.contains("url") || model.contains("uri") || model.contains("path")) return true;
      if (model.contains("resourceId") && model["resourceId"].is_string())
        resourceId = model["resourceId"].get<std::string>();
    } else if (entity.value("kind", "") == "Model" && entity.contains("modelDatasetId") && entity["modelDatasetId"].is_string()) {
      resourceId = entity["modelDatasetId"].get<std::string>();
    }
    if (resourceId.empty()) return true;
    Json catalog;
    try { catalog = registeredCatalog(runtimeLink); }
    catch (...) { err = "model-not-found"; return false; }
    if (catalog.is_null() || !catalog.contains("models") || !catalog["models"].is_object() || !catalog["models"].contains(resourceId)) {
      err = "model-not-found";
      return false;
    }
    const auto& entry = catalog["models"][resourceId];
    if (!entry.is_object() || !entry.contains("path") || !entry["path"].is_string() || entry["path"].get<std::string>().empty()) {
      err = "model-not-found";
      return false;
    }
    entity["modelPath"] = entry["path"];
    return true;
  };
  if (msg.contains("entity") && msg["entity"].is_object() && !resolve(msg["entity"])) return false;
  if (msg.contains("items") && msg["items"].is_array()) {
    for (auto& item : msg["items"]) {
      if (item.is_object() && item.contains("entity") && item["entity"].is_object() && !resolve(item["entity"])) return false;
    }
  }
  return true;
}

static geocloud::CesiumGlobe::Options liveGlobeOptions(const geo::CameraRelativeOrigin& origin) {
  auto options=geocloud::CesiumGlobe::optionsFromEnv(origin.ecef.x, origin.ecef.y, origin.ecef.z);
  if (const char* raw = std::getenv("GEOCLOUD_RUNTIME_TILESETS"); raw && *raw) {
    for (const auto& source : Json::parse(raw)) {
      options.runtimeTilesets.emplace_back(registeredTileset(source));
    }
  }
  return options;
}

static void initGlobeView(geo::GeoDcSession& dc, SceneRenderer& renderer,
                          const GlobeLiveScene& globe, const vsg::ref_ptr<vsg::Node>& root,
                          int width, int height, double overviewLon, int cesiumSlot = -1) {
  dc.setOriginFromLonLatHeight({globe.lonC, globe.latC, 0.0});
  dc.origin = globe.origin;
  dc.globe.bindScene(root, globe.origin);
  dc.globe.setTerrain(dc.terrain);
  if (globe.cesium && cesiumSlot >= 0) {
    auto cesium = globe.cesium;
    dc.globe.setSurfaceQuery({
      [cesium, cesiumSlot](const geo::Ecef& origin, const geo::Ecef& dir) {
        return cesium->pickSurface(cesiumSlot, origin, dir);
      },
      [cesium, cesiumSlot](double lonDeg, double latDeg) {
        return cesium->sampleTerrainHeight(cesiumSlot, lonDeg, latDeg);
      },
    });
  }
  dc.globe.resize(width, height, 45);
  dc.globe.setOverview(overviewLon, globe.latC, globe.eyeHeightM);
  dc.globeControls = true;
  dc.tilesetAabbs = globe.tilesetPickAabbs;
  dc.syncScene(renderer);
  renderer.setEarthOrigin({globe.origin.ecef.x, globe.origin.ecef.y, globe.origin.ecef.z});
  renderer.setAtmosphereActive(true);
  renderer.setClipRange(1.0, 2.5e8);
}

struct Encoder {
  bool hevc = false;
  HevcSps942 hevcSps{};
  int frameWidth = 0, frameHeight = 0, frameRate = 0;
  std::string modelPath;
  bool hasFrames = false;
  tileset::TilesetSession* tiles = nullptr; // 可选阶段 D-1 live 刷新目标（Encoder 外持有）
  const Json* scenePresets = nullptr;
  std::string sceneId;
  std::string sceneRevision;
  std::string runtimeCatalogLink;
  std::unique_ptr<GlobeLiveScene> ownedGlobe;
  GlobeLiveScene* globeScene = nullptr; // 可选 C4b GPU 影像重烘焙目标
  int cesiumSlot = -1; // 0/1：该编码线程对应的 Cesium ViewGroup
  std::uint64_t cesiumRevision = 0;
  std::unordered_map<std::string, Json> pendingTilesetAdds;
  std::unordered_map<std::string, VectorLayerView> runtimeVectors;
  EntityScene entities;
  geocloud::AtmosphereSettings envSettings{};
  std::unique_ptr<geo::GeoDcSession> geoDc = std::make_unique<geo::GeoDcSession>(); // 阶段 D1 geo DataChannel
  int deviceOrdinal = 0;
  VideoBackendKind backendKind = VideoBackendKind::Auto;
  std::shared_ptr<geocloud::AmfVulkanContext> sharedAmfContext;
  std::unique_ptr<IVideoBackend> backend;
  std::unique_ptr<geocloud::DesktopPreview> desktopPreview;

  ~Encoder() {
    const auto stop = [](GlobeLiveScene* scene) {
      if (scene && scene->cesium) scene->cesium->stopCompile();
    };
    if (ownedGlobe) stop(ownedGlobe.get());
    if (globeScene && globeScene != ownedGlobe.get()) stop(globeScene);
  }

  SceneRenderer& scene() { return backend->scene(); }
  const SceneRenderer& scene() const { return backend->scene(); }
  VkDevice vkDevice() const { return backend->vkDevice(); }
  const char* backendName() const { return backend ? backend->backendName() : "UNKNOWN"; }

  void init(int ordinal, const Quality95& quality, int levelCeiling, const std::string& model,
            SceneRenderer* sharedDevice = nullptr, vsg::ref_ptr<vsg::Node> prepared = {},
            std::mutex* queueMutex = nullptr, bool compatibilityMode = false,
            VideoBackendKind kind = VideoBackendKind::Auto,
            std::shared_ptr<geocloud::AmfVulkanContext> amfCtx = {}) {
    deviceOrdinal = ordinal;
    modelPath = model;
    backendKind = kind;
    sharedAmfContext = std::move(amfCtx);

    VideoBackendConfig cfg{};
    cfg.ordinal = ordinal;
    cfg.quality = quality;
    cfg.levelCeiling = levelCeiling;
    cfg.modelPath = model;
    cfg.sharedDevice = sharedDevice;
    cfg.prepared = std::move(prepared);
    cfg.queueMutex = queueMutex;
    cfg.compatibilityMode = compatibilityMode;
    cfg.requestedBackend = kind;
    cfg.sharedAmfContext = sharedAmfContext;

    backend = createVideoBackend(kind);
    backend->init(cfg);
    hevc = backend->isHevc();
    frameWidth = backend->frameWidth();
    frameHeight = backend->frameHeight();
    frameRate = backend->frameRate();
  }

  std::string profile() {
    auto result = backend->profile();
    hevcSps = backend->hevcSps();
    return result;
  }

  WebRtcVideoFormat videoFormat() {
    auto actualProfile = profile();
    return {std::move(actualProfile), frameWidth, frameHeight, frameRate, hevc, hevcSps};
  }

  uint64_t frameBase = 0;

  // 仅在编码器/发送队列与 GPU 流 drain 后调用。
  bool reconfigureRate(const Quality95& target, const std::string& negotiated) {
    const bool ok = backend->reconfigureRate(target, negotiated);
    if (ok) {
      frameRate = backend->frameRate();
      hevcSps = backend->hevcSps();
    }
    return ok;
  }

  VectorLayerView* vectorView() {
    if (!globeScene || cesiumSlot < 0 || cesiumSlot >= int(globeScene->vectorViews.size())) return nullptr;
    auto& view = globeScene->vectorViews[cesiumSlot];
    return view.node ? &view : nullptr;
  }

  geocloud::CesiumGlobe* liveGlobe() const {
    return globeScene && cesiumSlot >= 0 ? globeScene->cesium.get() : nullptr;
  }

  void finishTilesetAdd(WebRtcSession& session) {
    if (pendingTilesetAdds.empty() || !liveGlobe()) return;
    const auto states = liveGlobe()->tilesetStates(cesiumSlot);
    std::vector<std::string> done;
    for (auto& [id, reply] : pendingTilesetAdds) {
      const auto found = std::find_if(states.begin(), states.end(), [&](const geocloud::CesiumTilesetState& state) {
        return state.layer && state.layer->id == id;
      });
      if (found == states.end()) {
        reply["ok"] = false;
        reply["error"] = "tileset-load-cancelled";
        session.sendControl(reply);
        done.push_back(id);
        continue;
      }
      if (found->phase == geocloud::CesiumTilesetPhase::Loading) continue;
      reply["ok"] = found->phase == geocloud::CesiumTilesetPhase::Ready;
      if (found->phase == geocloud::CesiumTilesetPhase::Ready) {
        reply["heightOffsetM"] = found->heightM;
        reply["visible"] = found->visible;
        if (found->hasBounds) {
          reply["boundingSphere"] = {
            {"center", Json::array({found->centerEcef[0], found->centerEcef[1], found->centerEcef[2]})},
            {"radius", found->radiusM}
          };
        }
      } else {
        reply["error"] = found->error.empty() ? "tileset-load-cancelled" : found->error;
      }
      session.sendControl(reply);
      done.push_back(id);
    }
    for (const auto& id : done) pendingTilesetAdds.erase(id);
  }

  bool handleTilesetLayer(const std::string& operation, const Json& command, Json& reply,
                          WebRtcSession& session) {
    auto* globe = liveGlobe();
    const auto id = command.find("layerId");
    std::string error;
    if (!globe) {
      error = "tileset-unavailable";
    } else if (id == command.end() || !id->is_string()) {
      error = "unknown-layer";
    } else if (operation == "addTileset") {
      const std::string layerId = id->get<std::string>();
      if (pendingTilesetAdds.count(layerId)) {
        error = "tileset-loading";
      } else {
        try {
          const auto catalog = registeredCatalog(runtimeCatalogLink);
          if (!catalog.is_null()) {
            const auto& tilesets = catalog.at("tilesets");
            const auto source = tilesets.find(layerId);
            if (source != tilesets.end()) globe->registerTileset(registeredTileset(*source));
          }
          error = globe->addTileset(cesiumSlot, layerId);
        } catch (const std::exception& failure) {
          error = failure.what();
        }
        if (error.empty()) {
          reply["layerId"] = layerId;
          pendingTilesetAdds.emplace(layerId, std::move(reply));
          finishTilesetAdd(session);
          return false;
        }
      }
    } else if (operation == "removeTileset") {
      const std::string layerId = id->get<std::string>();
      error = globe->removeTileset(cesiumSlot, layerId);
      if (auto pending = pendingTilesetAdds.find(layerId); pending != pendingTilesetAdds.end()) {
        auto cancelled = std::move(pending->second);
        pendingTilesetAdds.erase(pending);
        cancelled["ok"] = false;
        cancelled["error"] = "tileset-load-cancelled";
        session.sendControl(cancelled);
      }
    } else if (operation == "setTilesetVisible") {
      const auto visible = command.find("visible");
      error = visible != command.end() && visible->is_boolean()
          ? globe->setTilesetVisible(cesiumSlot, id->get<std::string>(), visible->get<bool>())
          : "invalid-visibility";
      if (error.empty()) reply["visible"] = visible->get<bool>();
    } else {
      const auto height = command.find("heightOffsetM");
      error = height != command.end() && height->is_number()
          ? globe->setTilesetHeight(cesiumSlot, id->get<std::string>(), height->get<double>())
          : "invalid-height-offset";
    }
    reply["ok"] = error.empty();
    if (!error.empty()) reply["error"] = std::move(error);
    return true;
  }

  Json cameraState() const {const auto& sc=scene();return {{"center",{sc.center.x,sc.center.y,sc.center.z}},{"distance",sc.distance},{"yaw",sc.yaw},{"elevation",sc.elevation},{"radius",sc.radius}};}
  void cameraJob(const Json& j){auto& sc=scene();const auto op=j.at("operation").get<std::string>();if(op=="camera-reset"){sc.center=sc.homeCenter;sc.distance=sc.radius*3;sc.yaw=.7;sc.elevation=.45;}else if(op=="camera-set"){auto c=j.at("camera");auto xyz=c.at("center");double x=xyz.at(0),y=xyz.at(1),z=xyz.at(2),d=c.at("distance"),yaw=c.at("yaw"),el=c.at("elevation");require(std::isfinite(x)&&std::isfinite(y)&&std::isfinite(z)&&std::isfinite(d)&&std::isfinite(yaw)&&std::isfinite(el)&&d>0,"Invalid camera");sc.center={x,y,z};sc.distance=std::clamp(d,sc.radius*.05,sc.radius*100);sc.yaw=std::remainder(yaw,6.283185307179586);sc.elevation=std::clamp(el,-1.4,1.4);}sc.updateCamera();}

  void replaceScene(GlobeLiveScene* globe, int slot, const vsg::ref_ptr<vsg::Node>& root,
                    const std::string& model) {
    if (globeScene && globeScene->cesium && backend->scene().viewer)
      globeScene->cesium->drainViewer(*backend->scene().viewer);
    auto nextCamera = std::make_unique<geo::GeoDcSession>();
    backend->drain();
    std::lock_guard<std::mutex> lock(*backend->sharedQueueMutex());
    VKC(vkDeviceWaitIdle(backend->vkDevice()));
    SceneRenderer next;
    auto& curScene = backend->scene();
    next.instance = curScene.instance;
    next.physical = curScene.physical;
    next.device = curScene.device;
    next.init(backend->queueFamily(), frameWidth, frameHeight, curScene.directHandles,
              !backend->isPipeline(), backend->isPipeline(), &model, root);
    if (globe) {
      next.setAtmosphereSettings(envSettings);
      initGlobeView(*nextCamera, next, *globe, root, frameWidth, frameHeight, globe->lonC, slot);
    } else {
      next.setAtmosphereActive(false);
    }
    VKC(vkDeviceWaitIdle(backend->vkDevice()));
    std::swap(curScene, next);
    next.shutdown();
    geoDc = std::move(nextCamera);
    globeScene = globe;
    cesiumSlot = slot;
    cesiumRevision = 0;
    runtimeVectors.clear();
    entities.clear();
  }

  bool selectExample(const std::string& id) {
    if (!scenePresets) throw std::runtime_error("本服务使用共享场景");
    const auto catalog = registeredCatalog(runtimeCatalogLink);
    const auto& presets = catalog.is_null() ? *scenePresets : catalog.at("scenes");
    const auto it = presets.find(id);
    if (it == presets.end()) throw std::runtime_error("未知场景");
    const auto& preset = *it;
    const std::string revision = preset.value("revision", std::string());
    if (id == sceneId && revision == sceneRevision) return false;
    std::unique_ptr<GlobeLiveScene> globe;
    vsg::ref_ptr<vsg::Node> root;
    std::string model;
    std::vector<std::pair<std::string, vsg::ref_ptr<vsg::Switch>>> extraVectors;
    if (preset.at("mode") == "empty") {
      root = vsg::Group::create();
    } else {
      globe = std::make_unique<GlobeLiveScene>();
      globe->origin.setFromLonLatHeight({globe->lonC, globe->latC, 0.0});
      auto options = liveGlobeOptions(globe->origin);
      options.ionAssetId = preset.value("terrainAssetId", 0);
      options.tilesetUrl.clear();
      if (!catalog.is_null()) {
        options.imageryUrl.clear();
        options.imageryCredit.clear();
        options.ionImageryAssetId = 0;
      }
      options.fusedTileset = preset.value("tileset", std::string());
      if (preset.contains("runtimeTilesets")) {
        options.runtimeTilesets.clear();
        for (const auto& source : preset.at("runtimeTilesets"))
          options.runtimeTilesets.emplace_back(registeredTileset(source));
      }
      if (preset.contains("imageryAssetId")) {
        options.imageryUrl.clear();
        options.ionImageryAssetId = preset.at("imageryAssetId").get<std::int64_t>();
      } else if (preset.contains("imageryUrl")) {
        options.imageryUrl = preset.at("imageryUrl").get<std::string>();
        options.ionImageryAssetId = 0;
      }
      if (preset.contains("imageryCredit")) options.imageryCredit = preset.at("imageryCredit").get<std::string>();
      if (preset.contains("terrainUrl")) options.tilesetUrl = preset.at("terrainUrl").get<std::string>();
      if (catalog.is_null() && id == "globe") {
        options.imageryUrl.clear();
        if (!options.ionToken.empty() && !options.ionImageryAssetId) options.ionImageryAssetId = 2;
      }
      const bool listedImagery = preset.contains("imageryLayers") && preset["imageryLayers"].is_array();
      const bool mountActive = preset.contains("activeTilesets") && preset["activeTilesets"].is_array() &&
                               !preset["activeTilesets"].empty();
      if (listedImagery) {
        options.imageryUrl.clear();
        options.imageryCredit.clear();
        options.ionImageryAssetId = 0;
      }
      if (mountActive) options.fusedTileset.clear();
      globe->cesium = geocloud::CesiumGlobe::open(options);
      if (preset.contains("globeShow") && preset["globeShow"].is_boolean())
        globe->cesium->setSurfaceShown(0, preset["globeShow"].get<bool>());
      if (listedImagery) {
        for (const auto& layer : preset["imageryLayers"]) {
          const auto err = globe->cesium->addImageryLayer(
              layer.at("id").get<std::string>(), layer.value("url", std::string()),
              layer.value("assetId", static_cast<std::int64_t>(0)), layer.value("credit", std::string()), 1.0f);
          if (!err.empty()) throw std::runtime_error(err);
        }
      }
      if (mountActive) {
        for (const auto& layerId : preset["activeTilesets"]) {
          const auto err = globe->cesium->addTileset(0, layerId.get<std::string>());
          if (!err.empty()) throw std::runtime_error(err);
        }
      }
      auto group = vsg::Group::create();
      group->addChild(globe->cesium->root(0));
      globe->dynamicVectors[0] = vsg::Group::create();
      group->addChild(globe->dynamicVectors[0]);
      globe->root = group;
      globe->tilesetFused = !options.fusedTileset.empty();
      globe->tilesetPath = options.fusedTileset;
      if (preset.contains("vectorLayers") && preset["vectorLayers"].is_array() && !preset["vectorLayers"].empty()) {
        const auto& layers = preset["vectorLayers"];
        if (!fuseVectorsIntoGlobeScene(*globe, layers[0].at("path").get<std::string>()))
          throw std::runtime_error("无法加载已登记的矢量图层");
        globe->vectorLayerId = layers[0].at("id").get<std::string>();
        globe->vectorDatasetId = layers[0].at("datasetId").get<std::string>();
        for (size_t i = 1; i < layers.size(); ++i) {
          auto sw = buildVectorOverlaySwitch(layers[i].at("path").get<std::string>(), globe->origin);
          if (!sw) throw std::runtime_error("无法加载已登记的矢量图层");
          globe->dynamicVectors[0]->addChild(sw);
          extraVectors.emplace_back(layers[i].at("id").get<std::string>(), sw);
        }
      } else if (preset.contains("vector")) {
        if (!fuseVectorsIntoGlobeScene(*globe, preset.at("vector").get<std::string>()))
          throw std::runtime_error("无法加载已登记的矢量图层");
        globe->vectorLayerId = preset.at("vectorId").get<std::string>();
        globe->vectorDatasetId = preset.at("vectorDatasetId").get<std::string>();
      }
      root = globe->root;
    }
    replaceScene(globe.get(), globe ? 0 : -1, root, model);
    for (const auto& [layerId, node] : extraVectors)
      runtimeVectors.emplace(layerId, VectorLayerView{node, true, true});
    ownedGlobe = std::move(globe);
    sceneId = id;
    sceneRevision = revision;
    return true;
  }

  std::optional<Decision95> runService(WebRtcSession& session,SceneJobs& jobs,Adaptive95& adaptive,Clock::time_point linkOrigin,LinkCounts95& link){
    uint64_t completed=0, submitted=0, appliedCamera=0, producerDuringEncode=0; size_t peakInFlight=0;
    std::deque<std::future<void>> pending,sending;
    std::atomic<bool> workerFailed{false},encodingNow{false};
    size_t maxInFlight=std::min<size_t>(2,SLOTS);
    if(const char* p=std::getenv("GEOCLOUD_MAX_INFLIGHT")){int n=std::stoi(p);require(n>=1&&n<=SLOTS,"MaxInFlight must be 1..Slots");maxInFlight=size_t(n);}
    const bool threaded=backend->isPipeline()&&std::getenv("GEOCLOUD_INLINE_ENCODE")==nullptr;if(!threaded)maxInFlight=1;
    const auto initialCopies=backend->copyCount();
    std::optional<Decision95> change;const auto quality=adaptive.current;const auto revision=adaptive.revision;
    std::atomic<bool> gpuBad{false};
    ServiceWindow window; auto origin=Clock::now();auto nextStats=origin;
    std::atomic<uint64_t> renderedFrames{0};
    std::atomic<double> latestBackendLatencyMs{-1.0};
    auto renderStatsAt=origin;
    uint64_t lastRenderedFrames=0;
    // 捕获状态存活于两 worker；先销毁编码器并 drain，再 sender。
    PipelineWorker sender;PipelineWorker worker;
    auto deadline=origin;const auto period=std::chrono::microseconds(1000000/frameRate);
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,0x2,TIMER_ALL_ACCESS);
    struct TimerGuard{HANDLE h;~TimerGuard(){if(h)CloseHandle(h);}} guard{timer};
    session.qualityState(qualityJson95(adaptive,hevc));
    std::cout<<"[SERVICE ACTIVE] backend="<<backend->backendName()<<" execution="<<(threaded?"pipeline":backend->isPipeline()?"inline":"serial")<<" maxInFlight="<<maxInFlight<<std::endl;
    service98::FrameDemandController demand;
    service98::LiveTileRefreshController liveTiles;
    std::cout<<"[RENDER MODE] "<<demand.modeName()<<" idleTimeoutMs="<< (std::getenv("GEOCLOUD_IDLE_TIMEOUT_MS")?std::getenv("GEOCLOUD_IDLE_TIMEOUT_MS"):"500")
    <<" idleRenderFps="<<demand.idleRenderFps()<<" idleEncodeFps="<<demand.idleEncodeFps()<<std::endl;
    if(demand.mode()!=service98::RenderMode::Continuous)
    std::cout<<"[ADAPTIVE OBSERVE] disabled mode="<<demand.modeName()<<" reason=idle-cadence-is-not-decode-pressure"<<std::endl;
    std::cout<<"[LIVE TILES] "<<(liveTiles.enabled()&&tiles?"enabled":"disabled")
    <<" refreshMs="<<liveTiles.refreshMs()<<" moveEps="<<liveTiles.moveEps()
    <<" session="<<(tiles?tiles->sessionId:"(none)")<<std::endl;
    uint64_t lastSkipLog=0;
    uint64_t lastEncodeSkipLog=0;
    uint64_t seenWakeups=0;
    bool firstEncoded=true;
    auto lastClockTick=origin;
    std::string sentImageryCredit;
    double lastGpuMs=0;
    bool hasLastGpuMs=false;
    const bool gpuTimingEnabled=[&]{
      if(const char* v=std::getenv("GEOCLOUD_GPU_TIMING"); v&&*v){
        std::string s(v); for(auto& c:s) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return !(s=="0"||s=="false"||s=="no"||s=="off");
      }
      return true;
    }();
    for(uint64_t i=0;!session.stopping();++i){
      if(timer){auto remaining=std::chrono::duration_cast<std::chrono::nanoseconds>(deadline-Clock::now()).count();if(remaining>0){LARGE_INTEGER due{};due.QuadPart=-std::max<int64_t>(1,remaining/100);if(!SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)||WaitForSingleObject(timer,INFINITE)!=WAIT_OBJECT_0)std::this_thread::sleep_until(deadline);}}else std::this_thread::sleep_until(deadline);
      if(session.stopping())break;
      if(threaded){while(!pending.empty()&&pending.front().wait_for(std::chrono::seconds(0))==std::future_status::ready){pending.front().get();pending.pop_front();}while(pending.size()>=maxInFlight){pending.front().get();pending.pop_front();}if(workerFailed.load())throw std::runtime_error("Pipeline worker failed");}
      if(session.stopping())break;
      const auto renderSampleAt=Clock::now();
      const double renderSampleSeconds=std::chrono::duration<double>(renderSampleAt-renderStatsAt).count();
      if(renderSampleSeconds>=1.0){
        const auto count=renderedFrames.load(std::memory_order_relaxed);
        Json stats{{"type","render-stats"},{"renderFps",(count-lastRenderedFrames)/renderSampleSeconds}};
        const double backendMs=latestBackendLatencyMs.load(std::memory_order_relaxed);
        if(std::isfinite(backendMs)&&backendMs>=0.0){
          stats["backendLatencyMs"]=backendMs;
        }
        session.sendControl(stats);
        renderStatsAt=renderSampleAt;
        lastRenderedFrames=count;
      }
      bool sceneKey=false;
      jobs.poll();
      if(jobs.ready()){
        const auto op=jobs.job.at("operation").get<std::string>();
        if(op=="quality-set"||op=="quality-bitrate"||op=="quality-auto"){
          try{
            require(hevc,"Adaptive quality is HEVC-only");
            if(op=="quality-auto"){
              bool enabled=jobs.job.at("enabled").get<bool>();
              if(enabled&&demand.mode()!=service98::RenderMode::Continuous){
                enabled=false;
                std::cout<<"[ADAPTIVE AUTO] ignored mode="<<demand.modeName()<<" (observe only in continuous)"<<std::endl;
              }
              adaptive.mode(enabled,seconds95());session.qualityState(qualityJson95(adaptive,hevc));demand.noteQualityChanged();
              jobs.finish("succeeded",{},{{"qualityState",qualityJson95(adaptive,hevc)}});
            }else{
              auto q=op=="quality-set"?adaptive.select(jobs.job.at("quality").get<std::string>()):adaptive.bitrate(jobs.job.at("kbps").get<int>());
              adaptive.mode(false,seconds95());
              if(q.same(adaptive.current)){session.qualityState(qualityJson95(adaptive,hevc));jobs.finish("succeeded",{},{{"qualityState",qualityJson95(adaptive,hevc)}});}
              else{change=Decision95{q,"manual",true};jobs.publish("compiling");break;}
            }
          }catch(const std::exception& e){jobs.finish("failed",e.what());}
        }else if(op=="load"){
          // 待先前帧与 GPU 信号完成前勿改动活图。
          while(!pending.empty()){pending.front().get();pending.pop_front();}while(!sending.empty()){sending.front().get();sending.pop_front();}
          require(completed==submitted,"Incomplete scene drain");backend->drain();VKC(vkDeviceWaitIdle(backend->vkDevice()));
          auto& curScene = backend->scene();
          SceneRenderer candidate;candidate.instance=curScene.instance;candidate.physical=curScene.physical;candidate.device=curScene.device;
          bool success=false;std::string error;
          try{auto path=jobs.job.at("path").get<std::string>();vsg::ref_ptr<vsg::Node> node;if(jobs.loader.valid())node=jobs.loader.get();jobs.publish("compiling");
            candidate.init(backend->queueFamily(),frameWidth,frameHeight,curScene.directHandles,!backend->isPipeline(),backend->isPipeline(),&path,node);
            VKC(vkDeviceWaitIdle(backend->vkDevice()));success=true;
          }catch(const std::exception& e){error=e.what();}
          // 设备丢失致命，非可恢复模型错误。
          VKC(vkDeviceWaitIdle(backend->vkDevice()));
          if(success){modelPath=jobs.job.at("path").get<std::string>();std::swap(curScene,candidate);candidate.shutdown();sceneKey=true;demand.noteSceneChanged();jobs.finish("succeeded",{},{{"modelId",jobs.job.at("modelId")},{"camera",cameraState()}});}
          else{candidate.shutdown();jobs.finish("failed",error,{{"camera",cameraState()}});}
          deadline=Clock::now();
        }else{try{cameraJob(jobs.job);demand.noteCameraMotion(true);jobs.finish("succeeded",{},{{"camera",cameraState()}});}catch(const std::exception& e){jobs.finish("failed",e.what());}}
      }
      if(hevc&&!jobs.active()&&demand.mode()==service98::RenderMode::Continuous)if(auto f=session.takeFeedback(revision,frameWidth,frameHeight)){
        auto decision=adaptive.observe(*f,gpuBad.load(),seconds95());if(decision){change=*decision;break;}
      }
      auto now=Clock::now();if(now-deadline>=period/2)deadline=now;deadline+=period;
      auto c=session.takeCamera();const bool cameraMoved=std::any_of(c.begin(),c.end(),[](double x){return x!=0;});
      if(cameraMoved){backend->scene().input(c[0],c[1],c[2],c[3],c[4]);++appliedCamera;demand.noteCameraMotion(true);}
      // 阶段 D1/C4b：同一 camera DataChannel 上的 geo-camera/geo-pick/geo-layer/geo-entity。
      {
        auto entityContext=[&](){
          EntityScene::Context ctx;
          ctx.parent=(globeScene && cesiumSlot>=0) ? globeScene->dynamicVectors[cesiumSlot] : vsg::ref_ptr<vsg::Group>{};
          ctx.viewportWidth=frameWidth;
          ctx.viewportHeight=frameHeight;
          if(globeScene) ctx.origin=globeScene->origin;
          ctx.sample=[&](double lon, double lat)->std::optional<double>{
            if(auto* globe=liveGlobe()) return globe->sampleTerrainHeight(cesiumSlot, lon, lat);
            return std::nullopt;
          };
          ctx.compile=[&](const vsg::ref_ptr<vsg::Node>& node){
            while(!pending.empty()){pending.front().get();pending.pop_front();}
            if(backend->scene().viewer && backend->scene().viewer->compileManager){
              auto compiled=backend->scene().viewer->compileManager->compile(node);
              if(!compiled) throw std::runtime_error(std::string("VSG entity compile: ")+compiled.message);
              vsg::updateViewer(*backend->scene().viewer, compiled);
            }
          };
          return ctx;
        };
        for(auto& gj:session.takeGeoInbox()){
          if (gj.value("type", "") == "geo-scene") {
            Json reply{{"type", "geo-scene-result"}, {"ok", false}};
            const auto request = gj.find("requestId");
            if (request == gj.end() || !request->is_number_unsigned()) continue;
            reply["requestId"] = *request;
            try {
              const auto id = gj.at("exampleId").get<std::string>();
              if (!scenePresets) throw std::runtime_error("本服务使用共享场景");
              while (!pending.empty()) { pending.front().get(); pending.pop_front(); }
              require(completed == submitted, "Incomplete scene drain");
              if (selectExample(id)) {
                for (auto& [layerId, cancelled] : pendingTilesetAdds) {
                  (void)layerId;
                  cancelled["error"] = "scene-changed";
                  session.sendControl(cancelled);
                }
                pendingTilesetAdds.clear();
                session.sendControl(Json{{"type", "geo-imagery-credit"}});
                sentImageryCredit.clear();
                sceneKey = true;
                reply["changed"] = true;
              }
              reply["sceneId"] = sceneId;
              reply["sceneMode"] = globeScene ? "globe" : "empty";
              reply["ok"] = true;
            } catch (const std::exception& error) {
              reply["error"] = error.what();
            }
            session.sendControl(reply);
          } else if(gj.value("type","")=="geo-layer"){
            const auto operation=gj.find("operation");
            const std::string op=operation!=gj.end() && operation->is_string() ? operation->get<std::string>() : "";
            auto* vector=vectorView();
            if(op=="list"){
              geo::LayerCatalogOptions catOpt;
              if(globeScene){
                catOpt.tilesetFused=globeScene->tilesetFused;
                catOpt.vectorFused=vector && vector->present;
                catOpt.tilesetPath=globeScene->tilesetPath;
                catOpt.vectorPath=globeScene->vectorPath;
                catOpt.vectorId=globeScene->vectorLayerId;
                catOpt.vectorDatasetId=globeScene->vectorDatasetId;
                if(vector) catOpt.vectorVisible=vector->visible;
              }
              const imagery::ImageryEngine* eng=globeScene&&globeScene->imageryEngine?globeScene->imageryEngine.get():nullptr;
              auto catalog = geo::buildGeoLayerCatalog(eng, catOpt);
              if (!eng && liveGlobe()) {
                const auto infos = liveGlobe()->imageryLayers();
                for (size_t i = 0; i < infos.size(); ++i) {
                  catalog["layers"].push_back({
                      {"index", i}, {"id", infos[i].id}, {"name", infos[i].id},
                      {"kind", "imagery"}, {"opacity", infos[i].alpha}, {"visible", infos[i].visible}});
                }
                catalog["imageryCount"] = static_cast<int>(infos.size());
              }
              for (const auto& [vid, vview] : runtimeVectors) {
                if (!vview.present) continue;
                catalog["layers"].push_back({
                    {"index", nullptr}, {"id", vid}, {"name", vid},
                    {"kind", "vector"}, {"opacity", 1.0}, {"visible", vview.visible}});
              }
              if (auto* globe = liveGlobe()) {
                for (const auto& state : globe->tilesetStates(cesiumSlot)) {
                  if (!state.layer || state.phase == geocloud::CesiumTilesetPhase::Failed) continue;
                  const bool ready = state.phase == geocloud::CesiumTilesetPhase::Ready;
                  Json entry{
                      {"index",nullptr}, {"id",state.layer->id}, {"name",state.layer->id},
                      {"kind","tileset"}, {"datasetId",state.layer->datasetId},
                      {"state",ready ? "ready" : "loading"}, {"visible",ready && state.visible},
                      {"opacity",1.0}, {"heightOffsetM",state.heightM}};
                  if (state.hasBounds) {
                    entry["boundingSphere"] = {
                      {"center", Json::array({state.centerEcef[0], state.centerEcef[1], state.centerEcef[2]})},
                      {"radius", state.radiusM}
                    };
                  }
                  catalog["layers"].push_back(std::move(entry));
                }
              }
              session.sendControl(catalog);
            }else{
              Json reply{{"type","geo-layer-result"},{"ok",false}};
              const auto request=gj.find("requestId");
              if(request!=gj.end() && request->is_number_unsigned()) reply["requestId"]=*request;
              if(op=="addTileset" || op=="removeTileset" || op=="setHeightOffset" || op=="setTilesetVisible"){
                if (!handleTilesetLayer(op, gj, reply, session)) continue;
                if (reply["ok"] == true) demand.noteSceneChanged();
              }else if(op=="addVector" || op=="removeVector"){
                const auto id=gj.find("layerId");
                if(!globeScene || cesiumSlot < 0 || !globeScene->dynamicVectors[cesiumSlot] ||
                   id==gj.end() || !id->is_string()){
                  reply["error"]="unknown-layer";
                }else{
                  const std::string lid = id->get<std::string>();
                  while (!pending.empty()) { pending.front().get(); pending.pop_front(); }
                  if(op=="addVector"){
                    if(auto existing = runtimeVectors.find(lid); existing != runtimeVectors.end()){
                      existing->second.set(true, true);
                      reply["ok"]=true; reply["layerId"]=lid; reply["present"]=true; reply["visible"]=true;
                      demand.noteSceneChanged();
                    }else{
                      try{
                        const auto catalog = registeredCatalog(runtimeCatalogLink);
                        if(catalog.is_null() || !catalog.contains("vectors") || !catalog.at("vectors").contains(lid)){
                          reply["error"]="unknown-layer";
                        }else{
                          const std::string vpath = catalog.at("vectors").at(lid).at("path").get<std::string>();
                          auto ext = std::filesystem::path(vpath).extension().string();
                          for(char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                          if(ext==".json" || ext==".geojson"){
                            if(gj.contains("clampToGround") && !gj["clampToGround"].is_boolean()){
                              reply["error"]="invalid-clamp";
                            }else{
                              std::optional<geo::GeoCameraSnapshot> snap;
                              auto ctx=entityContext();
                              if(geoDc && geoDc->lastPresentedFrameId){
                                snap=geoDc->ring.lookup(geoDc->lastPresentedFrameId);
                                if(snap) ctx.camera=&*snap;
                              }
                              auto imported=entities.importFile(vpath, lid, gj.value("clampToGround", false), ctx);
                              reply["ok"]=imported.value("ok", false);
                              reply["layerId"]=lid;
                              reply["phase"]=imported.value("phase", "failed");
                              reply["accepted"]=imported.value("accepted", false);
                              reply["presented"]=false;
                              if(imported.contains("error")) reply["error"]=imported["error"];
                              for(const char* key : {"diagnostics","entities","partial","warnings","truncated"})
                                if(imported.contains(key)) reply[key]=imported[key];
                              if(auto node=entities.collectionNode(lid)){
                                runtimeVectors.emplace(lid, VectorLayerView{node, true, true});
                                reply["present"]=true; reply["visible"]=true;
                                demand.noteSceneChanged();
                              }
                            }
                          }else{
                          auto sw = buildVectorOverlaySwitch(vpath, globeScene->origin);
                          if(!sw){
                            reply["error"]="vector-load-failed";
                          }else{
                            if(backend->scene().viewer && backend->scene().viewer->compileManager){
                              auto compiled = backend->scene().viewer->compileManager->compile(sw);
                              if(!compiled) throw std::runtime_error("VSG vector compile: " + compiled.message);
                              vsg::updateViewer(*backend->scene().viewer, compiled);
                            }
                            globeScene->dynamicVectors[cesiumSlot]->addChild(sw);
                            runtimeVectors.emplace(lid, VectorLayerView{sw, true, true});
                            demand.noteSceneChanged();
                            reply["ok"]=true; reply["layerId"]=lid; reply["present"]=true; reply["visible"]=true;
                          }
                          }
                        }
                      }catch(const std::exception& ex){
                        reply["error"]=ex.what();
                      }
                    }
                  }else{
                    auto it = runtimeVectors.find(lid);
                    if(it == runtimeVectors.end()){
                      reply["error"]="unknown-layer";
                    }else{
                      entities.dropCollection(lid);
                      auto& children = globeScene->dynamicVectors[cesiumSlot]->children;
                      children.erase(std::remove(children.begin(), children.end(), it->second.node), children.end());
                      runtimeVectors.erase(it);
                      demand.noteSceneChanged();
                      reply["ok"]=true; reply["layerId"]=lid;
                    }
                  }
                }
              }else if(op=="add" || op=="remove" || op=="setVisible"){
                const auto id=gj.find("layerId");
                const auto visible=gj.find("visible");
                const std::string lid = (id != gj.end() && id->is_string()) ? id->get<std::string>() : "";
                VectorLayerView* targetView = nullptr;
                if(vector && lid == globeScene->vectorLayerId) targetView = vector;
                else if(auto it = runtimeVectors.find(lid); it != runtimeVectors.end()) targetView = &it->second;
                if(!targetView){
                  reply["error"]="unknown-layer";
                }else if(op=="setVisible" && (visible==gj.end() || !visible->is_boolean())){
                  reply["error"]="invalid-visibility";
                }else if(op=="setVisible" && !targetView->present){
                  reply["error"]="layer-removed";
                }else{
                  const bool nextPresent=op!="remove";
                  const bool nextVisible=op=="setVisible" ? visible->get<bool>() : nextPresent;
                  if(targetView->present!=nextPresent || targetView->visible!=nextVisible){
                    targetView->set(nextPresent,nextVisible);
                    demand.noteSceneChanged();
                  }
                  reply["ok"]=true;
                  reply["layerId"]=lid;
                  reply["present"]=targetView->present;
                  reply["visible"]=targetView->visible;
                }
              }else if(op=="addImagery" || op=="removeImagery" || op=="setImageryVisible"){
                auto* globe = liveGlobe();
                const auto id=gj.find("layerId");
                if(!globe || id==gj.end() || !id->is_string()){
                  reply["error"]=globe ? "unknown-layer" : "no-globe-imagery";
                }else{
                  const std::string lid = id->get<std::string>();
                  std::string err;
                  if(op=="addImagery"){
                    std::string url; std::int64_t assetId = 0; std::string credit;
                    const float alpha = gj.value("alpha", 1.0f);
                    const auto catalog = registeredCatalog(runtimeCatalogLink);
                    if(!catalog.is_null() && catalog.contains("imagery") && catalog.at("imagery").contains(lid)){
                      const auto& entry = catalog.at("imagery").at(lid);
                      url = entry.value("url", std::string());
                      assetId = entry.value("assetId", std::int64_t{0});
                      credit = entry.value("credit", gj.value("credit", std::string()));
                    }else if(gj.contains("assetId") && gj["assetId"].is_number_integer()){
                      assetId = gj["assetId"].get<std::int64_t>();
                      credit = gj.value("credit", std::string());
                    }else{
                      err = "unknown-layer";
                    }
                    if(err.empty()) err = globe->addImageryLayer(lid, url, assetId, credit, alpha);
                  }else if(op=="removeImagery"){
                    err = globe->removeImageryLayer(lid);
                  }else{
                    const auto vis = gj.find("visible");
                    err = vis != gj.end() && vis->is_boolean()
                        ? globe->setImageryVisible(lid, vis->get<bool>())
                        : "invalid-visibility";
                  }
                  reply["ok"] = err.empty();
                  if(!err.empty()) reply["error"] = std::move(err);
                  else{
                    reply["layerId"] = lid;
                    demand.noteSceneChanged();
                  }
                }
              }else if(op=="setTerrain"){
                auto* globe = liveGlobe();
                if(!globe){
                  reply["error"]="terrain-unavailable";
                }else{
                  std::string url; std::int64_t assetId = 0; std::string err;
                  if(gj.contains("layerId") && gj["layerId"].is_string()){
                    const std::string lid = gj["layerId"].get<std::string>();
                    const auto catalog = registeredCatalog(runtimeCatalogLink);
                    if(!catalog.is_null() && catalog.contains("terrain") && catalog.at("terrain").contains(lid)){
                      const auto& entry = catalog.at("terrain").at(lid);
                      url = entry.value("url", std::string());
                      assetId = entry.value("assetId", std::int64_t{0});
                    }else{
                      err = "unknown-layer";
                    }
                  }else if(gj.contains("assetId") && gj["assetId"].is_number_integer()){
                    assetId = gj["assetId"].get<std::int64_t>();
                  }else if(!gj.contains("assetId") && !gj.contains("layerId")){
                    assetId = 0;
                  }else{
                    err = "invalid-terrain-source";
                  }
                  if(err.empty()) err = globe->setTerrainSource(url, assetId);
                  reply["ok"] = err.empty();
                  if(!err.empty()) reply["error"] = std::move(err);
                  else demand.noteSceneChanged();
                }
              }else if((op=="setOpacity" || op=="move") && globeScene&&globeScene->imageryEngine){
                std::string err;
                if(geo::applyGeoLayerJson(gj,*globeScene->imageryEngine,err)){
                  if(rebakeGlobeImageryTexture(*globeScene)){
                    try{backend->scene().compileDynamic();}catch(...){}
                    demand.noteSceneChanged();
                    reply["ok"]=true;
                    reply["layers"]=static_cast<int>(globeScene->imageryEngine->providerCount());
                  }else{
                    reply["error"]="rebake-failed";
                  }
                }else reply["error"]=err;
              }else if((op=="setOpacity" || op=="move") && liveGlobe()){
                auto* globe = liveGlobe();
                std::string err;
                if(op=="setOpacity"){
                  err = gj.contains("index") && gj["index"].is_number_integer() &&
                        gj.contains("opacity") && gj["opacity"].is_number()
                      ? globe->setImageryAlpha(gj["index"].get<int>(), gj["opacity"].get<float>())
                      : "invalid-opacity";
                }else{
                  err = gj.contains("from") && gj["from"].is_number_integer() &&
                        gj.contains("to") && gj["to"].is_number_integer()
                      ? globe->moveImageryLayer(gj["from"].get<int>(), gj["to"].get<int>())
                      : "invalid-move";
                }
                reply["ok"] = err.empty();
                if(!err.empty()) reply["error"] = std::move(err);
                else{
                  reply["layers"] = static_cast<int>(globe->imageryLayers().size());
                  demand.noteSceneChanged();
                }
              }else if(op=="setEnvironment"){
                auto& s = envSettings;
                auto finiteOr = [&](const char* key, float& target) -> bool {
                  if (!gj.contains(key)) return true;
                  if (!gj[key].is_number()) return false;
                  const float v = gj[key].get<float>();
                  if (!std::isfinite(v)) return false;
                  target = v;
                  return true;
                };
                auto finiteDoubleOr = [&](const char* key, double& target) -> bool {
                  if (!gj.contains(key)) return true;
                  if (!gj[key].is_number()) return false;
                  const double v = gj[key].get<double>();
                  if (!std::isfinite(v)) return false;
                  target = v;
                  return true;
                };
                if (!finiteOr("fogDensity", s.fogDensity) ||
                    !finiteOr("heightFogDensity", s.heightFogDensity) ||
                    !finiteOr("heightFogFalloff", s.heightFogFalloff) ||
                    !finiteOr("heightFogBaseHeight", s.heightFogBaseHeight) ||
                    !finiteOr("heightFogMaxOpacity", s.heightFogMaxOpacity) ||
                    !finiteOr("atmosphereLightIntensity", s.atmosphereLightIntensity) ||
                    !finiteOr("hueShift", s.hueShift) ||
                    !finiteOr("saturationShift", s.saturationShift) ||
                    !finiteOr("brightnessShift", s.brightnessShift) ||
                    !finiteOr("bloomIntensity", s.bloomIntensity) ||
                    !finiteOr("lightShaftsIntensity", s.lightShaftsIntensity) ||
                    !finiteOr("lensFlareIntensity", s.lensFlareIntensity) ||
                    !finiteOr("exposureBias", s.exposureBias) ||
                    !finiteOr("minExposure", s.minExposure) ||
                    !finiteOr("maxExposure", s.maxExposure) ||
                    !finiteOr("cloudCoverage", s.cloudCoverage) ||
                    !finiteOr("cloudDensity", s.cloudDensity) ||
                    !finiteOr("cloudAltitude", s.cloudAltitude) ||
                    !finiteOr("cloudThickness", s.cloudThickness) ||
                    !finiteOr("cloudWindSpeed", s.cloudWindSpeed) ||
                    !finiteOr("cloudShadowStrength", s.cloudShadowStrength) ||
                    !finiteOr("clockMultiplier", s.clockMultiplier) ||
                    !finiteDoubleOr("clockTimeSec", s.unixTimeSec)) {
                  reply["error"] = "invalid-environment-number";
                } else {
                  if (gj.contains("globeShow") && gj["globeShow"].is_boolean()) {
                    if (auto* surface = liveGlobe())
                      surface->setSurfaceShown(cesiumSlot, gj["globeShow"].get<bool>());
                  }
                  if (gj.contains("skyBoxShow") && gj["skyBoxShow"].is_boolean()) s.skyBoxShow = gj["skyBoxShow"].get<bool>();
                  if (gj.contains("skyAtmosphereShow") && gj["skyAtmosphereShow"].is_boolean()) s.skyAtmosphereShow = gj["skyAtmosphereShow"].get<bool>();
                  if (gj.contains("groundAtmosphereShow") && gj["groundAtmosphereShow"].is_boolean()) s.groundAtmosphereShow = gj["groundAtmosphereShow"].get<bool>();
                  if (gj.contains("enableLighting") && gj["enableLighting"].is_boolean()) s.enableLighting = gj["enableLighting"].get<bool>();
                  if (gj.contains("shadowsEnabled") && gj["shadowsEnabled"].is_boolean()) s.shadowsEnabled = gj["shadowsEnabled"].get<bool>();
                  if (gj.contains("fogEnabled") && gj["fogEnabled"].is_boolean()) s.fogEnabled = gj["fogEnabled"].get<bool>();
                  if (gj.contains("sunDiscShow") && gj["sunDiscShow"].is_boolean()) s.sunDiscShow = gj["sunDiscShow"].get<bool>();
                  if (gj.contains("moonShow") && gj["moonShow"].is_boolean()) s.moonShow = gj["moonShow"].get<bool>();
                  if (gj.contains("bloomEnabled") && gj["bloomEnabled"].is_boolean()) s.bloomEnabled = gj["bloomEnabled"].get<bool>();
                  if (gj.contains("lightShaftsEnabled") && gj["lightShaftsEnabled"].is_boolean()) s.lightShaftsEnabled = gj["lightShaftsEnabled"].get<bool>();
                  if (gj.contains("lensFlareEnabled") && gj["lensFlareEnabled"].is_boolean()) s.lensFlareEnabled = gj["lensFlareEnabled"].get<bool>();
                  if (gj.contains("autoExposureEnabled") && gj["autoExposureEnabled"].is_boolean()) s.autoExposureEnabled = gj["autoExposureEnabled"].get<bool>();
                  if (gj.contains("cloudsShow") && gj["cloudsShow"].is_boolean()) s.cloudsShow = gj["cloudsShow"].get<bool>();
                  if (gj.contains("clockShouldAnimate") && gj["clockShouldAnimate"].is_boolean()) s.clockShouldAnimate = gj["clockShouldAnimate"].get<bool>();
                  s.fogDensity = std::clamp(s.fogDensity, 0.0f, 1.0f);
                  s.heightFogDensity = std::clamp(s.heightFogDensity, 0.0f, 0.05f);
                  s.heightFogFalloff = std::clamp(s.heightFogFalloff, 1e-5f, 0.1f);
                  s.heightFogBaseHeight = std::clamp(s.heightFogBaseHeight, -1000.0f, 20000.0f);
                  s.heightFogMaxOpacity = std::clamp(s.heightFogMaxOpacity, 0.0f, 0.95f);
                  s.atmosphereLightIntensity = std::clamp(s.atmosphereLightIntensity, 0.0f, 500.0f);
                  s.hueShift = std::clamp(s.hueShift, -1.0f, 1.0f);
                  s.saturationShift = std::clamp(s.saturationShift, -1.0f, 1.0f);
                  s.brightnessShift = std::clamp(s.brightnessShift, -1.0f, 1.0f);
                  s.bloomIntensity = std::clamp(s.bloomIntensity, 0.0f, 3.0f);
                  s.lightShaftsIntensity = std::clamp(s.lightShaftsIntensity, 0.0f, 3.0f);
                  s.lensFlareIntensity = std::clamp(s.lensFlareIntensity, 0.0f, 3.0f);
                  s.exposureBias = std::clamp(s.exposureBias, -4.0f, 4.0f);
                  s.minExposure = std::clamp(s.minExposure, 0.2f, 2.0f);
                  s.maxExposure = std::clamp(s.maxExposure, std::max(0.5f, s.minExposure), 4.0f);
                  s.cloudCoverage = std::clamp(s.cloudCoverage, 0.0f, 1.0f);
                  s.cloudDensity = std::clamp(s.cloudDensity, 0.0f, 2.0f);
                  s.cloudAltitude = std::clamp(s.cloudAltitude, 500.0f, 15000.0f);
                  s.cloudThickness = std::clamp(s.cloudThickness, 500.0f, 12000.0f);
                  s.cloudWindSpeed = std::clamp(s.cloudWindSpeed, 0.0f, 150.0f);
                  s.cloudShadowStrength = std::clamp(s.cloudShadowStrength, 0.0f, 1.0f);
                  s.clockMultiplier = std::clamp(s.clockMultiplier, -864000.0f, 864000.0f);
                  backend->scene().setAtmosphereSettings(s);
                  reply["ok"] = true;
                  demand.noteSceneChanged();
                }
              }else reply["error"]=(op=="setOpacity" || op=="move") ? "no-globe-imagery" : "unknown-operation";
              if((op=="addVector" || op=="removeVector") && reply.value("ok", false)==false && !reply.contains("error")){
                std::string why="import-failed";
                if(reply.contains("diagnostics") && reply["diagnostics"].is_array() && !reply["diagnostics"].empty()){
                  const auto& diag=reply["diagnostics"].front();
                  if(diag.contains("message") && diag["message"].is_string() && !diag["message"].get<std::string>().empty())
                    why=diag["message"].get<std::string>();
                  else if(diag.contains("code") && diag["code"].is_string())
                    why=diag["code"].get<std::string>();
                }
                reply["error"]=std::move(why);
              }
              // 矢量导入回执带整页要素，默认 4KB 会把成功结果丢掉，浏览器只能等到超时。
              if(!session.sendControl(reply, 262144)){
                std::cerr << "[LAYER REPLY DROPPED] op=" << op << " bytes=" << reply.dump().size() << "\n";
              }
            }
          }else if(gj.value("type","")=="geo-entity"){
            std::string modelErr;
            if(!attachModelPaths(gj, runtimeCatalogLink, modelErr)){
              Json reply={{"type","geo-entity-result"},{"ok",false},{"phase","failed"},{"accepted",false},{"presented",false},{"error",modelErr}};
              if(gj.contains("requestId")) reply["requestId"]=gj["requestId"];
              session.sendControl(reply);
            }else{
            std::optional<geo::GeoCameraSnapshot> snap;
            auto ctx=entityContext();
            if(geoDc && geoDc->lastPresentedFrameId){
              snap=geoDc->ring.lookup(geoDc->lastPresentedFrameId);
              if(snap) ctx.camera=&*snap;
            }
            session.sendControl(entities.apply(gj, ctx));
            }
          }else if(geoDc){
            geoDc->enqueue(std::move(gj));
          }
        }
        if(geoDc){
          const size_t geoN=geoDc->drainCameraCommands();
          const bool cameraMoved=geoDc->globeControls && geoDc->globe.tick();
          for(auto& reply:geoDc->takeCameraReplies()) session.sendControl(reply);
          for(auto& reply:geoDc->takeFlightReplies()) session.sendControl(reply);
          if(geoDc->globeControls || geoN) geoDc->syncScene(backend->scene());
          if(geoN || cameraMoved){
            ++appliedCamera;
            demand.noteCameraMotion(true);
          }
          geoDc->annotatePick=[&](Json& result, const geo::GeoCameraSnapshot& cam, double nx, double ny){
            entities.annotatePick(result, cam, nx, ny);
          };
          for(auto& reply:geoDc->drainPickRequests()){
            session.sendControl(reply);
          }
        }
      }
      finishTilesetAdd(session);
      if (envSettings.clockShouldAnimate && std::abs(envSettings.clockMultiplier) > 0.0f) {
        const double dtSec = std::chrono::duration<double>(now - lastClockTick).count();
        if (dtSec > 0.0 && dtSec < 5.0) {
          envSettings.unixTimeSec += dtSec * double(envSettings.clockMultiplier);
          backend->scene().setAtmosphereSettings(envSettings);
          demand.noteSceneChanged();
        }
      }
      lastClockTick = now;
      std::string imageryCredit;
      if(globeScene&&globeScene->cesium&&geoDc&&cesiumSlot>=0){
        const auto pose=geocloud::cesiumPoseFromSnapshot(geoDc->cameraFrame(0, frameWidth, frameHeight));
        globeScene->cesium->setView(cesiumSlot, pose);
        if(globeScene->cesium->revision(cesiumSlot)!=cesiumRevision){
          demand.mark(service98::DirtyVisibleSet|service98::DirtyTileReady);
        }
        imageryCredit=globeScene->cesium->creditMessage();
      }
      if(!imageryCredit.empty() && imageryCredit!=sentImageryCredit
          && session.sendControl(Json::parse(imageryCredit), 32 * 1024)){
        sentImageryCredit=std::move(imageryCredit);
      }
      if(std::getenv("GEOCLOUD_AUTO_ORBIT")) demand.mark(service98::DirtyInteraction);
      // AUTO_TRAVEL 在 render() 内移动注视目标；像 AUTO_ORBIT 一样保持 Hybrid 唤醒，
      // 避免 live 刷新/漫游被空闲编码复用饿死。
      if(const char* tv=std::getenv("GEOCLOUD_AUTO_TRAVEL"); tv&&*tv){
        std::string s(tv); for(auto& ch:s) ch=static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if(s=="1"||s=="true"||s=="yes"||s=="on") demand.mark(service98::DirtyInteraction);
      }
      if(sceneKey) demand.noteSceneChanged();
      bool keyframeNeeded=session.takeKeyframe();
      if(keyframeNeeded) demand.noteKeyframeRequest();
      // 阶段 B-1：仅单 in-flight 槽位所有权时可复用 NV12。
      const bool canReuseNv12=demand.hasReusableFrame() && maxInFlight==1 && SLOTS==1 && pending.empty();
      // 本 tick 场景变化则强制新渲染路径。
      const bool doRender=demand.shouldRender(now, canReuseNv12 && !sceneKey);
      if(!doRender){
        if(i==0 || i-lastSkipLog>=static_cast<uint64_t>(frameRate)){
          std::cout<<"[RENDER SKIPPED] mode="<<demand.modeName()<<" frame="<<i<<" reusedNv12=1 skips="<<demand.skipCount()<<std::endl;
          std::cout<<"[FRAME REUSED] mode="<<demand.modeName()<<" frame="<<i<<" reuseCount="<<demand.reuseCount()<<std::endl;
          lastSkipLog=i;
          recordPerf98("render_skipped", {{"frame",i},{"mode",demand.modeName()},{"skipCount",demand.skipCount()},{"reuseCount",demand.reuseCount()}});
        }
      }else if(doRender && demand.wakeupCount()>seenWakeups){
        seenWakeups=demand.wakeupCount();
        std::cout<<"[RENDER WAKEUP] mode="<<demand.modeName()<<" frame="<<i<<" wakeups="<<demand.wakeupCount()<<std::endl;
        recordPerf98("render_wakeup", {{"frame",i},{"mode",demand.modeName()},{"wakeupCount",demand.wakeupCount()}});
      }
      const bool doEncode=demand.shouldEncode(now, doRender, keyframeNeeded);
      if(keyframeNeeded)
      std::cout<<"[ENCODE KEYFRAME] mode="<<demand.modeName()<<" frame="<<i<<" render="<<int(doRender)<<" encode="<<int(doEncode)<<std::endl;
      if(!doEncode){
        if(i==0 || i-lastEncodeSkipLog>=static_cast<uint64_t>(frameRate)){
          std::cout<<"[ENCODE SKIPPED] mode="<<demand.modeName()<<" frame="<<i<<" encodeSkips="<<demand.encodeSkipCount()<<std::endl;
          lastEncodeSkipLog=i;
          recordPerf98("encode_skipped", {{"frame",i},{"mode",demand.modeName()},{"encodeSkipCount",demand.encodeSkipCount()}});
        }
        continue;
      }
      if(encodingNow.load())++producerDuringEncode;
      auto t0=Clock::now();
      const uint64_t frameIndex = frameBase + i;
      bool previewQueued=false;
      Clock::time_point ts=t0;
      if(doRender){
        // 共享融合根：录制期间持队列互斥。瓦片上传在编译线程，不挡住这一帧。
        std::unique_lock<std::mutex> globeHold;
        const bool shareGlobe=globeScene&&backend->sharedQueueMutex();
        if(shareGlobe) globeHold=std::unique_lock<std::mutex>(*backend->sharedQueueMutex());
        // 阶段 D-1：录本帧前用实时 VSG 相机驱动 tile 选择/加载。
        if(globeScene&&globeScene->cesium&&cesiumSlot>=0){
          const auto syncStart=Clock::now();
          try{
            globeScene->cesium->setSharedQueueMutex(backend->sharedQueueMutex());
            const auto update=globeScene->cesium->syncSlot(cesiumSlot,*backend->scene().viewer);
            if(update.revision!=cesiumRevision){
              if(geoDc) geoDc->tilesetAabbs=globeScene->cesium->pickBounds(cesiumSlot);
              cesiumRevision=update.revision;
            }
            if(update.compiledNodes){
              recordPerf98("cesium_tile_compile",{{"slot",cesiumSlot},{"nodes",update.compiledNodes},
                {"syncMs",ms(syncStart,Clock::now())}});
            }
          }catch(const std::exception& ex){
            std::cout<<"[CESIUM] tile update "<<ex.what()<<std::endl;
          }
        }
        if(tiles&&liveTiles.enabled()){
          auto& sc = backend->scene();
          sc.updateCamera();
          const auto& eye=sc.look->eye;
          const auto& center=sc.look->center;
          auto fwd=tileset::normalize(tileset::Vec3d{center.x-eye.x,center.y-eye.y,center.z-eye.z});
          if(liveTiles.shouldRefresh(now,true,eye.x,eye.y,eye.z,fwd.x,fwd.y,fwd.z)){
            tiles->view.eye={eye.x,eye.y,eye.z};
            tiles->view.forward=fwd;
            tiles->view.widthPx=frameWidth; tiles->view.heightPx=frameHeight;
            const auto tRefresh=Clock::now();
            const size_t demandN=tiles->refresh();
            sc.compileDynamic();
            demand.mark(service98::DirtyVisibleSet|service98::DirtyTileReady);
            const double refreshMs=ms(tRefresh,Clock::now());
            if(tiles->tookVerboseLog()){
              std::cout<<"[LIVE TILE REFRESH] session="<<tiles->sessionId
              <<" count="<<liveTiles.refreshCount()
              <<" demand="<<demandN
              <<" children="<<tiles->root->children.size()
              <<" mounted="<<tiles->mounted.size()
              <<" eye=("<<eye.x<<","<<eye.y<<","<<eye.z<<")"
              <<" ms="<<refreshMs<<std::endl;
            }
            recordPerf98("live_tile_refresh",{{"session",tiles->sessionId},{"count",liveTiles.refreshCount()},
              {"demand",demandN},{"children",tiles->root->children.size()},
              {"mounted",tiles->mounted.size()},{"ms",refreshMs},
              {"eye",{eye.x,eye.y,eye.z}}});
          }
        }
        previewQueued = backend->renderAndQueue(frameIndex, int(i & 0xffff), shareGlobe, desktopPreview.get());
        ts=Clock::now();
        if(shareGlobe) globeHold.unlock();
      }else{
        ts=Clock::now();
      }
      // A full refresh with a single-frame VBV can briefly lower quality.
      // Send IDRs at session start, after a scene change, or for decoder recovery.
      const bool forceIdr=firstEncoded||sceneKey||keyframeNeeded;
      firstEncoded=false;
      auto enqueued=Clock::now();++submitted;
      const auto frameCamera=geoDc ? geoDc->cameraFrame(frameIndex, frameWidth, frameHeight) : geo::GeoCameraSnapshot{};
      auto consume=[&,i,frameIndex,t0,ts,enqueued,sceneKey,doRender,forceIdr,frameCamera,previewQueued]{
        auto dequeue=Clock::now();
        std::unique_ptr<EncoderThreadGuard> context;
        if(threaded) context = backend->bindEncoderThread();
        auto readyStart=Clock::now();
        if(doRender){
          backend->waitFrameReady(frameIndex, doRender, previewQueued, desktopPreview.get());
          renderedFrames.fetch_add(1,std::memory_order_relaxed);
        }
        auto ready=Clock::now();
        encodingNow.store(true);
        auto t1=Clock::now();
        rtc::binary packet = backend->encodeFrame(frameIndex, frameIndex, doRender, forceIdr);
        auto t2=Clock::now();
        encodingNow.store(false);
        ++completed;
        if(hevc&&i==0){require(hevcIdrHeaders942(packet),"HEVC first access unit lacks VPS/SPS/PPS + IDR");auto actual=readHevcSps942(reinterpret_cast<const unsigned char*>(packet.data()),packet.size());validateHevcSps942(actual,frameWidth,frameHeight,frameRate);require(describeHevc942(actual)==describeHevc942(hevcSps),"HEVC in-band SPS differs from negotiated SPS");std::cout<<"[HEVC FIRST AU] VPS/SPS/PPS + IDR verified"<<std::endl;}

        while(!sending.empty()&&sending.front().wait_for(std::chrono::seconds(0))==std::future_status::ready){sending.front().get();sending.pop_front();}
        while(sending.size()>=2){sending.front().get();sending.pop_front();}
        ServiceSample sample{0,ms(t0,t2),ms(t1,t2),ms(enqueued,dequeue),ms(readyStart,ready),ms(t0,ts),uint64_t(packet.size())};
        Json gpuTiming=perf::unavailableGpuTiming("Stage A exporter only; Vulkan timestamp queries not wired yet");
        const bool isPipe = backend->isPipeline();
        if(!gpuTimingEnabled){
          gpuTiming=perf::unavailableGpuTiming("GEOCLOUD_GPU_TIMING=0");
        }else if(doRender&&isPipe){
          const double g=backend->queryPipelineGpuMs(frameIndex);
          if(g>=0){
            lastGpuMs=g; hasLastGpuMs=true;
            gpuTiming=perf::availableGpuTiming(g,"pipelineQueries",false);
          }else if(hasLastGpuMs){
            gpuTiming=perf::availableGpuTiming(lastGpuMs,"pipelineQueries",true);
          }else{
            gpuTiming=perf::unavailableGpuTiming("not-ready");
          }
        }else if(doRender&&!isPipe&&backend->scene().timestamps){
          lastGpuMs=backend->scene().renderGpuMs; hasLastGpuMs=true;
          gpuTiming=perf::availableGpuTiming(lastGpuMs,"vsgQueryPool",false);
        }else if(hasLastGpuMs){
          gpuTiming=perf::availableGpuTiming(lastGpuMs, isPipe?"pipelineQueries":"vsgQueryPool", true);
        }else{
          gpuTiming=perf::unavailableGpuTiming("skipped-reuse");
        }
        if(geoDc){
          geoDc->presentFrame(frameCamera);
          // 通知浏览器 geo-pick 绑定用的 presented frame id。
          session.sendControl(geoDc->presentedFrameNotice());
        }
        sending.push_back(sender.push([&,i,t0,sample,packet=std::move(packet),gpuTiming]() mutable{
          // 传输丢失非 GPU 失败：已提交帧仍释放槽位。
          if(session.transportLost()||serviceStopRequested())return;
          try{
            session.send(std::move(packet),t0);auto now=Clock::now();sample.time=std::chrono::duration<double>(now-linkOrigin).count();window.push(sample);
            auto r=window.stats();
            if(r.samples>0&&std::isfinite(r.mean)&&r.mean>=0.0){
              latestBackendLatencyMs.store(r.mean,std::memory_order_relaxed);
            }
            Json j={{"type","service-stats"},{"seconds",sample.time},{"sent",session.sentCount()},{"pli",session.pliCount()},{"cameraCommands",session.cameraCount()},{"fps",r.fps},{"mbps",r.mbps},{"samples",r.samples},{"meanMs",r.mean},{"p95Ms",r.p95},{"p99Ms",r.p99},{"encodeMs",r.encode},{"queueMs",r.queue},{"cudaWaitMs",r.cudaWait},{"renderSubmitMs",r.renderSubmit},{"width",frameWidth},{"height",frameHeight},{"targetFps",frameRate},{"experimentalLevel",session.experimentalLevel()},{"codec",hevc?"h265":"h264"},{"quality",quality.id},{"qualityRevision",revision},{"targetKbps",quality.kbps}};
            if(geoDc){
              j["presentedFrameId"]=geoDc->lastPresentedFrameId;
              j["geoCameraCommands"]=geoDc->geoCameraCommands;
              j["geoPickOk"]=geoDc->geoPickOk;
              j["geoPickFail"]=geoDc->geoPickFail;
            }
            j["gpuTiming"]=gpuTiming;
            j["renderMode"]=demand.modeName();
            j["renderCount"]=demand.renderCount();
            j["renderSkipCount"]=demand.skipCount();
            j["frameReuseCount"]=demand.reuseCount();
            j["renderWakeupCount"]=demand.wakeupCount();
            j["encodeCount"]=demand.encodeCount();
            j["encodeSkipCount"]=demand.encodeSkipCount();
            j["demandVersion"]=demand.version();
            j["liveTiles"]=liveTiles.enabled()&&tiles!=nullptr;
            j["liveTileRefreshCount"]=liveTiles.refreshCount();
            if(tiles&&tiles->cache){
              const auto cs=tiles->cache->stats();
              j["tileSoftLimit"]=cs.softLimit;
              j["tileSharedEntries"]=cs.sharedEntries;
              j["tileCacheHits"]=cs.hits;
              j["tileCacheMisses"]=cs.misses;
              j["tileEvictions"]=cs.evictions;
              j["tileLruHolds"]=cs.holds;
              j["tileResidents"]=cs.residents;
            }
            recordPerf98("service_stats", j);
            if(now>=nextStats){gpuBad.store(r.samples>=size_t(frameRate)&&(r.fps<frameRate*.97||r.p95>1000.0/frameRate*.95||r.queue>2.0));std::cout<<"[SERVICE STATS] "<<j.dump()<<std::endl;session.serviceStats(j);nextStats=now+std::chrono::seconds(1);}
          }catch(const std::exception& e){session.transportFailure(e.what());}
        }));
      };
      if(threaded){pending.push_back(worker.push([&,consume]{if(workerFailed.load())throw std::runtime_error("Previous frame failed");try{consume();}catch(...){workerFailed.store(true);throw;}}));peakInFlight=std::max(peakInFlight,pending.size());}
      else{peakInFlight=std::max<size_t>(peakInFlight,1);consume();}
    }
    if(change)std::cout<<"[QUALITY REBUILDING] "<<Json{{"from",quality.id},{"to",change->quality.id},{"width",change->quality.w},{"height",change->quality.h},{"fps",change->quality.fps},{"kbps",change->quality.kbps},{"reason",change->reason}}.dump()<<std::endl;
    else std::cout<<"[LINK DRAINING] "<<session.stopReason()<<std::endl;
    while(!pending.empty()){pending.front().get();pending.pop_front();}while(!sending.empty()){sending.front().get();sending.pop_front();}
    require(completed==submitted,"Incomplete GPU drain");backend->drain();
    frameBase+=completed;hasFrames=hasFrames||completed>0;
    link.submitted+=submitted;link.completed+=completed;link.cameraUpdates+=appliedCamera;link.producerDuringEncode+=producerDuringEncode;link.copyFrames+=backend->copyCount()-initialCopies;link.perFrameIdle+=backend->isPipeline()?0:submitted;link.peak=std::max(link.peak,peakInFlight);
    if(change&&!session.stopping()){std::cout<<"[QUALITY DRAINED] submitted="<<submitted<<" encoded="<<completed<<" sentTotal="<<session.sentCount()<<std::endl;return change;}
    jobs.cancel();
    if(change)std::cout<<"[LINK DRAINING] "<<session.stopReason()<<std::endl;
    session.markDone();std::cout<<"[LINK DRAINED] submitted="<<link.submitted<<" encoded="<<link.completed<<" sent="<<session.sentCount()<<" cameraUpdates="<<link.cameraUpdates<<" peakInFlight="<<link.peak<<" producerDuringEncode="<<link.producerDuringEncode<<" imageCopies="<<link.copyFrames<<" normalPerFrameDeviceIdle="<<link.perFrameIdle<<" renderMode="<<demand.modeName()<<" renders="<<demand.renderCount()<<" skips="<<demand.skipCount()<<" reuse="<<demand.reuseCount()<<" wakeups="<<demand.wakeupCount()<<" encodes="<<demand.encodeCount()<<" encodeSkips="<<demand.encodeSkipCount()<<std::endl;return {};
  }
  void finishService(){
    if(backend) backend->finishEos(hasFrames);
  }
};
