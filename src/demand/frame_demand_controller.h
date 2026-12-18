#pragma once
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace service98 {

enum class RenderMode { Continuous, Hybrid, OnDemand };

enum DirtyFlag : uint32_t {
  DirtyNone = 0,
  DirtyCamera = 1u << 0,
  DirtyViewport = 1u << 1,
  DirtyVisibleSet = 1u << 2,
  DirtyTileReady = 1u << 3,
  DirtyScene = 1u << 4,
  DirtyQuality = 1u << 5,
  DirtySession = 1u << 6,
  DirtyKeyframe = 1u << 7,
  DirtyForceRefresh = 1u << 8,
  DirtyInteraction = 1u << 9
};

inline RenderMode parseRenderMode(const char* value){
  if (!value || !*value) return RenderMode::Continuous;
  std::string mode(value);
  for (auto& c : mode) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (mode == "hybrid") return RenderMode::Hybrid;
  if (mode == "on-demand" || mode == "ondemand" || mode == "demand") return RenderMode::OnDemand;
  return RenderMode::Continuous;
}

inline const char* renderModeName(RenderMode mode){
  switch (mode) {
  case RenderMode::Hybrid: return "hybrid";
  case RenderMode::OnDemand: return "on-demand";
  default: return "continuous";
  }
}

class FrameDemandController {
public:
  using Clock = std::chrono::steady_clock;

  FrameDemandController(){
    mode_ = parseRenderMode(std::getenv("GEOCLOUD_RENDER_MODE"));
    idleTimeoutMs_ = envInt("GEOCLOUD_IDLE_TIMEOUT_MS", 500);
    idleRenderFps_ = envInt("GEOCLOUD_IDLE_RENDER_FPS", 3);
    idleEncodeFps_ = envInt("GEOCLOUD_IDLE_ENCODE_FPS", 5);
    forceRefreshMs_ = envInt("GEOCLOUD_FORCE_REFRESH_MS", 0);
    if (idleRenderFps_ < 0) idleRenderFps_ = 0;
    if (idleEncodeFps_ < 0) idleEncodeFps_ = 0;
    if (idleTimeoutMs_ < 0) idleTimeoutMs_ = 0;
    lastInteraction_ = Clock::now();
    lastRender_ = Clock::time_point{};
    lastEncode_ = Clock::time_point{};
    mark(DirtySession | DirtyForceRefresh);
  }

  RenderMode mode() const { return mode_; }
  const char* modeName() const { return renderModeName(mode_); }
  uint64_t version() const { return version_; }
  uint64_t renderCount() const { return renderCount_; }
  uint64_t skipCount() const { return skipCount_; }
  uint64_t reuseCount() const { return reuseCount_; }
  uint64_t wakeupCount() const { return wakeupCount_; }
  uint64_t encodeCount() const { return encodeCount_; }
  uint64_t encodeSkipCount() const { return encodeSkipCount_; }
  int idleRenderFps() const { return idleRenderFps_; }
  int idleEncodeFps() const { return idleEncodeFps_; }
  bool hasReusableFrame() const { return hasReusableFrame_; }

  void mark(uint32_t flags){
    if (!flags) return;
    dirty_ |= flags;
    ++version_;
    // DirtyKeyframe 仅影响编码：不得重置空闲超时或强制 Vulkan 渲染。
    if (flags & (DirtyCamera | DirtyInteraction | DirtyScene | DirtyQuality | DirtySession | DirtyVisibleSet | DirtyTileReady)) {
      lastInteraction_ = Clock::now();
    }
  }

  void noteCameraMotion(bool moved){
    if (moved) mark(DirtyCamera | DirtyInteraction);
  }

  void noteKeyframeRequest(){ mark(DirtyKeyframe); }
  void noteSceneChanged(){ mark(DirtyScene); }
  void noteQualityChanged(){ mark(DirtyQuality); }

  bool shouldRender(Clock::time_point now, bool reusableNv12Ready){
    if (mode_ == RenderMode::Continuous) {
      noteRendered(now);
      return true;
    }
    if (!reusableNv12Ready) {
      noteRendered(now);
      return true;
    }

    const uint32_t renderDirty = dirty_ & ~DirtyKeyframe;
    const bool interacting = renderDirty != DirtyNone ||
      (idleTimeoutMs_ > 0 && now - lastInteraction_ < std::chrono::milliseconds(idleTimeoutMs_));

    if (interacting) {
      if (wasSkipping_) ++wakeupCount_;
      wasSkipping_ = false;
      noteRendered(now);
      return true;
    }

    if (forceRefreshMs_ > 0 && lastRender_.time_since_epoch().count() != 0 &&
        now - lastRender_ >= std::chrono::milliseconds(forceRefreshMs_)) {
      mark(DirtyForceRefresh);
      noteRendered(now);
      return true;
    }

    if (mode_ == RenderMode::Hybrid && idleRenderFps_ > 0) {
      const auto minPeriod = std::chrono::microseconds(1000000 / idleRenderFps_);
      if (lastRender_.time_since_epoch().count() == 0 || now - lastRender_ >= minPeriod) {
        mark(DirtyForceRefresh);
        noteRendered(now);
        return true;
      }
    }

    wasSkipping_ = true;
    ++skipCount_;
    ++reuseCount_;
    return false;
  }

  // 阶段 B-2：独立节拍编码/发送。绝不重发上一段码流。
  bool shouldEncode(Clock::time_point now, bool doRender, bool keyframeNeeded){
    if (keyframeNeeded) dirty_ &= ~DirtyKeyframe;
    if (mode_ == RenderMode::Continuous) {
      noteEncoded(now);
      return true;
    }
    if (doRender || keyframeNeeded || lastEncode_.time_since_epoch().count() == 0) {
      noteEncoded(now);
      return true;
    }
    if (idleEncodeFps_ > 0) {
      const auto minPeriod = std::chrono::microseconds(1000000 / idleEncodeFps_);
      if (now - lastEncode_ >= minPeriod) {
        noteEncoded(now);
        return true;
      }
    }
    ++encodeSkipCount_;
    return false;
  }

private:
  static int envInt(const char* name, int fallback){
    if (const char* v = std::getenv(name); v && *v) return std::stoi(v);
    return fallback;
  }

  void noteRendered(Clock::time_point now){
    dirty_ = DirtyNone;
    lastRender_ = now;
    ++renderCount_;
    hasReusableFrame_ = true;
    wasSkipping_ = false;
  }

  void noteEncoded(Clock::time_point now){
    lastEncode_ = now;
    ++encodeCount_;
  }

  RenderMode mode_ = RenderMode::Continuous;
  int idleTimeoutMs_ = 500;
  int idleRenderFps_ = 3;
  int idleEncodeFps_ = 5;
  int forceRefreshMs_ = 0;
  uint32_t dirty_ = DirtyForceRefresh;
  uint64_t version_ = 1;
  uint64_t renderCount_ = 0;
  uint64_t skipCount_ = 0;
  uint64_t reuseCount_ = 0;
  uint64_t wakeupCount_ = 0;
  uint64_t encodeCount_ = 0;
  uint64_t encodeSkipCount_ = 0;
  bool hasReusableFrame_ = false;
  bool wasSkipping_ = false;
  Clock::time_point lastInteraction_{};
  Clock::time_point lastRender_{};
  Clock::time_point lastEncode_{};
};

} // namespace service98
