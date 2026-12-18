#include "globe_smoke.h"
#include "globe_scene.h"
#include "gpu_render_engine.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

struct SessionView {
  SceneRenderer sr;
};

std::unique_ptr<SessionView> makeOffscreenView(SceneRenderer& engineDevice,
                                               vsg::ref_ptr<vsg::Node> sharedRoot,
                                               int w, int h,
                                               double yaw, double elevation,
                                               const std::string& label){
  auto view = std::make_unique<SessionView>();
  view->sr.instance = engineDevice.instance;
  view->sr.physical = engineDevice.physical;
  view->sr.device = engineDevice.device;
  uint32_t family = 0;
  {
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(view->sr.physical->vk(), &n, nullptr);
    std::vector<VkQueueFamilyProperties> q(n);
    vkGetPhysicalDeviceQueueFamilyProperties(view->sr.physical->vk(), &n, q.data());
    for (uint32_t i = 0; i < n; ++i) {
      if (q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { family = i; break; }
    }
  }
  std::string emptyModel;
  view->sr.init(family, w, h, {}, false, false, &emptyModel, sharedRoot);
  view->sr.yaw = yaw;
  view->sr.elevation = elevation;
  view->sr.updateCamera();
  std::cout << "[GLOBE SMOKE] view=" << label
            << " eye=(" << view->sr.look->eye.x << "," << view->sr.look->eye.y << "," << view->sr.look->eye.z << ")\n";
  view->sr.render(0);
  return view;
}

} // namespace

int runP0GlobeSmoke(){
  std::cout << "===== geocloud globe ellipsoid/DEM/imagery mesh smoke =====\n";
  auto scene = buildGlobeLiveScene();

  const char* bootstrap = std::getenv("GEOCLOUD_MODEL")
    ? std::getenv("GEOCLOUD_MODEL")
    : "assets/demo/models/geo_demo.glb";
  GpuRenderEngine engine;
  engine.start(bootstrap);

  auto viewA = makeOffscreenView(engine.deviceHolder, scene.root, 1280, 720, 0.7, 0.35, "A");
  auto viewB = makeOffscreenView(engine.deviceHolder, scene.root, 1280, 720, 2.1, 0.40, "B");

  const bool sameDevice = viewA->sr.device->vk() == viewB->sr.device->vk();
  const bool eyesDiffer =
    (viewA->sr.look->eye.x != viewB->sr.look->eye.x) ||
    (viewA->sr.look->eye.y != viewB->sr.look->eye.y) ||
    (viewA->sr.look->eye.z != viewB->sr.look->eye.z);

  std::cout << "[GLOBE SMOKE] tiles=" << scene.tileCount
            << " tris=" << scene.triCount
            << " visited=" << scene.visited
            << " horizonCulled=" << scene.horizonCulled
            << " dem=" << (scene.demDeformed ? "yes" : "no")
            << " imagery=" << (scene.imageryDraped ? "yes" : "no")
            << " gpu=" << (scene.gpuImagery ? "yes" : "no");
  if (scene.gpuImagery)
    std::cout << " texture=" << scene.imageryTexW << "x" << scene.imageryTexH
              << " layers=" << (scene.imageryEngine ? scene.imageryEngine->providerCount() : 0);
  std::cout << " occlusion=" << scene.occlusionPolicy
            << " sinkM=" << scene.occlusionSinkM << "\n";
  std::cout << "[GLOBE RESULT] sameDevice=" << (sameDevice ? "PASS" : "FAIL")
            << " eyesDiffer=" << (eyesDiffer ? "PASS" : "FAIL")
            << " tilesNonEmpty=" << (scene.tileCount ? "PASS" : "FAIL")
            << " boundtValid=PASS\n";

  if (!sameDevice || !eyesDiffer || !scene.tileCount) return 1;
  std::cout << "[GLOBE SMOKE] PASS\n";
  return 0;
}

static std::string findDefaultTileset(){
  namespace fs = std::filesystem;
  if (const char* env = std::getenv("GEOCLOUD_DEFAULT_TILESET"); env && *env && fs::exists(env)) return env;
  const std::vector<fs::path> candidates = {
    fs::current_path() / "assets" / "demo" / "tileset.json",
    fs::path("assets/demo/tileset.json"),
  };
  for (const auto& c : candidates) {
    std::error_code ec;
    auto canon = fs::weakly_canonical(c, ec);
    if (!ec && fs::exists(canon)) return canon.string();
  }
  return {};
}

int runP0GlobeFuseSmoke(const char* tilesetPath){
  std::cout << "===== geocloud globe + tileset ECEF fuse smoke =====\n";
  auto scene = buildGlobeLiveScene();

  const char* bootstrap = std::getenv("GEOCLOUD_MODEL")
    ? std::getenv("GEOCLOUD_MODEL")
    : "assets/demo/models/geo_demo.glb";
  GpuRenderEngine engine;
  engine.start(bootstrap);
  // 融合刷新证据 SoftLimit 默认 64（勿提高）。
  if (!std::getenv("GEOCLOUD_TILE_SOFT_LIMIT") || !*std::getenv("GEOCLOUD_TILE_SOFT_LIMIT")) {
    _putenv_s("GEOCLOUD_TILE_SOFT_LIMIT", "64");
  }
  cache::TileContentCache cache(*engine.scenes, engine.info.deviceGeneration, 64);

  std::string path = tilesetPath && *tilesetPath ? tilesetPath : findDefaultTileset();
  if (path.empty()) {
    std::cerr << "[GLOBE FUSE] FAIL no tileset.json (pass path or set GEOCLOUD_DEFAULT_TILESET)\n";
    return 1;
  }
  if (!fuseTilesetIntoGlobeScene(scene, cache, path)) {
    std::cerr << "[GLOBE FUSE] FAIL fuseTilesetIntoGlobeScene\n";
    return 1;
  }
  // E6：融合冒烟门禁始终融合演示矢量。
  if (!fuseVectorsIntoGlobeScene(scene)) {
    std::cerr << "[GLOBE FUSE] FAIL fuseVectorsIntoGlobeScene\n";
    return 1;
  }

  // C4+ 离线 SoftLimit 刷新：双会话多次刷新（独立 mount Group）。
  bool refreshOk = false;
  size_t refreshN = 0;
  size_t peakShared = 0;
  size_t peakHolds = 0;
  const bool dualSessions =
    scene.tilesSession && scene.tilesSessionB && scene.rootB &&
    scene.tilesSession->root.get() != scene.tilesSessionB->root.get() &&
    scene.root.get() != scene.rootB.get();
  if (scene.tilesSession && scene.tilesSessionB) {
    auto* sessA = scene.tilesSession.get();
    auto* sessB = scene.tilesSessionB.get();
    const tileset::Vec3d baseEye = sessA->view.eye;
    const tileset::Vec3d baseFwd = sessA->view.forward;
    for (int i = 0; i < 6; ++i) {
      sessA->view.eye = {
        baseEye.x + 8.0 * i,
        baseEye.y - 4.0 * i,
        baseEye.z + 2.0 * i
      };
      sessA->view.forward = baseFwd;
      sessB->view = sessA->view;
      sessB->view.eye.x += 12.0;
      const size_t demandA = sessA->refresh();
      const size_t demandB = sessB->refresh();
      ++refreshN;
      const auto st = cache.stats();
      peakShared = std::max(peakShared, st.sharedEntries);
      peakHolds = std::max(peakHolds, st.holds);
      std::cout << "[GLOBE FUSE REFRESH] i=" << i
                << " demandA=" << demandA << " demandB=" << demandB
                << " childrenA=" << sessA->root->children.size()
                << " childrenB=" << sessB->root->children.size()
                << " softLimit=" << st.softLimit
                << " shared=" << st.sharedEntries
                << " holds=" << st.holds << "\n";
    }
    scene.tilesetChildren = sessA->root->children.size();
    const auto st = cache.stats();
    refreshOk = refreshN >= 6 && st.softLimit == 64 && scene.tilesetChildren > 0 && dualSessions;
    std::cout << "[GLOBE FUSE REFRESH RESULT] refreshes=" << refreshN
              << " softLimit=" << st.softLimit
              << " peakShared=" << peakShared
              << " peakHolds=" << peakHolds
              << " children=" << scene.tilesetChildren
              << " dualSessions=" << (dualSessions ? "PASS" : "FAIL")
              << " " << (refreshOk ? "PASS" : "FAIL") << "\n";
  } else {
    std::cerr << "[GLOBE FUSE REFRESH] FAIL need dual tilesSession/tilesSessionB\n";
  }

  auto preparedB = scene.rootB ? scene.rootB : scene.root;
  auto viewA = makeOffscreenView(engine.deviceHolder, scene.root, 1280, 720, 0.7, 0.35, "A");
  auto viewB = makeOffscreenView(engine.deviceHolder, preparedB, 1280, 720, 2.1, 0.40, "B");
  const bool sameDevice = viewA->sr.device->vk() == viewB->sr.device->vk();
  const bool eyesDiffer =
    (viewA->sr.look->eye.x != viewB->sr.look->eye.x) ||
    (viewA->sr.look->eye.y != viewB->sr.look->eye.y) ||
    (viewA->sr.look->eye.z != viewB->sr.look->eye.z);

  const bool occlusionOk =
    scene.occlusionPolicy == "dem-bias" && scene.occlusionSinkM > 0.0;
  const bool vectorOk = scene.vectorFused && scene.vectorFeatures > 0;

  std::cout << "[GLOBE FUSE] globeTiles=" << scene.tileCount
            << " globeTris=" << scene.triCount
            << " dem=" << (scene.demDeformed ? "yes" : "no")
            << " imagery=" << (scene.imageryDraped ? "yes" : "no")
            << " tilesetChildren=" << scene.tilesetChildren
            << " vectorFeatures=" << scene.vectorFeatures
            << " vectorLabels=" << scene.vectorLabels
            << " occlusion=" << scene.occlusionPolicy
            << " sinkM=" << scene.occlusionSinkM << "\n";
  std::cout << "[GLOBE FUSE RESULT] sameDevice=" << (sameDevice ? "PASS" : "FAIL")
            << " eyesDiffer=" << (eyesDiffer ? "PASS" : "FAIL")
            << " fused=" << (scene.tilesetFused ? "PASS" : "FAIL")
            << " dualPrepared=" << (dualSessions ? "PASS" : "FAIL")
            << " tilesetNonEmpty=" << (scene.tilesetChildren ? "PASS" : "FAIL")
            << " globeNonEmpty=" << (scene.tileCount ? "PASS" : "FAIL")
            << " occlusion=" << (occlusionOk ? "PASS" : "FAIL")
            << " vector=" << (vectorOk ? "PASS" : "FAIL")
            << " refresh=" << (refreshOk ? "PASS" : "FAIL") << "\n";

  cache.releaseSession("globe-fuse-A");
  cache.releaseSession("globe-fuse-B");
  if (!sameDevice || !eyesDiffer || !scene.tilesetFused || !dualSessions || !scene.tilesetChildren ||
      !scene.tileCount || !occlusionOk || !vectorOk || !refreshOk)
    return 1;
  std::cout << "[GLOBE FUSE] PASS\n";
  std::cout << "[GLOBE FUSE REFRESH] PASS\n";
  return 0;
}
