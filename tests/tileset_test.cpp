#include "../src/tileset/tileset_json.h"
#include "../src/tileset/sse_selector.h"
#include "../src/cache/tile_content_cache.h"
#include "../src/render/shared_scene_resources.h"
#include <filesystem>
#include <iostream>
#include <cstdlib>
#include <unordered_set>

namespace fs=std::filesystem;

static int fails=0;
#define CHECK(cond) do{ if(!(cond)){ std::cerr<<"FAIL "<<__FILE__<<":"<<__LINE__<<" "#cond<<"\n"; ++fails; } }while(0)

int main(){
  const char* envRoot=std::getenv("GEO97_FIXTURE");
  fs::path fixture=envRoot?fs::path(envRoot)
    :fs::path(GEOCLOUD_TILESET_FIXTURE);
  std::cout<<"[TEST] fixture="<<fixture<<"\n";
  CHECK(fs::exists(fixture));

  auto ts=tileset::loadTilesetJson(fixture.string(), {});
  CHECK(ts.root!=nullptr);
  CHECK(ts.nodeCount==3);
  CHECK(!ts.root->contentUri.empty());
  CHECK(ts.root->children.size()==2);
  CHECK(fs::exists(ts.root->contentUri));
  CHECK(fs::exists(ts.root->children[0]->contentUri));
  CHECK(fs::exists(ts.root->children[1]->contentUri));
  CHECK(ts.root->geometricError==50.0);
  CHECK(ts.root->children[0]->geometricError==5.0);
  std::cout<<"[TEST] fixture parse OK nodes="<<ts.nodeCount<<"\n";

  // Coarse SSE: far eye / high threshold → root only.
  tileset::ViewParams far;
  far.eye={0,0,500};
  far.forward={0,0,-1};
  far.heightPx=720;
  far.widthPx=1280;
  far.vfovDeg=60;
  far.sseThreshold=1000;
  std::unordered_set<std::string> ready={ts.root->contentUri};
  auto coarse=tileset::selectTiles(ts, far, ready);
  CHECK(coarse.visible.size()==1);
  CHECK(coarse.visible[0]->contentUri==ts.root->contentUri);
  std::cout<<"[TEST] coarse select visible=1 (root)\n";

  // Fine SSE with only parent ready → REPLACE parent hold while demanding children.
  tileset::ViewParams nearV=far;
  nearV.eye={0,0,30};
  nearV.sseThreshold=1;
  auto hold=tileset::selectTiles(ts, nearV, ready);
  CHECK(!hold.demand.empty());
  bool demandedChild=false;
  for(auto& d:hold.demand)if(d->contentUri==ts.root->children[0]->contentUri||d->contentUri==ts.root->children[1]->contentUri)demandedChild=true;
  CHECK(demandedChild);
  CHECK(hold.visible.size()==1);
  CHECK(hold.visible[0]->contentUri==ts.root->contentUri);
  std::cout<<"[TEST] REPLACE parent-hold OK demand="<<hold.demand.size()<<"\n";

  // Fine SSE with children ready → children visible.
  ready.insert(ts.root->children[0]->contentUri);
  ready.insert(ts.root->children[1]->contentUri);
  auto fine=tileset::selectTiles(ts, nearV, ready);
  CHECK(fine.visible.size()==2);
  std::cout<<"[TEST] fine select visible=2 (children)\n";

  // Eye-local interest: near left child center only → right child culled.
  tileset::ViewParams left=nearV;
  left.eye={-25,-40,5};
  left.forward={0,1,0};
  left.widthPx=720;
  left.vfovDeg=45;
  left.maxInterestDistance=80;
  auto leftSel=tileset::selectTiles(ts, left, ready);
  CHECK(!leftSel.visible.empty());
  bool sawRight=false, sawLeft=false;
  for(auto& v:leftSel.visible){
    if(v->contentUri==ts.root->children[0]->contentUri)sawLeft=true;
    if(v->contentUri==ts.root->children[1]->contentUri)sawRight=true;
  }
  CHECK(sawLeft);
  CHECK(!sawRight);
  std::cout<<"[TEST] frustum cull OK visible="<<leftSel.visible.size()<<" (left only)\n";

  // LRU/retire: load 3 unique fixture GLBs with softLimit=2, then release + trigger eviction.
  {
    _putenv_s("GEOCLOUD_TILE_SOFT_LIMIT", "2");
    SharedSceneResources shared(1);
    cache::TileContentCache cache(shared, 1, 2);
    const auto rootPath=ts.root->contentUri;
    auto hRoot=cache.loadOrGet("fixture-root", rootPath, "A");
    auto hA=cache.loadOrGet("fixture-a", rootPath, "A");
    auto hB=cache.loadOrGet("fixture-b", rootPath, "A");
    CHECK(shared.entryCount()==3);
    // While all three are referenced, softLimit=2 must hold (no idle victim).
    CHECK(cache.stats().holds>=1);
    cache.releaseSession("A");
    auto hRoot2=cache.loadOrGet("fixture-root", rootPath, "B");
    const auto lruStats=cache.stats();
    CHECK(lruStats.evictions>=1);
    CHECK(lruStats.holds>=1);
    CHECK(lruStats.softLimit==2);
    CHECK(shared.entryCount()<=2);
    CHECK(!hRoot.contentKey.empty() && !hA.contentKey.empty() && !hB.contentKey.empty() && !hRoot2.contentKey.empty());
    std::cout<<"[TEST] LRU retire OK evictions="<<lruStats.evictions
             <<" holds="<<lruStats.holds<<" sharedEntries="<<lruStats.sharedEntries<<"\n";
    cache.releaseSession("B");
  }

  const char* op=std::getenv("GEO97_OPERATOR_TILESET");
  if(op&&*op){
    fs::path opPath=op;
    if(!fs::exists(opPath)){
      std::cout<<"[TEST] operator tileset NOT FOUND: "<<opPath<<"\n";
    }else{
      tileset::LoadOptions opt;
      opt.maxNodes=5000;
      opt.maxExternalDepth=1;
      opt.expandExternal=true;
      auto real=tileset::loadTilesetJson(opPath.string(), opt);
      CHECK(real.root!=nullptr);
      CHECK(real.hasRootTransform);
      CHECK(real.nodeCount>3);
      std::cout<<"[TEST] operator root+1 external OK nodes="<<real.nodeCount
               <<" rootTransform="<<(real.hasRootTransform?"yes":"no")<<"\n";
    }
  }else{
    std::cout<<"[TEST] GEO97_OPERATOR_TILESET unset (skip operator)\n";
  }

  if(fails){ std::cerr<<"[tileset_test] FAILED "<<fails<<"\n"; return 1; }
  std::cout<<"[tileset_test] PASS\n";
  return 0;
}
