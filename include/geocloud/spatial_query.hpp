#pragma once
#include "entity.hpp"
#include "error.hpp"
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace geocloud {

enum class PickHonesty {
  Exact,
  Approximate,
  Stale,
  Unavailable
};

inline const char* toString(PickHonesty h) {
  switch (h) {
    case PickHonesty::Exact: return "exact";
    case PickHonesty::Approximate: return "approximate";
    case PickHonesty::Stale: return "stale";
    default: return "unavailable";
  }
}

struct PickRequest {
  double normalizedScreenX = 0.5;
  double normalizedScreenY = 0.5;
  std::optional<uint64_t> presentedFrameId;
  uint64_t currentPresentedFrameId = 0;
  uint64_t maxFrameSkew = 30; // 帧数
};

struct PickHit {
  bool ok = false;
  std::string kind; // 种类：ellipsoid|dem|tileset|entity|none
  double lon = 0, lat = 0, heightM = 0;
  double t = 0;
  std::string entityId;
  PickHonesty honesty = PickHonesty::Unavailable;
  std::string message;
};

// 阶段 C 门面：诚实度标记 + 基于集合的实体近似 AABB 命中。
// 完整 DEM/tileset 射线拾取仍在 geo::geo_pick（直播 DC 路径）。
class SpatialQueryEngine {
public:
  explicit SpatialQueryEngine(const EntityCollection* entities = nullptr) : entities_(entities) {}

  void setEntities(const EntityCollection* entities) { entities_ = entities; }

  PickHit classifyFrameHonesty(const PickRequest& req) const {
    PickHit h;
    if (!req.presentedFrameId) {
      h.honesty = PickHonesty::Unavailable;
      h.message = "missing presentedFrameId";
      return h;
    }
    const uint64_t fid = *req.presentedFrameId;
    if (req.currentPresentedFrameId == 0) {
      h.honesty = PickHonesty::Approximate;
      h.message = "current frame unknown";
      return h;
    }
    const uint64_t skew = (req.currentPresentedFrameId > fid)
      ? (req.currentPresentedFrameId - fid)
      : (fid - req.currentPresentedFrameId);
    if (skew > req.maxFrameSkew) {
      h.honesty = PickHonesty::Stale;
      h.message = "presentedFrameId skew too large";
      return h;
    }
    if (skew == 0) {
      h.honesty = PickHonesty::Exact;
      h.message = "frame matched";
    } else {
      h.honesty = PickHonesty::Approximate;
      h.message = "frame near-match";
    }
    return h;
  }

  // 屏幕归一化点 vs 实体 lon/lat 邻近（度）。不是 GPU 射线。
  PickHit pickEntityApproximate(const PickRequest& req, double lonHint, double latHint, double maxDeg = 0.01) const {
    PickHit base = classifyFrameHonesty(req);
    if (base.honesty == PickHonesty::Unavailable || base.honesty == PickHonesty::Stale) {
      base.ok = false;
      base.kind = "none";
      return base;
    }
    if (!entities_) {
      base.ok = false;
      base.kind = "none";
      base.message = "no entity collection";
      return base;
    }
    const auto sharedEntities = entities_->list(EntityScope::Shared);
    const Entity* best = nullptr;
    double bestD = maxDeg;
    auto consider = [&](const Entity& e) {
      if (!e.visible) return;
      if (e.kind != EntityKind::Point && e.kind != EntityKind::Billboard &&
          e.kind != EntityKind::Label && e.kind != EntityKind::Model) return;
      const double d = std::hypot(e.lon - lonHint, e.lat - latHint);
      if (d <= bestD) { bestD = d; best = &e; }
    };
    for (const auto& e : sharedEntities) consider(e);
    if (!best) {
      base.ok = false;
      base.kind = "none";
      base.message += "; no entity in range";
      return base;
    }
    base.ok = true;
    base.kind = "entity";
    base.entityId = best->id;
    base.lon = best->lon;
    base.lat = best->lat;
    base.heightM = best->heightM;
    if (base.honesty == PickHonesty::Exact) base.honesty = PickHonesty::Approximate; // 实体拾取为屏幕近似
    base.message = "entity proximity hit";
    return base;
  }

private:
  const EntityCollection* entities_ = nullptr;
};

} // namespace geocloud
