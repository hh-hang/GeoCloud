#pragma once
#include "geo_control_protocol.h"
#include "geo_camera.h"
#include "vsg_map_camera.h"
#include "presented_frame_camera.h"
#include "../terrain/terrain_engine.h"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace geo {

inline Json geoCameraResult(const Json& requestId, bool ok, const char* phase, bool cancelled, const std::string& error = {}) {
  Json out{
    {"type", "geo-camera-result"},
    {"ok", ok},
    {"phase", phase},
    {"cancelled", cancelled},
    {"presented", false},
  };
  if (!requestId.is_null()) out["requestId"] = requestId;
  if (!error.empty()) out["error"] = error;
  return out;
}

inline bool geoCameraRequestId(const Json& j, Json& requestId) {
  if (!j.contains("requestId") || !j["requestId"].is_number()) return false;
  const double value = j["requestId"].get<double>();
  if (!std::isfinite(value) || value <= 0.0 || value > 9.0e15) return false;
  requestId = j["requestId"];
  return true;
}

// Producer 线程地理控制：DataChannel 收件箱 -> 相机/拾取 -> 出站回复。
struct GeoDcSession {
  GeoCameraController cam;
  VsgMapCamera globe;
  bool globeControls = false;
  PresentedFrameCameraRing ring{64};
  CameraRelativeOrigin origin{};
  bool originValid = false;
  bool ecefLookAt = false; // true：经相机相对 ECEF 眼点/目标同步 Scene
  const terrain::TerrainEngine* terrain = nullptr;
  // D1+：可选融合 tileset 的 ECEF AABB（GEOCLOUD_FUSE_TILESET 路径填充）。
  std::vector<WorldAabb> tilesetAabbs;

  std::uint64_t lastPresentedFrameId = 0;
  std::uint64_t geoCameraCommands = 0;
  std::uint64_t geoPickOk = 0;
  std::uint64_t geoPickFail = 0;
  // 仅在 presented frame 命中后调用。不得改用更新的相机。
  std::function<void(Json&, const GeoCameraSnapshot&, double, double)> annotatePick;

  void setOriginFromLonLatHeight(const LonLatHeight& llh){
    origin.setFromLonLatHeight(llh);
    originValid = true;
    ecefLookAt = true;
    if (!geoBootstrapped_) {
      cam.flyTo(llh, cam.rangeM > 0 ? cam.rangeM : 1500.0);
      geoBootstrapped_ = true;
    }
  }

  void enqueue(Json j){
    std::lock_guard<std::mutex> lock(mu_);
    const auto t = j.value("type", "");
    if (t == "geo-camera") pendingCam_.push_back(std::move(j));
    else if (t == "geo-pick") pendingPick_.push_back(std::move(j));
  }

  // 应用待处理 geo-camera 命令。返回已应用数量。
  // 带 requestId 的命令把 geo-camera-result 放进 takeCameraReplies()。
  // duration > 0 的 globe flyTo 不在这里完成，结束后由 takeFlightReplies() 送出。
  size_t drainCameraCommands(){
    std::deque<Json> batch;
    {
      std::lock_guard<std::mutex> lock(mu_);
      batch.swap(pendingCam_);
    }
    size_t n = 0;
    for (auto& j : batch) {
      Json requestId;
      const bool tracked = geoCameraRequestId(j, requestId);
      const auto op = j.value("operation", "");
      if (op == "worldToWindow") {
        if (tracked) cameraReplies_.push_back(projectPresentedPoint(j, requestId));
        ++n; ++geoCameraCommands;
        continue;
      }
      double duration = 0.0;
      if (j.contains("duration")) {
        if (!j["duration"].is_number() || !std::isfinite(j["duration"].get<double>()) || j["duration"].get<double>() < 0.0) {
          if (tracked) cameraReplies_.push_back(geoCameraResult(requestId, false, "failed", false, "invalid-duration"));
          continue;
        }
        duration = j["duration"].get<double>();
      }
      if ((op == "setView" || op == "lookAt") && duration > 0.0) {
        if (tracked) cameraReplies_.push_back(geoCameraResult(requestId, false, "failed", false, "unsupported-duration"));
        continue;
      }
      std::string err;
      bool applied = false;
      if (globeControls) {
        applied = globe.apply(j, err);
        if (!applied && globeDropLogs_ < 4) {
          ++globeDropLogs_;
          const std::string phase = j.value("phase", "");
          std::fprintf(stderr, "[GLOBE CAM] ignored op=%s phase=%s err=%s\n",
            op.c_str(), phase.c_str(), err.c_str());
        }
      } else if (applyGeoCameraJson(j, cam, err)) {
        applied = true;
        if (!ecefLookAt && op == "pan") {
          localPanEastM_ += j.value("eastM", 0.0);
          localPanNorthM_ += j.value("northM", 0.0);
        }
      }
      if (applied) {
        ++n; ++geoCameraCommands;
      }
      const bool defer = applied && globeControls && op == "flyTo" && duration > 0.0;
      if (tracked && !defer) {
        cameraReplies_.push_back(applied
          ? geoCameraResult(requestId, true, "complete", false)
          : geoCameraResult(requestId, false, "failed", false, err.empty() ? "camera-rejected" : err));
      }
    }
    return n;
  }

  std::vector<Json> takeCameraReplies() {
    std::vector<Json> out;
    out.swap(cameraReplies_);
    return out;
  }

  std::vector<Json> takeFlightReplies() {
    std::vector<Json> out;
    if (!globeControls) return out;
    for (const auto& notice : globe.consumeFlightNotices()) {
      Json requestId = notice.requestId;
      out.push_back(geoCameraResult(requestId, true, notice.cancelled ? "cancelled" : "complete", notice.cancelled));
    }
    return out;
  }

  // 针对 presented-frame 环解析拾取。返回回复 JSON 对象。
  std::vector<Json> drainPickRequests(){
    std::deque<Json> batch;
    {
      std::lock_guard<std::mutex> lock(mu_);
      batch.swap(pendingPick_);
    }
    std::vector<Json> out;
    out.reserve(batch.size());
    for (auto& j : batch) {
      std::uint64_t fid = 0; double nx = 0, ny = 0; std::string err;
      Json r;
      if (!parseGeoPickJson(j, fid, nx, ny, err)) {
        r["type"] = "geo-pick-result";
        r["ok"] = false;
        r["error"] = err;
        std::uint64_t badFid = 0;
        if (j.contains("presentedFrameId") && j["presentedFrameId"].is_number())
          badFid = j["presentedFrameId"].get<std::uint64_t>();
        r["presentedFrameId"] = badFid;
        ++geoPickFail;
      } else {
        auto cam = ring.lookup(fid);
        if (!cam) {
          r["type"] = "geo-pick-result";
          r["ok"] = false;
          r["error"] = "unknown-presentedFrameId";
          r["presentedFrameId"] = fid;
          ++geoPickFail;
        } else {
          auto hit = pickWithTilesetAabbs(*cam, nx, ny, terrain,
                                          tilesetAabbs.empty() ? nullptr : tilesetAabbs.data(),
                                          tilesetAabbs.size());
          r = geoPickResultToJson(hit);
          if (annotatePick) annotatePick(r, *cam, nx, ny);
          if (r.value("ok", false)) ++geoPickOk; else ++geoPickFail;
        }
      }
      if (j.contains("requestId") && j["requestId"].is_number_unsigned()) {
        r["requestId"] = j["requestId"];
      }
      out.push_back(std::move(r));
    }
    return out;
  }

  GeoCameraSnapshot cameraFrame(std::uint64_t id, int width, int height, double vfovDeg = 45.0) const {
    return globeControls ? globe.snapshot(id) : makeSnapshot(cam, id, width, height, vfovDeg);
  }

  void presentFrame(const GeoCameraSnapshot& frame){
    ring.present(frame);
    lastPresentedFrameId = frame.presentedFrameId;
    lastCameraValid_ = (frame.eyeEcef.x != 0 || frame.eyeEcef.y != 0 || frame.eyeEcef.z != 0) &&
                       std::isfinite(frame.eyeEcef.x) && std::isfinite(frame.eyeEcef.y) && std::isfinite(frame.eyeEcef.z);
    if (lastCameraValid_) lastFrame_ = frame;
  }

  Json presentedFrameNotice() const {
    Json msg{{"type", "presented-frame"}, {"presentedFrameId", lastPresentedFrameId}};
    if (lastCameraValid_) {
      msg["camera"] = {
        {"lon", lastFrame_.target.lonDeg},
        {"lat", lastFrame_.target.latDeg},
        {"heightM", lastFrame_.target.h},
        {"rangeM", lastFrame_.rangeM},
        {"eye", Json::array({lastFrame_.eyeEcef.x, lastFrame_.eyeEcef.y, lastFrame_.eyeEcef.z})}
      };
    }
    return msg;
  }

  // 将 geo 相机映射到本地轨道 SceneRenderer（yaw/elevation/distance + pan）。
  template <class Scene>
  void syncLocalOrbit(Scene& scene) const {
    scene.yaw = cam.yawRad;
    scene.elevation = cam.pitchRad;
    scene.distance = std::clamp(cam.rangeM, scene.radius * 0.05, scene.radius * 100.0);
    if (!localHomeValid_) {
      localHomeX_ = scene.center.x;
      localHomeY_ = scene.center.y;
      localHomeZ_ = scene.center.z;
      localHomeValid_ = true;
    }
    // 与 GeoCamera ENU→XY 约定一致：E→X，N→Y，Z-up。
    scene.center = {localHomeX_ + localPanEastM_, localHomeY_ + localPanNorthM_, localHomeZ_};
    scene.updateCamera();
  }

  // 将 geo 相机映射到相机相对 ECEF LookAt（globe 融合路径）。
  template <class Scene>
  void syncEcefLookAt(Scene& scene) const {
    if (!originValid) { syncLocalOrbit(scene); return; }
    if (globeControls) {
      const auto pose = globe.snapshot(0);
      const auto eye = ecefMinusOrigin(pose.eyeEcef, origin);
      const auto center = ecefMinusOrigin(pose.centerEcef, origin);
      scene.setLook({eye.x, eye.y, eye.z}, {center.x, center.y, center.z}, {pose.upEcef.x, pose.upEcef.y, pose.upEcef.z});
      return;
    }
    double ex, ey, ez, cx, cy, cz;
    cam.toRelativeLookAt(origin, ex, ey, ez, cx, cy, cz);
    scene.setEyeTarget({ex, ey, ez}, {cx, cy, cz});
  }

  template <class Scene>
  void syncScene(Scene& scene) const {
    if (ecefLookAt && originValid) syncEcefLookAt(scene);
    else syncLocalOrbit(scene);
  }

  Json projectPresentedPoint(const Json& j, const Json& requestId) const {
    auto fail = [&](const char* error) {
      Json reply = geoCameraResult(requestId, false, "failed", false, error);
      if (j.contains("presentedFrameId") && j["presentedFrameId"].is_number()) {
        reply["presentedFrameId"] = j["presentedFrameId"];
      }
      return reply;
    };
    if (!j.contains("presentedFrameId") || !j["presentedFrameId"].is_number()) return fail("invalid-presented-frame");
    const double frameValue = j["presentedFrameId"].get<double>();
    if (!std::isfinite(frameValue) || frameValue < 0.0 || frameValue > 9.0e15) return fail("invalid-presented-frame");
    const auto frameId = static_cast<std::uint64_t>(frameValue);
    if (!j.contains("ecef") || !j["ecef"].is_array() || j["ecef"].size() != 3) return fail("invalid-position");
    Ecef world;
    try {
      world.x = j["ecef"][0].get<double>();
      world.y = j["ecef"][1].get<double>();
      world.z = j["ecef"][2].get<double>();
    } catch (const std::exception&) {
      return fail("invalid-position");
    }
    if (!std::isfinite(world.x) || !std::isfinite(world.y) || !std::isfinite(world.z)) return fail("invalid-position");
    const auto frame = ring.lookup(frameId);
    if (!frame) return fail("unknown-presentedFrameId");
    const auto pixel = worldToWindow(*frame, world);
    if (!pixel) return fail("behind-camera");
    Json reply = geoCameraResult(requestId, true, "complete", false);
    reply["presented"] = true;
    reply["presentedFrameId"] = frameId;
    reply["x"] = pixel->x;
    reply["y"] = pixel->y;
    reply["width"] = frame->widthPx;
    reply["height"] = frame->heightPx;
    return reply;
  }

private:
  bool geoBootstrapped_ = false;
  std::mutex mu_;
  std::deque<Json> pendingCam_;
  std::deque<Json> pendingPick_;
  std::vector<Json> cameraReplies_;
  // syncLocalOrbit 用：首次同步时记下 look 中心，pan 累加到 XY。
  mutable bool localHomeValid_ = false;
  mutable double localHomeX_ = 0, localHomeY_ = 0, localHomeZ_ = 0;
  double localPanEastM_ = 0, localPanNorthM_ = 0;
  int globeDropLogs_ = 0;
  bool lastCameraValid_ = false;
  GeoCameraSnapshot lastFrame_{};
};

} // namespace geo
