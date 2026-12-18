#pragma once
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace service98 {

// 阶段 D-1：决定何时由实时相机驱动 TilesetSession::refresh()。
// 杀开关 GEOCLOUD_LIVE_TILES=0（默认）/ 1。
class LiveTileRefreshController {
public:
  using Clock = std::chrono::steady_clock;

  LiveTileRefreshController(){
    enabled_ = envFlag("GEOCLOUD_LIVE_TILES", false);
    refreshMs_ = envInt("GEOCLOUD_TILE_REFRESH_MS", 250);
    moveEps_ = envDouble("GEOCLOUD_TILE_MOVE_EPS", 2.0);
    if (refreshMs_ < 0) refreshMs_ = 0;
    if (moveEps_ < 0) moveEps_ = 0;
  }

  bool enabled() const { return enabled_; }
  int refreshMs() const { return refreshMs_; }
  double moveEps() const { return moveEps_; }
  uint64_t refreshCount() const { return refreshCount_; }

  // doRender 为 false：Hybrid 空闲编码复用不得刷新。
  bool shouldRefresh(Clock::time_point now, bool doRender,
                     double eyeX, double eyeY, double eyeZ,
                     double fwdX, double fwdY, double fwdZ){
    if (!enabled_ || !doRender) return false;
    if (refreshCount_ > 0 && refreshMs_ > 0 &&
        now - lastRefresh_ < std::chrono::milliseconds(refreshMs_)) {
      return false;
    }
    const bool first = refreshCount_ == 0;
    const bool moved = first ||
      dist(eyeX, eyeY, eyeZ, lastEyeX_, lastEyeY_, lastEyeZ_) >= moveEps_ ||
      dist(fwdX, fwdY, fwdZ, lastFwdX_, lastFwdY_, lastFwdZ_) >= 0.02;
    if (!moved) return false;
    lastRefresh_ = now;
    lastEyeX_ = eyeX; lastEyeY_ = eyeY; lastEyeZ_ = eyeZ;
    lastFwdX_ = fwdX; lastFwdY_ = fwdY; lastFwdZ_ = fwdZ;
    ++refreshCount_;
    return true;
  }

private:
  static bool envFlag(const char* name, bool fallback){
    const char* v = std::getenv(name);
    if (!v || !*v) return fallback;
    std::string s(v);
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s == "1" || s == "true" || s == "yes" || s == "on";
  }
  static int envInt(const char* name, int fallback){
    if (const char* v = std::getenv(name); v && *v) return std::stoi(v);
    return fallback;
  }
  static double envDouble(const char* name, double fallback){
    if (const char* v = std::getenv(name); v && *v) return std::stod(v);
    return fallback;
  }
  static double dist(double ax, double ay, double az, double bx, double by, double bz){
    const double dx = ax - bx, dy = ay - by, dz = az - bz;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
  }

  bool enabled_ = false;
  int refreshMs_ = 250;
  double moveEps_ = 2.0;
  uint64_t refreshCount_ = 0;
  Clock::time_point lastRefresh_{};
  double lastEyeX_ = 0, lastEyeY_ = 0, lastEyeZ_ = 0;
  double lastFwdX_ = 0, lastFwdY_ = 0, lastFwdZ_ = 0;
};

} // namespace service98
