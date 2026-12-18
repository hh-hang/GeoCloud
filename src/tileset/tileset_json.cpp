#include "tileset_json.h"
#include <cctype>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace tileset {
namespace fs=std::filesystem;
using Json=nlohmann::json;

namespace {

std::string normPath(const fs::path& p){
  return fs::weakly_canonical(p).string();
}

std::string resolveUri(const fs::path& baseDir, const std::string& uri){
  if(uri.empty())return {};
  fs::path u(uri);
  if(u.is_absolute())return normPath(u);
  return normPath(baseDir/u);
}

bool isJsonUri(const std::string& uri){
  auto e=fs::path(uri).extension().string();
  for(auto& c:e)c=static_cast<char>(tolower(c));
  return e==".json";
}

BoundingBox parseBox(const Json& j){
  BoundingBox b;
  if(!j.contains("boundingVolume"))return b;
  const auto& bv=j.at("boundingVolume");
  if(!bv.contains("box")||!bv.at("box").is_array()||bv.at("box").size()!=12)return b;
  for(int i=0;i<12;++i)b.box[i]=bv.at("box").at(i).get<double>();
  b.valid=true;
  return b;
}

Refine parseRefine(const Json& j, Refine inherit){
  if(!j.contains("refine"))return inherit;
  auto s=j.at("refine").get<std::string>();
  if(s=="ADD"||s=="add")return Refine::Add;
  return Refine::Replace;
}

std::shared_ptr<TileNode> parseNode(const Json& j, const fs::path& baseDir, Refine inherit,
                                   int& nodeCount, int maxNodes, int externalDepth, int maxExternal,
                                   bool expandExternal, const std::shared_ptr<TileNode>& parent);

std::shared_ptr<TileNode> loadExternal(const std::string& absJson, Refine inherit, int& nodeCount,
                                       int maxNodes, int externalDepth, int maxExternal, bool expandExternal,
                                       const std::shared_ptr<TileNode>& parent){
  std::ifstream in(absJson, std::ios::binary);
  if(!in)throw std::runtime_error("Cannot open external tileset: "+absJson);
  Json doc; in>>doc;
  fs::path dir=fs::path(absJson).parent_path();
  if(!doc.contains("root"))throw std::runtime_error("External tileset missing root: "+absJson);
  Refine r=doc.contains("refine")?parseRefine(doc, inherit):inherit;
  return parseNode(doc.at("root"), dir, r, nodeCount, maxNodes, externalDepth+1, maxExternal, expandExternal, parent);
}

std::shared_ptr<TileNode> parseNode(const Json& j, const fs::path& baseDir, Refine inherit,
                                   int& nodeCount, int maxNodes, int externalDepth, int maxExternal,
                                   bool expandExternal, const std::shared_ptr<TileNode>& parent){
  if(nodeCount>=maxNodes)throw std::runtime_error("tileset node cap exceeded");
  auto n=std::make_shared<TileNode>();
  n->parent=parent;
  n->bv=parseBox(j);
  n->geometricError=j.value("geometricError", 0.0);
  n->refine=parseRefine(j, inherit);
  ++nodeCount;

  if(j.contains("content")&&j.at("content").contains("uri")){
    auto uri=j.at("content").at("uri").get<std::string>();
    auto abs=resolveUri(baseDir, uri);
    n->id=abs;
    if(isJsonUri(abs)){
      n->externalTilesetUri=abs;
      // 仅在深度预算内展开嵌套 tileset.json；否则留桩。
      if(expandExternal && externalDepth<maxExternal){
        auto ext=loadExternal(abs, n->refine, nodeCount, maxNodes, externalDepth, maxExternal, expandExternal, n);
        n->children.push_back(ext);
      }
    }else{
      n->contentUri=abs;
    }
  }else{
    n->id=baseDir.string()+"#anon-"+std::to_string(nodeCount);
  }

  if(j.contains("children")&&j.at("children").is_array()){
    for(const auto& c:j.at("children")){
      n->children.push_back(parseNode(c, baseDir, n->refine, nodeCount, maxNodes, externalDepth, maxExternal, expandExternal, n));
    }
  }
  return n;
}

} // namespace

Tileset loadTilesetJson(const std::string& tilesetJsonPath, const LoadOptions& opt){
  fs::path path=fs::absolute(tilesetJsonPath);
  if(!fs::exists(path))throw std::runtime_error("tileset.json not found: "+path.string());
  std::ifstream in(path, std::ios::binary);
  if(!in)throw std::runtime_error("Cannot open tileset.json: "+path.string());
  Json doc; in>>doc;
  if(!doc.contains("root"))throw std::runtime_error("tileset missing root");

  Tileset ts;
  ts.rootPath=normPath(path);
  fs::path base=path.parent_path();
  Refine inherit=doc.contains("refine")?parseRefine(doc, Refine::Replace):Refine::Replace;
  if(doc.contains("root")&&doc.at("root").contains("transform")&&doc.at("root").at("transform").is_array()
     &&doc.at("root").at("transform").size()==16){
    for(int i=0;i<16;++i)ts.rootTransform[i]=doc.at("root").at("transform").at(i).get<double>();
    ts.hasRootTransform=true;
  }
  int nodes=0;
  ts.root=parseNode(doc.at("root"), base, inherit, nodes, opt.maxNodes, 0, opt.maxExternalDepth, opt.expandExternal, {});
  ts.nodeCount=nodes;
  return ts;
}

} // namespace tileset
