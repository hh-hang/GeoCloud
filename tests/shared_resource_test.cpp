#include "../src/render/shared_scene_resources.h"
#include <cstdlib>
#include <iostream>
#include <stdexcept>

static void expect(bool v, const char* msg){ if(!v) throw std::runtime_error(msg); }

int main(){
  // Unit-level refcount/cache without requiring a real GLB path when missing.
  const char* env=std::getenv("GEOCLOUD_TEST_GLB");
  std::string path=env&&*env?env:"assets/demo/models/geo_demo.glb";
  try{
    SharedSceneResources scenes(1);
    auto a=scenes.loadOrGet("ds", path);
    auto b=scenes.loadOrGet("ds", path);
    expect(a.contentKey==b.contentKey, "keys must match");
    expect(a.root==b.root, "roots must match");
    scenes.acquire(a.contentKey, "A");
    scenes.acquire(a.contentKey, "B");
    auto st=scenes.stats(a.contentKey);
    expect(st.uploadCount==1, "uploadCount must be 1");
    expect(st.refCount==2, "refCount must be 2");
    scenes.release(a.contentKey, "A");
    st=scenes.stats(a.contentKey);
    expect(st.refCount==1, "refCount must be 1 after release A");
    expect(st.uploadCount==1, "uploadCount must stay 1");
    scenes.release(a.contentKey, "B");
    std::cout<<"shared_resource_test PASS\n";
    return 0;
  }catch(const std::exception& e){
    std::cerr<<"shared_resource_test FAIL: "<<e.what()<<"\n";
    return 1;
  }
}
