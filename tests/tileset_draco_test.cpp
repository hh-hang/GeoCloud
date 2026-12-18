#include "../src/tileset/draco_glb.h"
#include <filesystem>
#include <iostream>
#include <cstdlib>

namespace fs=std::filesystem;
static int fails=0;
#define CHECK(cond) do{ if(!(cond)){ std::cerr<<"FAIL "<<__FILE__<<":"<<__LINE__<<" "#cond<<"\n"; ++fails; } }while(0)

int main(){
  const char* op=std::getenv("GEO97_OPERATOR_TILESET");
  fs::path glb;
  if(op&&*op){
    glb=fs::path(op).parent_path()/"top"/"0-1203-21.glb";
  }
  if(glb.empty()||!fs::exists(glb)){
    std::cout<<"[TEST] skip: set GEO97_OPERATOR_TILESET to operator tileset.json\n";
    return 0;
  }
  CHECK(tileset::glbMentionsDraco(glb.string()));
  fs::path out=fs::temp_directory_path()/"tileset_draco_test.glb";
  tileset::expandDracoGlb(glb.string(), out.string());
  CHECK(fs::exists(out));
  CHECK(!tileset::glbMentionsDraco(out.string()));
  CHECK(fs::file_size(out)>1000);
  std::cout<<"[TEST] expanded "<<glb<<" -> "<<out<<" bytes="<<fs::file_size(out)<<"\n";
  if(fails){ std::cerr<<"[tileset_draco_test] FAILED "<<fails<<"\n"; return 1; }
  std::cout<<"[tileset_draco_test] PASS\n";
  return 0;
}
