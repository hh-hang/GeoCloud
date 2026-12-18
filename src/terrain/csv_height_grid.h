#pragma once
#include "terrain_provider.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace terrain {

// CSV DEM：无表头，行北→南、列西→东，椭球高（米）。
// 匹配 assets/demo/dem.csv 的等距经纬度网格高程约定。
class CsvHeightGrid final : public TerrainProvider {
public:
  CsvHeightGrid(std::string datasetId,
                LonLatBounds bounds,
                std::vector<double> valuesRowMajorNorthToSouth,
                int cols,
                int rows,
                double nodata = std::numeric_limits<double>::quiet_NaN())
    : id_(std::move(datasetId)),
      bounds_(bounds),
      z_(std::move(valuesRowMajorNorthToSouth)),
      cols_(cols),
      rows_(rows),
      nodata_(nodata){
    if (cols_ < 2 || rows_ < 2) throw std::runtime_error("CsvHeightGrid: need >=2x2");
    if (static_cast<int>(z_.size()) != cols_ * rows_) throw std::runtime_error("CsvHeightGrid: size mismatch");
    if (!bounds_.valid()) throw std::runtime_error("CsvHeightGrid: invalid bounds");
  }

  static CsvHeightGrid loadFile(const std::string& path,
                                const LonLatBounds& bounds,
                                const std::string& datasetId = "csv-dem"){
    std::ifstream in(path);
    if (!in) throw std::runtime_error("CsvHeightGrid: cannot open " + path);
    std::vector<double> vals;
    int cols = -1;
    int rows = 0;
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty()) continue;
      std::stringstream ss(line);
      std::string cell;
      int c = 0;
      while (std::getline(ss, cell, ',')) {
        vals.push_back(std::stod(cell));
        ++c;
      }
      if (cols < 0) cols = c;
      else if (c != cols) throw std::runtime_error("CsvHeightGrid: ragged row");
      ++rows;
    }
    return CsvHeightGrid(datasetId, bounds, std::move(vals), cols, rows);
  }

  std::string datasetId() const override { return id_; }
  LonLatBounds bounds() const override { return bounds_; }

  HeightQueryResult sampleHeight(double lonDeg, double latDeg) const override {
    HeightQueryResult r;
    r.datasetId = id_;
    r.vertical = geo::VerticalDatum::Ellipsoidal;
    r.resolutionM = approxCellMeters(latDeg);
    if (!bounds_.contains(lonDeg, latDeg)) {
      r.status = HeightStatus::OutOfBounds;
      return r;
    }
    const double u = (lonDeg - bounds_.westDeg) / (bounds_.eastDeg - bounds_.westDeg);
    const double v = (bounds_.northDeg - latDeg) / (bounds_.northDeg - bounds_.southDeg); // 0 at north
    const double x = u * (cols_ - 1);
    const double y = v * (rows_ - 1);
    const int i0 = static_cast<int>(std::floor(x));
    const int j0 = static_cast<int>(std::floor(y));
    const int i1 = std::min(i0 + 1, cols_ - 1);
    const int j1 = std::min(j0 + 1, rows_ - 1);
    const double tx = x - i0;
    const double ty = y - j0;
    const double z00 = at(i0, j0), z10 = at(i1, j0), z01 = at(i0, j1), z11 = at(i1, j1);
    if (!finite(z00) || !finite(z10) || !finite(z01) || !finite(z11)) {
      r.status = HeightStatus::NoData;
      r.source = HeightSourceKind::GridBilinear;
      return r;
    }
    const double z0 = z00 * (1.0 - tx) + z10 * tx;
    const double z1 = z01 * (1.0 - tx) + z11 * tx;
    r.heightM = z0 * (1.0 - ty) + z1 * ty;
    r.status = HeightStatus::Ok;
    r.source = HeightSourceKind::GridBilinear;
    return r;
  }

  TerrainResolutionInfo queryResolution(double lonDeg, double latDeg) const override {
    TerrainResolutionInfo info;
    info.datasetId = id_;
    if (!bounds_.contains(lonDeg, latDeg)) return info;
    info.ok = true;
    info.cellSizeLonDeg = (bounds_.eastDeg - bounds_.westDeg) / (cols_ - 1);
    info.cellSizeLatDeg = (bounds_.northDeg - bounds_.southDeg) / (rows_ - 1);
    info.approxMeters = approxCellMeters(latDeg);
    return info;
  }

  int cols() const { return cols_; }
  int rows() const { return rows_; }

private:
  static bool finite(double v){ return std::isfinite(v); }
  double at(int i, int j) const { return z_[static_cast<size_t>(j * cols_ + i)]; }
  double approxCellMeters(double latDeg) const {
    const double lat = latDeg * 0.017453292519943295769;
    const double mPerDegLat = 111132.92;
    const double mPerDegLon = 111412.84 * std::cos(lat);
    const double dLon = (bounds_.eastDeg - bounds_.westDeg) / (cols_ - 1);
    const double dLat = (bounds_.northDeg - bounds_.southDeg) / (rows_ - 1);
    const double a = std::fabs(dLon * mPerDegLon);
    const double b = std::fabs(dLat * mPerDegLat);
    return a > b ? a : b;
  }

  std::string id_;
  LonLatBounds bounds_{};
  std::vector<double> z_;
  int cols_ = 0;
  int rows_ = 0;
  double nodata_ = std::numeric_limits<double>::quiet_NaN();
};

} // namespace terrain
