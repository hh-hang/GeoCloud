#pragma once
#include "../render/shared_scene_resources.h"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace cache {

struct TileCacheStats {
  size_t residents=0;
  size_t hits=0;
  size_t misses=0;
  size_t evictions=0;
  size_t holds=0;
  size_t sharedEntries=0;
  size_t softLimit=0;
};

class TileContentCache {
public:
  TileContentCache(SharedSceneResources& shared, uint64_t deviceGeneration, size_t softLimit=256);

  SharedSceneHandle loadOrGet(const std::string& datasetId, const std::string& absoluteGlbPath,
                              const std::string& sessionId);

  void releaseSession(const std::string& sessionId);
  TileCacheStats stats() const;
  size_t softLimit() const { return softLimit_; }

private:
  void touchLocked(const std::string& contentKey);
  void enforceSoftLimit();
  bool shouldLogCache(bool force);

  SharedSceneResources& shared_;
  uint64_t deviceGeneration_;
  size_t softLimit_;
  mutable std::mutex mu_;
  size_t hits_=0, misses_=0, evictions_=0, holds_=0, useClock_=0;
  std::unordered_map<std::string, std::unordered_set<std::string>> sessionKeys_;
  std::unordered_map<std::string, uint64_t> lastUse_;
  std::chrono::steady_clock::time_point lastCacheLog_{};
  bool lastHitLog_=false;
  size_t lastLoggedEntries_=0;
};

} // namespace cache
