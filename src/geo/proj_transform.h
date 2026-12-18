#pragma once
#include "geo_transform.h"
#include <proj.h>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace geo {

// CRS 变换诚实性标签（阶段 A.1）。无格网证据勿声称测量级。
enum class ProjHonesty : unsigned char {
  Unavailable = 0,   // PROJ create/transform failed or PROJ not linked
  EllipsoidApprox,   // null / ballpark / ellipsoid-only (no datum grid)
  Helmert,           // parametric 3/7-param style
  Grid               // hgridshift / vgridshift / +grids=
};

inline const char* projHonestyName(ProjHonesty h){
  switch (h) {
    case ProjHonesty::Unavailable: return "unavailable";
    case ProjHonesty::EllipsoidApprox: return "ellipsoid-approx";
    case ProjHonesty::Helmert: return "helmert";
    case ProjHonesty::Grid: return "grid";
  }
  return "unavailable";
}

inline ProjHonesty classifyProjPipeline(const std::string& pipeline){
  std::string s = pipeline;
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (s.empty()) return ProjHonesty::Unavailable;
  if (s.find("hgridshift") != std::string::npos ||
      s.find("vgridshift") != std::string::npos ||
      s.find("+grids=") != std::string::npos ||
      s.find("gridshift") != std::string::npos) {
    return ProjHonesty::Grid;
  }
  if (s.find("helmert") != std::string::npos ||
      s.find("towgs84") != std::string::npos ||
      s.find("affine") != std::string::npos) {
    return ProjHonesty::Helmert;
  }
  // 粗估 / 空操作 / 仅转换 / 相同 CRS
  return ProjHonesty::EllipsoidApprox;
}

struct ProjContext {
  PJ_CONTEXT* ctx = nullptr;
  explicit ProjContext(const char* projDataDir = nullptr){
    ctx = proj_context_create();
    if (!ctx) return;
    // 优先显式 PROJ_DATA/参数，避免系统 PostGIS 遮蔽 vcpkg。
    std::vector<const char*> paths;
    std::string envPath;
    if (projDataDir && *projDataDir) {
      paths.push_back(projDataDir);
    } else if (const char* env = std::getenv("PROJ_DATA"); env && *env) {
      envPath = env;
      paths.push_back(envPath.c_str());
    }
    if (!paths.empty()) {
      proj_context_set_search_paths(ctx, static_cast<int>(paths.size()), paths.data());
    }
  }
  ~ProjContext(){
    if (ctx) proj_context_destroy(ctx);
    ctx = nullptr;
  }
  ProjContext(const ProjContext&) = delete;
  ProjContext& operator=(const ProjContext&) = delete;
  bool ok() const { return ctx != nullptr; }
};

struct ProjTransformResult {
  bool ok = false;
  LonLatHeight out{};
  ProjHonesty honesty = ProjHonesty::Unavailable;
  std::string pipeline;
  std::string error;
};

// 经 PROJ crs_to_crs 的 EPSG/WKT 地理经纬（度）+ 椭球高（米）。
// 非逐帧热路径。源/目标例："EPSG:4490"、"EPSG:4326"、WKT。
class ProjCrsTransform {
public:
  ProjCrsTransform(ProjContext& context,
                   const std::string& sourceCrs,
                   const std::string& targetCrs)
    : ctx_(context.ctx){
    if (!ctx_) {
      error_ = "no-proj-context";
      return;
    }
    PJ* raw = proj_create_crs_to_crs(ctx_, sourceCrs.c_str(), targetCrs.c_str(), nullptr);
    if (!raw) {
      error_ = proj_errno_string(proj_context_errno(ctx_));
      if (error_.empty()) error_ = "proj_create_crs_to_crs-failed";
      return;
    }
    // 为 GIS 风格调用方归一化轴顺序为 lon/lat。
    PJ* norm = proj_normalize_for_visualization(ctx_, raw);
    proj_destroy(raw);
    if (!norm) {
      error_ = proj_errno_string(proj_context_errno(ctx_));
      if (error_.empty()) error_ = "proj_normalize_for_visualization-failed";
      return;
    }
    pj_ = norm;
    const char* asProj = proj_as_proj_string(ctx_, pj_, PJ_PROJ_5, nullptr);
    if (asProj) pipeline_ = asProj;
    honesty_ = classifyProjPipeline(pipeline_);
  }

  ~ProjCrsTransform(){
    if (pj_) proj_destroy(pj_);
    pj_ = nullptr;
  }

  ProjCrsTransform(const ProjCrsTransform&) = delete;
  ProjCrsTransform& operator=(const ProjCrsTransform&) = delete;

  bool ok() const { return pj_ != nullptr; }
  const std::string& error() const { return error_; }
  const std::string& pipeline() const { return pipeline_; }
  ProjHonesty honesty() const { return honesty_; }

  ProjTransformResult forward(const LonLatHeight& llh) const {
    return transform(PJ_FWD, llh);
  }
  ProjTransformResult inverse(const LonLatHeight& llh) const {
    return transform(PJ_INV, llh);
  }

private:
  ProjTransformResult transform(PJ_DIRECTION dir, const LonLatHeight& llh) const {
    ProjTransformResult r;
    r.honesty = honesty_;
    r.pipeline = pipeline_;
    if (!pj_) {
      r.error = error_.empty() ? "transform-not-ready" : error_;
      return r;
    }
    PJ_COORD in = proj_coord(llh.lonDeg, llh.latDeg, llh.h, 0.0);
    proj_errno_reset(pj_);
    PJ_COORD out = proj_trans(pj_, dir, in);
    const int err = proj_errno(pj_);
    if (err != 0) {
      r.error = proj_errno_string(err);
      r.honesty = ProjHonesty::Unavailable;
      return r;
    }
    // 有则根据上次运算细化诚实性标签。
    if (PJ* last = proj_trans_get_last_used_operation(pj_)) {
      if (const char* lastProj = proj_as_proj_string(ctx_, last, PJ_PROJ_5, nullptr)) {
        r.pipeline = lastProj;
        r.honesty = classifyProjPipeline(r.pipeline);
      }
    }
    r.ok = true;
    r.out.lonDeg = out.xyz.x;
    r.out.latDeg = out.xyz.y;
    r.out.h = out.xyz.z;
    return r;
  }

  PJ_CONTEXT* ctx_ = nullptr;
  PJ* pj_ = nullptr;
  ProjHonesty honesty_ = ProjHonesty::Unavailable;
  std::string pipeline_;
  std::string error_;
};

inline std::string defaultVcpkgProjData(){
  if (const char* env = std::getenv("PROJ_DATA"); env && *env) return env;
  return {};
}

} // namespace geo
