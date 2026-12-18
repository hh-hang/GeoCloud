#pragma once
#include <string>
#include <unordered_map>
#include <vector>

namespace geocloud {

struct DatasetRef {
  std::string id;
  std::string kind;
};

class DatasetRegistry {
public:
  void registerDataset(const DatasetRef& d) { byId_[d.id] = d; }
  bool contains(const std::string& id) const { return byId_.count(id) != 0; }
  std::vector<DatasetRef> list() const {
    std::vector<DatasetRef> out;
    for (const auto& kv : byId_) out.push_back(kv.second);
    return out;
  }
  void seedDemo() {
    registerDataset({"demo-glb", "model"});
    registerDataset({"demo-dem", "terrain"});
    registerDataset({"demo-imagery", "imagery"});
    registerDataset({"demo-tileset", "tileset"});
    registerDataset({"demo-vector", "vector"});
  }

private:
  std::unordered_map<std::string, DatasetRef> byId_;
};

} // namespace geocloud
