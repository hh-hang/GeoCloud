#pragma once
#include "../imagery/imagery_engine.h"
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace geo {

using Json = nlohmann::json;

// {"type":"geo-layer","operation":"setOpacity","index":0,"opacity":0.5}
// {"type":"geo-layer","operation":"move","from":0,"to":1}
// {"type":"geo-layer","operation":"list"}  → reply geo-layer-catalog
inline bool applyGeoLayerJson(const Json& j, imagery::ImageryEngine& eng, std::string& err){
  if (j.value("type", "") != "geo-layer") { err = "not-geo-layer"; return false; }
  const auto op = j.value("operation", "");
  try {
    if (op == "list") {
      err = "use-build-catalog"; // list 经 buildGeoLayerCatalog 处理
      return false;
    }
    if (op == "setOpacity") {
      const size_t index = j.at("index").get<size_t>();
      const float opacity = j.at("opacity").get<float>();
      if (!eng.setOpacity(index, opacity)) { err = "bad-index"; return false; }
      return true;
    }
    if (op == "move") {
      const size_t from = j.at("from").get<size_t>();
      const size_t to = j.at("to").get<size_t>();
      if (!eng.moveLayer(from, to)) { err = "bad-index"; return false; }
      return true;
    }
    err = "unknown-operation";
    return false;
  } catch (const std::exception& e) {
    err = e.what();
    return false;
  }
}

struct LayerCatalogOptions {
  bool tilesetFused = false;
  bool vectorFused = false;
  std::string tilesetPath;
  std::string vectorPath;
  std::string vectorId = "vector";
  std::string vectorDatasetId;
  bool vectorVisible = true;
};

// 构建会话图层目录。
inline Json buildGeoLayerCatalog(const imagery::ImageryEngine* eng,
                                 const LayerCatalogOptions& opt = {}){
  Json layers = Json::array();
  if (eng) {
    const auto& L = eng->layers();
    for (size_t i = 0; i < L.size(); ++i) {
      const std::string id = L[i].provider ? L[i].provider->datasetId() : ("imagery-" + std::to_string(i));
      layers.push_back({
        {"index", i},
        {"id", id},
        {"name", id},
        {"kind", "imagery"},
        {"opacity", L[i].opacity},
        {"visible", true}
      });
    }
  }
  if (opt.tilesetFused) {
    layers.push_back({
      {"index", nullptr},
      {"id", "tileset"},
      {"name", opt.tilesetPath.empty() ? "tileset" : opt.tilesetPath},
      {"kind", "tileset"},
      {"opacity", 1.0},
      {"visible", true}
    });
  }
  if (opt.vectorFused) {
    Json layer{
      {"index", nullptr},
      {"id", opt.vectorId},
      {"name", opt.vectorPath.empty() ? opt.vectorId : opt.vectorPath},
      {"kind", "vector"},
      {"opacity", 1.0},
      {"visible", opt.vectorVisible}
    };
    if (!opt.vectorDatasetId.empty()) layer["datasetId"] = opt.vectorDatasetId;
    layers.push_back(std::move(layer));
  }
  return {
    {"type", "geo-layer-catalog"},
    {"layers", std::move(layers)},
    {"imageryCount", eng ? static_cast<int>(eng->providerCount()) : 0}
  };
}

} // namespace geo
