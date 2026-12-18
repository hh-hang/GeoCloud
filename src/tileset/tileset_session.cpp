#include "tileset_session.h"
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <vector>

namespace tileset {
namespace {

bool envFlag(const char* name, bool fallback){
  const char* v = std::getenv(name);
  if (!v || !*v) return fallback;
  std::string s(v);
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s == "1" || s == "true" || s == "yes" || s == "on";
}

int envInt(const char* name, int fallback){
  if (const char* v = std::getenv(name); v && *v) return std::stoi(v);
  return fallback;
}

double envDouble(const char* name, double fallback){
  if (const char* v = std::getenv(name); v && *v) return std::stod(v);
  return fallback;
}

std::vector<std::string> demandUrisFrom(const SelectResult& sel){
  std::vector<std::string> out;
  out.reserve(sel.demand.size());
  for (auto& d : sel.demand) {
    if (!d || d->contentUri.empty()) continue;
    auto name = std::filesystem::path(d->contentUri).filename().string();
    if (name == "empty.glb" || name == "empty.gltf") continue;
    out.push_back(d->contentUri);
  }
  return out;
}

} // namespace

TilesetSession TilesetSession::create(const std::string& tilesetJsonPath, cache::TileContentCache& cache,
                                      const std::string& sessionId, const ViewParams& view){
  LoadOptions opt;
  opt.maxNodes=5000;
  opt.maxExternalDepth=1;
  opt.expandExternal=true;
  TilesetSession s;
  s.tileset=loadTilesetJson(tilesetJsonPath, opt);
  s.cache=&cache;
  s.sessionId=sessionId;
  s.view=view;
  s.root=vsg::Group::create();
  std::cout<<"[P1 TILE SESSION] id="<<sessionId<<" nodes="<<s.tileset.nodeCount
           <<" eye=("<<view.eye.x<<","<<view.eye.y<<","<<view.eye.z<<")\n";
  return s;
}

size_t TilesetSession::refresh(){
  if(!cache)throw std::runtime_error("TilesetSession: no cache");
  auto sel=selectTiles(tileset, view, ready);
  std::vector<std::string> demandUris=demandUrisFrom(sel);

  // 阶段 D-3：沿运动幽灵眼点选择；独立 predict 预算。
  std::vector<std::string> predictUris;
  const bool predictOn=envFlag("GEOCLOUD_PREDICT_PRELOAD", false);
  const int predictBudget=predictOn?std::max(0, envInt("GEOCLOUD_PREDICT_BUDGET", 2)):0;
  const double predictMeters=envDouble("GEOCLOUD_PREDICT_METERS", 60.0);
  const double moveEps=envDouble("GEOCLOUD_TILE_MOVE_EPS", 2.0);
  if(predictOn&&predictBudget>0&&hasPredictEye){
    const double dx=view.eye.x-lastPredictEye.x;
    const double dy=view.eye.y-lastPredictEye.y;
    const double dz=view.eye.z-lastPredictEye.z;
    const double dist=std::sqrt(dx*dx+dy*dy+dz*dz);
    if(dist>=moveEps&&predictMeters>0){
      ViewParams ghost=view;
      const double inv=1.0/dist;
      ghost.eye.x=view.eye.x+dx*inv*predictMeters;
      ghost.eye.y=view.eye.y+dy*inv*predictMeters;
      ghost.eye.z=view.eye.z+dz*inv*predictMeters;
      auto ghostSel=selectTiles(tileset, ghost, ready);
      std::unordered_set<std::string> currentSet(demandUris.begin(), demandUris.end());
      for(const auto& u:demandUrisFrom(ghostSel)){
        if(ready.count(u)||currentSet.count(u))continue;
        predictUris.push_back(u);
      }
    }
  }
  lastPredictEye=view.eye;
  hasPredictEye=true;

  size_t sharedN=0, privateN=0, planN=0, predictPlanned=0;
  std::vector<std::string> toLoad;
  if(demandHub){
    if(demandHub->enabled()){
      demandHub->publish(sessionId, demandUris);
    }
    toLoad=demandHub->planLoads(sessionId, demandUris, ready, maxLoadsPerRefresh, predictUris, predictBudget);
    planN=toLoad.size();
    if(demandHub->enabled()){
      sharedN=demandHub->lastShared();
      privateN=demandHub->lastPrivate();
    }
    if(predictOn) predictPlanned=demandHub->lastPredict();
  }else{
    std::unordered_set<std::string> planned;
    for(const auto& u:demandUris){
      if(ready.count(u)||!planned.insert(u).second)continue;
      toLoad.push_back(u);
      if(static_cast<int>(toLoad.size())>=maxLoadsPerRefresh)break;
    }
    if(predictBudget>0){
      int added=0;
      for(const auto& u:predictUris){
        if(ready.count(u)||!planned.insert(u).second)continue;
        toLoad.push_back(u);
        if(++added>=predictBudget)break;
      }
      predictPlanned=static_cast<size_t>(added);
    }
    planN=toLoad.size();
  }

  for(const auto& uri:toLoad){
    if(ready.count(uri))continue;
    try{
      auto h=cache->loadOrGet(datasetId, uri, sessionId);
      ready.insert(uri);
      mounted[uri]=h;
    }catch(const std::exception& e){
      std::cout<<"[P1 TILE LOAD SKIP] session="<<sessionId<<" path="<<uri<<" err="<<e.what()<<"\n";
    }
  }
  // 从就绪 tile 的当前选择重建可见组。
  sel=selectTiles(tileset, view, ready);
  root->children.clear();
  size_t shown=0;
  for(auto& v:sel.visible){
    if(!v||v->contentUri.empty())continue;
    auto it=mounted.find(v->contentUri);
    if(it==mounted.end()){
      try{
        auto h=cache->loadOrGet(datasetId, v->contentUri, sessionId);
        mounted[v->contentUri]=h;
        it=mounted.find(v->contentUri);
      }catch(...){ continue; }
    }
    if(it->second.root){ root->addChild(it->second.root); ++shown; }
  }

  const int logMs=envInt("GEOCLOUD_TILE_LOG_MS", 2000);
  const auto now=std::chrono::steady_clock::now();
  const bool periodElapsed=logMs<=0 || lastTileLogTime.time_since_epoch().count()==0 ||
    now-lastTileLogTime>=std::chrono::milliseconds(logMs);
  const bool changed=sel.demand.size()!=lastLoggedDemand || mounted.size()!=lastLoggedMounted ||
    planN!=lastLoggedPlan || predictPlanned!=lastLoggedPredict || sharedN!=lastLoggedShared;
  const bool interesting=sharedN>0 || predictPlanned>0;
  lastVerboseLog = (logMs==0) || periodElapsed || changed || interesting;
  if(lastVerboseLog){
    std::cout<<"[P1 TILE SELECT] session="<<sessionId<<" visited="<<sel.visited
             <<" demand="<<sel.demand.size()<<" visibleReady="<<sel.visible.size()
             <<" eye=("<<view.eye.x<<","<<view.eye.y<<","<<view.eye.z<<")\n";
    if(demandHub&&demandHub->enabled()){
      std::cout<<"[DEMAND MERGE] session="<<sessionId
               <<" shared="<<sharedN
               <<" private="<<privateN
               <<" plan="<<planN
               <<" sharedPlans="<<demandHub->sharedHitPlans()<<"\n";
    }
    if(predictOn){
      std::cout<<"[PREDICT PRELOAD] session="<<sessionId
               <<" predict="<<predictUris.size()
               <<" planned="<<predictPlanned
               <<" meters="<<predictMeters
               <<" budget="<<predictBudget<<"\n";
    }
    std::cout<<"[P1 TILE MOUNT] session="<<sessionId<<" children="<<shown
             <<" ready="<<ready.size()<<" mountedKeys="<<mounted.size()<<"\n";
    if(periodElapsed && logMs>0){
      std::cout<<"[TILE LOG] session="<<sessionId
               <<" demand="<<sel.demand.size()
               <<" mounted="<<mounted.size()
               <<" plan="<<planN
               <<" predictPlanned="<<predictPlanned
               <<" shared="<<sharedN<<"\n";
    }
    lastTileLogTime=now;
    lastLoggedDemand=sel.demand.size();
    lastLoggedMounted=mounted.size();
    lastLoggedPlan=planN;
    lastLoggedPredict=predictPlanned;
    lastLoggedShared=sharedN;
  }
  return sel.demand.size();
}

} // namespace tileset
