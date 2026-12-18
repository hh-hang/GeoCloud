#pragma once
#include "quantized_mesh.h"
#include <cmath>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

namespace terrain {

// 单瓦片/本地 QM 地形提供者（layer.json 范围 + .terrain 文件）。
// 非全球 TMS 拉取器 — 本切片仅离线夹具/本地包。
class QuantizedMeshProvider final : public TerrainProvider {
public:
  QuantizedMeshProvider(std::string datasetId, QuantizedMeshTile tile)
    : id_(std::move(datasetId)), tile_(std::move(tile)) {}

  static QuantizedMeshProvider loadLocalPack(const std::string& rootDir,
                                             const std::string& datasetId = "qm-local"){
    // 最简 layer.json：{"bounds":[w,s,e,n], "tiles":["{z}/{x}/{y}.terrain"]}
    // 可选 "available":[[{"startX":0,...}]]
    const std::string layerPath = rootDir + "/layer.json";
    std::ifstream in(layerPath);
    if (!in) throw std::runtime_error("QuantizedMeshProvider: missing " + layerPath);
    std::stringstream ss; ss << in.rdbuf();
    const std::string json = ss.str();
    LonLatBounds b = parseBounds(json);
    // 本地单瓦片包优先显式 0/0/0。
    const std::string tilePath = rootDir + "/0/0/0.terrain";
    auto tile = loadQuantizedMeshFile(tilePath, b);
    tile.level = 0; tile.x = 0; tile.y = 0;
    return QuantizedMeshProvider(datasetId, std::move(tile));
  }

  std::string datasetId() const override { return id_; }
  LonLatBounds bounds() const override { return tile_.bounds; }
  const QuantizedMeshTile& tile() const { return tile_; }

  HeightQueryResult sampleHeight(double lonDeg, double latDeg) const override {
    HeightQueryResult r;
    r.datasetId = id_;
    r.vertical = geo::VerticalDatum::Ellipsoidal;
    r.source = HeightSourceKind::QuantizedMesh;
    r.resolutionM = approxCellMeters(latDeg);
    if (!tile_.bounds.contains(lonDeg, latDeg)) {
      r.status = HeightStatus::OutOfBounds;
      return r;
    }
    double h = 0;
    if (!sampleQuantizedMeshHeight(tile_, lonDeg, latDeg, h)) {
      r.status = HeightStatus::NoData;
      return r;
    }
    r.heightM = h;
    r.status = HeightStatus::Ok;
    return r;
  }

  TerrainResolutionInfo queryResolution(double lonDeg, double latDeg) const override {
    TerrainResolutionInfo info;
    info.datasetId = id_;
    if (!tile_.bounds.contains(lonDeg, latDeg)) return info;
    info.ok = true;
    // 由顶点数粗估间距。
    const double n = std::sqrt(static_cast<double>(std::max<size_t>(tile_.vertexCount(), 1)));
    info.cellSizeLonDeg = (tile_.bounds.eastDeg - tile_.bounds.westDeg) / std::max(1.0, n - 1.0);
    info.cellSizeLatDeg = (tile_.bounds.northDeg - tile_.bounds.southDeg) / std::max(1.0, n - 1.0);
    info.approxMeters = approxCellMeters(latDeg);
    return info;
  }

private:
  static LonLatBounds parseBounds(const std::string& json){
    // 简易提取："bounds":[w,s,e,n]
    const auto key = json.find("\"bounds\"");
    if (key == std::string::npos) throw std::runtime_error("layer.json missing bounds");
    const auto lb = json.find('[', key);
    const auto rb = json.find(']', lb);
    if (lb == std::string::npos || rb == std::string::npos)
      throw std::runtime_error("layer.json bounds malformed");
    std::stringstream ss(json.substr(lb + 1, rb - lb - 1));
    LonLatBounds b{};
    char comma = 0;
    ss >> b.westDeg >> comma >> b.southDeg >> comma >> b.eastDeg >> comma >> b.northDeg;
    if (!b.valid()) throw std::runtime_error("layer.json bounds invalid");
    return b;
  }

  double approxCellMeters(double latDeg) const {
    const double lat = latDeg * 0.017453292519943295769;
    const double mPerDegLat = 111132.92;
    const double mPerDegLon = 111412.84 * std::cos(lat);
    const double n = std::sqrt(static_cast<double>(std::max<size_t>(tile_.vertexCount(), 1)));
    const double dLon = (tile_.bounds.eastDeg - tile_.bounds.westDeg) / std::max(1.0, n - 1.0);
    const double dLat = (tile_.bounds.northDeg - tile_.bounds.southDeg) / std::max(1.0, n - 1.0);
    const double a = std::fabs(dLon * mPerDegLon);
    const double b = std::fabs(dLat * mPerDegLat);
    return a > b ? a : b;
  }

  std::string id_;
  QuantizedMeshTile tile_;
};

} // namespace terrain
