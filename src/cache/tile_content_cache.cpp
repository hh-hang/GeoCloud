#include "tile_content_cache.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iostream>

namespace cache {
namespace {

int envInt(const char* name, int fallback){
  if (const char* v = std::getenv(name); v && *v) {
    try { return std::stoi(v); } catch (...) {}
  }
  return fallback;
}

} // namespace

TileContentCache::TileContentCache(SharedSceneResources& shared, uint64_t deviceGeneration, size_t softLimit)
 : shared_(shared), deviceGeneration_(deviceGeneration), softLimit_(softLimit) {
  if(const char* env=std::getenv("GEOCLOUD_TILE_SOFT_LIMIT")){
    try{
      const auto parsed=std::stoull(env);
      if(parsed>0) softLimit_=static_cast<size_t>(parsed);
    }catch(...){}
  }
}

void TileContentCache::touchLocked(const std::string& contentKey){
  lastUse_[contentKey]=++useClock_;
}

bool TileContentCache::shouldLogCache(bool force){
  const int logMs=envInt("GEOCLOUD_TILE_LOG_MS", 2000);
  if(logMs<=0 || force) return true;
  const auto now=std::chrono::steady_clock::now();
  if(lastCacheLog_.time_since_epoch().count()==0 ||
     now-lastCacheLog_>=std::chrono::milliseconds(logMs)){
    lastCacheLog_=now;
    return true;
  }
  return false;
}

void TileContentCache::enforceSoftLimit(){
  if(softLimit_==0) return;
  for(int sweep=0; sweep<4 && shared_.entryCount()>softLimit_; ++sweep){
    std::unordered_map<std::string, uint64_t> snapshot;
    {
      std::lock_guard<std::mutex> g(mu_);
      snapshot=lastUse_;
    }
    std::vector<std::pair<uint64_t,std::string>> idle;
    for(const auto& kv:snapshot){
      const auto st=shared_.stats(kv.first);
      if(st.refCount==0) idle.push_back({kv.second, kv.first});
    }
    std::sort(idle.begin(), idle.end(), [](const auto& a, const auto& b){ return a.first < b.first; });
    if(idle.empty()){
      size_t holdCount=0;
      {
        std::lock_guard<std::mutex> g(mu_);
        holdCount=++holds_;
      }
      // Hold is always logged (critical pressure signal).
      std::cout<<"[P1 TILE LRU] hold sharedEntries="<<shared_.entryCount()
               <<" softLimit="<<softLimit_<<" reason=no-idle-victim holds="<<holdCount<<"\n";
      break;
    }
    bool anyEvicted=false, anyDeferred=false;
    for(const auto& kv:idle){
      if(shared_.entryCount()<=softLimit_) break;
      const auto& victim=kv.second;
      const auto result=shared_.tryEvictIdle(victim);
      if(result==RetireResult::Evicted){
        anyEvicted=true;
        {
          std::lock_guard<std::mutex> g(mu_);
          lastUse_.erase(victim);
          ++evictions_;
        }
        // Evict always logged.
        std::cout<<"[P1 TILE LRU] evict key="<<victim
                 <<" sharedEntries="<<shared_.entryCount()
                 <<" softLimit="<<softLimit_<<"\n";
      }else if(result==RetireResult::Deferred){
        anyDeferred=true;
      }
    }
    if(!anyEvicted && !anyDeferred){
      break;
    }
  }
}

SharedSceneHandle TileContentCache::loadOrGet(const std::string& datasetId, const std::string& absoluteGlbPath,
                                              const std::string& sessionId){
  const auto key=SharedSceneResources::makeContentKey(datasetId, absoluteGlbPath, deviceGeneration_);
  const bool hit=shared_.has(key);
  auto h=shared_.loadOrGet(datasetId, absoluteGlbPath);
  shared_.acquire(h.contentKey, sessionId);
  {
    std::lock_guard<std::mutex> g(mu_);
    if(hit)++hits_; else ++misses_;
    sessionKeys_[sessionId].insert(h.contentKey);
    touchLocked(h.contentKey);
  }
  enforceSoftLimit();
  auto st=shared_.stats(h.contentKey);
  const size_t entries=shared_.entryCount();
  const bool changed = hit!=lastHitLog_ || entries!=lastLoggedEntries_;
  if(shouldLogCache(!hit || changed)){
    std::cout<<"[P1 TILE CACHE] "<<(hit?"HIT":"MISS")<<" key="<<h.contentKey
             <<" uploadCount="<<st.uploadCount<<" refCount="<<st.refCount<<" session="<<sessionId<<"\n";
    lastHitLog_=hit;
    lastLoggedEntries_=entries;
  }
  return h;
}

void TileContentCache::releaseSession(const std::string& sessionId){
  std::unordered_set<std::string> keys;
  {
    std::lock_guard<std::mutex> g(mu_);
    auto it=sessionKeys_.find(sessionId);
    if(it==sessionKeys_.end())return;
    keys=it->second;
    sessionKeys_.erase(it);
  }
  for(auto& k:keys)shared_.release(k, sessionId);
  enforceSoftLimit();
}

TileCacheStats TileContentCache::stats() const {
  std::lock_guard<std::mutex> g(mu_);
  TileCacheStats s;
  s.hits=hits_; s.misses=misses_; s.evictions=evictions_; s.holds=holds_;
  s.sharedEntries=shared_.entryCount();
  s.softLimit=softLimit_;
  for(auto& kv:sessionKeys_)s.residents+=kv.second.size();
  return s;
}

} // namespace cache
