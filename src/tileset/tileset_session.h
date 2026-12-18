#pragma once
#include "sse_selector.h"
#include "tileset_json.h"
#include "../cache/tile_content_cache.h"
#include "../demand/tile_demand_hub.h"
#include <chrono>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vsg/all.h>

namespace tileset {

// 共享 TileContentCache 上的每会话可见集。
struct TilesetSession {
  Tileset tileset;
  cache::TileContentCache* cache=nullptr;
  demand::TileDemandHub* demandHub=nullptr; // optional Phase D-2 merge
  std::string datasetId="tileset";
  std::string sessionId;
  ViewParams view;
  int maxLoadsPerRefresh=8;
  vsg::ref_ptr<vsg::Group> root=vsg::Group::create();
  std::unordered_set<std::string> ready;
  std::unordered_map<std::string, SharedSceneHandle> mounted;

  // 阶段 D-3 预测状态（眼点来自上次刷新）。
  bool hasPredictEye=false;
  Vec3d lastPredictEye{};

  // 运维：限速 tile 日志（GEOCLOUD_TILE_LOG_MS）。
  bool lastVerboseLog=true;
  size_t lastLoggedDemand=0;
  size_t lastLoggedMounted=0;
  size_t lastLoggedPlan=0;
  size_t lastLoggedPredict=0;
  size_t lastLoggedShared=0;
  std::chrono::steady_clock::time_point lastTileLogTime{};

  static TilesetSession create(const std::string& tilesetJsonPath, cache::TileContentCache& cache,
                               const std::string& sessionId, const ViewParams& view);

  // 选择 → 加载有界需求（+可选预测）→ 由就绪可见 tile 重建 Group。
  // 返回最终选择的 demand 大小（live 漫游诊断）。
  size_t refresh();
  // 最近刷新是否输出冗长行（配对 LIVE TILE REFRESH）。
  bool tookVerboseLog() const { return lastVerboseLog; }
  vsg::ref_ptr<vsg::Node> node() const { return root; }
  size_t visibleCount() const { return mounted.size(); }
};

} // namespace tileset
