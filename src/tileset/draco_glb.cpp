#include "draco_glb.h"
#include <draco/compression/decode.h>
#include <draco/mesh/mesh.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace tileset {
namespace fs=std::filesystem;
using Json=nlohmann::json;

namespace {

std::vector<uint8_t> slurp(const std::string& path){
  std::ifstream in(path, std::ios::binary);
  if(!in)throw std::runtime_error("Cannot open GLB: "+path);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void writeGlb(const std::string& path, const Json& js, const std::vector<uint8_t>& bin){
  std::string json=js.dump();
  while(json.size()%4)json.push_back(' ');
  std::vector<uint8_t> binPad=bin;
  while(binPad.size()%4)binPad.push_back(0);
  const uint32_t jsonLen=static_cast<uint32_t>(json.size());
  const uint32_t binLen=static_cast<uint32_t>(binPad.size());
  const uint32_t total=12+8+jsonLen+8+binLen;
  std::ofstream out(path, std::ios::binary|std::ios::trunc);
  if(!out)throw std::runtime_error("Cannot write GLB: "+path);
  auto put32=[&](uint32_t v){ out.write(reinterpret_cast<const char*>(&v),4); };
  out.write("glTF",4);
  put32(2);
  put32(total);
  put32(jsonLen);
  put32(0x4E4F534A); // JSON
  out.write(json.data(), jsonLen);
  put32(binLen);
  put32(0x004E4942); // BIN
  if(binLen)out.write(reinterpret_cast<const char*>(binPad.data()), binLen);
}

int addView(Json& doc, std::vector<uint8_t>& bin, const void* data, size_t bytes, int target=-1){
  const uint32_t off=static_cast<uint32_t>(bin.size());
  const auto* p=static_cast<const uint8_t*>(data);
  bin.insert(bin.end(), p, p+bytes);
  while(bin.size()%4)bin.push_back(0);
  Json view={{"buffer",0},{"byteOffset",off},{"byteLength",static_cast<uint32_t>(bytes)}};
  if(target>=0)view["target"]=target;
  doc["bufferViews"].push_back(view);
  return static_cast<int>(doc["bufferViews"].size())-1;
}

int addAccessor(Json& doc, int view, int count, const char* type, int componentType,
                const std::vector<double>& mn, const std::vector<double>& mx){
  Json acc={{"bufferView",view},{"componentType",componentType},{"count",count},{"type",type}};
  if(!mn.empty())acc["min"]=mn;
  if(!mx.empty())acc["max"]=mx;
  doc["accessors"].push_back(acc);
  return static_cast<int>(doc["accessors"].size())-1;
}

void decodePrimitive(Json& prim, const uint8_t* oldBin, const Json& oldDoc, Json& doc, std::vector<uint8_t>& newBin){
  if(!prim.contains("extensions")||!prim["extensions"].contains("KHR_draco_mesh_compression"))return;
  const auto& dx=prim["extensions"]["KHR_draco_mesh_compression"];
  const int bv=dx.at("bufferView").get<int>();
  const auto& view=oldDoc.at("bufferViews").at(bv);
  const size_t off=view.value("byteOffset",0);
  const size_t len=view.at("byteLength").get<size_t>();
  draco::DecoderBuffer dbuf;
  dbuf.Init(reinterpret_cast<const char*>(oldBin+off), len);
  draco::Decoder decoder;
  auto statusOr=decoder.DecodeMeshFromBuffer(&dbuf);
  if(!statusOr.ok())throw std::runtime_error(std::string("Draco decode failed: ")+statusOr.status().error_msg());
  std::unique_ptr<draco::Mesh> mesh=std::move(statusOr).value();

  const auto& idMap=dx.at("attributes");
  auto fetchAttr=[&](const char* semantic)->const draco::PointAttribute*{
    if(!idMap.contains(semantic))return nullptr;
    return mesh->GetAttributeByUniqueId(idMap.at(semantic).get<uint32_t>());
  };

  const int nPoints=mesh->num_points();
  const int nFaces=mesh->num_faces();
  Json newAttrs=Json::object();

  if(auto* pos=fetchAttr("POSITION")){
    std::vector<float> data(static_cast<size_t>(nPoints)*3);
    std::vector<double> mn(3,1e300), mx(3,-1e300);
    for(draco::PointIndex i(0);i<nPoints;++i){
      float v[3];
      pos->ConvertValue<float,3>(pos->mapped_index(i),v);
      for(int k=0;k<3;++k){
        data[i.value()*3+k]=v[k];
        mn[k]=std::min(mn[k],(double)v[k]);
        mx[k]=std::max(mx[k],(double)v[k]);
      }
    }
    int viewIdx=addView(doc,newBin,data.data(),data.size()*sizeof(float),34962);
    newAttrs["POSITION"]=addAccessor(doc,viewIdx,nPoints,"VEC3",5126,mn,mx);
  }
  if(auto* nrm=fetchAttr("NORMAL")){
    std::vector<float> data(static_cast<size_t>(nPoints)*3);
    for(draco::PointIndex i(0);i<nPoints;++i)
      nrm->ConvertValue<float,3>(nrm->mapped_index(i),&data[i.value()*3]);
    int viewIdx=addView(doc,newBin,data.data(),data.size()*sizeof(float),34962);
    newAttrs["NORMAL"]=addAccessor(doc,viewIdx,nPoints,"VEC3",5126,{},{});
  }
  if(auto* uv=fetchAttr("TEXCOORD_0")){
    std::vector<float> data(static_cast<size_t>(nPoints)*2);
    for(draco::PointIndex i(0);i<nPoints;++i)
      uv->ConvertValue<float,2>(uv->mapped_index(i),&data[i.value()*2]);
    int viewIdx=addView(doc,newBin,data.data(),data.size()*sizeof(float),34962);
    newAttrs["TEXCOORD_0"]=addAccessor(doc,viewIdx,nPoints,"VEC2",5126,{},{});
  }

  std::vector<uint32_t> indices(static_cast<size_t>(nFaces)*3);
  for(draco::FaceIndex f(0);f<nFaces;++f){
    const auto& face=mesh->face(f);
    indices[f.value()*3+0]=face[0].value();
    indices[f.value()*3+1]=face[1].value();
    indices[f.value()*3+2]=face[2].value();
  }
  int iview=addView(doc,newBin,indices.data(),indices.size()*sizeof(uint32_t),34963);
  prim["indices"]=addAccessor(doc,iview,nFaces*3,"SCALAR",5125,{},{});
  prim["attributes"]=newAttrs;
  prim.erase("extensions");
}

} // namespace

bool glbMentionsDraco(const std::string& glbPath){
  auto bytes=slurp(glbPath);
  if(bytes.size()<20||std::memcmp(bytes.data(),"glTF",4)!=0)return false;
  uint32_t jsonLen=0; std::memcpy(&jsonLen,bytes.data()+12,4);
  if(20+jsonLen>bytes.size())return false;
  std::string json(reinterpret_cast<const char*>(bytes.data()+20), jsonLen);
  return json.find("KHR_draco_mesh_compression")!=std::string::npos;
}

std::string expandDracoGlb(const std::string& glbPath, const std::string& outPath){
  auto bytes=slurp(glbPath);
  if(bytes.size()<20||std::memcmp(bytes.data(),"glTF",4)!=0)
    throw std::runtime_error("Not a GLB: "+glbPath);
  uint32_t jsonLen=0; std::memcpy(&jsonLen,bytes.data()+12,4);
  if(20u+jsonLen+8u>bytes.size())throw std::runtime_error("Truncated GLB JSON: "+glbPath);
  Json doc=Json::parse(std::string(reinterpret_cast<const char*>(bytes.data()+20), jsonLen));
  uint32_t binLen=0; std::memcpy(&binLen, bytes.data()+20+jsonLen, 4);
  const uint8_t* oldBin=bytes.data()+20+jsonLen+8;
  if(20u+jsonLen+8u+binLen>bytes.size())throw std::runtime_error("Truncated GLB BIN: "+glbPath);

  if(!glbMentionsDraco(glbPath)){
    fs::copy_file(glbPath, outPath, fs::copy_options::overwrite_existing);
    return outPath;
  }

  std::vector<uint8_t> newBin;
  Json newDoc=doc;
  // 按序复制原 bufferViews 保留 images 等，再追加解码后的网格数据。
  newDoc["bufferViews"]=Json::array();
  newDoc["accessors"]=Json::array();
  // 重映射：将全部旧 bufferView 拷入 newBin；重建引用它们的 accessor。
  std::vector<int> viewRemap;
  if(doc.contains("bufferViews")){
    for(const auto& v:doc.at("bufferViews")){
      size_t off=v.value("byteOffset",0);
      size_t len=v.at("byteLength").get<size_t>();
      int target=v.value("target",-1);
      int ni=addView(newDoc,newBin, oldBin+off, len, target);
      viewRemap.push_back(ni);
    }
  }
  // 重建指向重映射视图的 accessor（非 draco 网格属性仍可用）。
  std::vector<int> accessorRemap;
  if(doc.contains("accessors")){
    for(const auto& a:doc.at("accessors")){
      Json na=a;
      if(a.contains("bufferView")){
        int ov=a.at("bufferView").get<int>();
        if(ov>=0&&ov<(int)viewRemap.size())na["bufferView"]=viewRemap[ov];
      }
      newDoc["accessors"].push_back(na);
      accessorRemap.push_back(static_cast<int>(newDoc["accessors"].size())-1);
    }
  }else{
    newDoc["accessors"]=Json::array();
  }

  // 重映射 mesh primitive 的 accessor 索引，再就地解码 Draco。
  if(newDoc.contains("meshes")){
    for(auto& mesh:newDoc.at("meshes")){
      if(!mesh.contains("primitives"))continue;
      for(auto& prim:mesh.at("primitives")){
        if(prim.contains("indices")){
          int oi=prim.at("indices").get<int>();
          if(oi>=0&&oi<(int)accessorRemap.size())prim["indices"]=accessorRemap[oi];
        }
        if(prim.contains("attributes")){
          for(auto it=prim["attributes"].begin();it!=prim["attributes"].end();++it){
            int oi=it.value().get<int>();
            if(oi>=0&&oi<(int)accessorRemap.size())it.value()=accessorRemap[oi];
          }
        }
        if(prim.contains("extensions")&&prim["extensions"].contains("KHR_draco_mesh_compression")){
          decodePrimitive(prim, oldBin, doc, newDoc, newBin);
        }
      }
    }
  }

  // 去掉 compression + unlit 要求，使 vsgXchange 无需这些扩展即可加载。
  auto stripExt=[&](const char* key){
    if(!newDoc.contains(key))return;
    Json nu=Json::array();
    for(auto& e:newDoc[key]){
      const auto s=e.get<std::string>();
      if(s=="KHR_draco_mesh_compression"||s=="KHR_materials_unlit")continue;
      nu.push_back(e);
    }
    if(nu.empty())newDoc.erase(key); else newDoc[key]=nu;
  };
  stripExt("extensionsUsed");
  stripExt("extensionsRequired");
  if(newDoc.contains("materials")){
    for(auto& m:newDoc["materials"]){
      if(m.contains("extensions"))m.erase("extensions");
    }
  }
  newDoc["buffers"]=Json::array({Json{{"byteLength",newBin.size()}}});

  fs::create_directories(fs::path(outPath).parent_path());
  writeGlb(outPath, newDoc, newBin);
  std::cout<<"[P1 DRACO] expanded "<<glbPath<<" -> "<<outPath<<" bytes="<<newBin.size()<<"\n";
  return outPath;
}

std::string expandDracoGlbCached(const std::string& glbPath){
  fs::path in=fs::absolute(glbPath);
  // 在 ASCII 临时路径写缓存 — 非 ASCII 文件系统路径可能导致 vsgXchange 失败。
  auto hash=std::hash<std::string>{}(in.string());
  fs::path out=fs::temp_directory_path()/"tileset_undraco"/ (std::to_string(hash)+".v2.glb");
  if(fs::exists(out)){
    const auto tin=fs::last_write_time(in);
    const auto tout=fs::last_write_time(out);
    if(tout>=tin && !glbMentionsDraco(out.string()))return out.string();
  }
  fs::create_directories(out.parent_path());
  return expandDracoGlb(in.string(), out.string());
}

} // namespace tileset
