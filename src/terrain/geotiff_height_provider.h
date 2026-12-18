#pragma once
#include "terrain_provider.h"
#include <algorithm>
#include <cmath>
#include <gdal_priv.h>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace terrain {

// 经 GDAL 离线 GeoTIFF DEM（波段 1）。像素空间双线性；标记 GeoTiff。
// 期望 WGS84 地理经纬 geotransform。本切片无即时重投影。
// 优先 PixelIsPoint（整像素=采样中心）。亦接受 PixelIsArea。
class GeoTiffHeightProvider final : public TerrainProvider {
public:
  explicit GeoTiffHeightProvider(std::string path, std::string datasetId = "geotiff-dem")
    : id_(std::move(datasetId)), path_(std::move(path)) {
    ensureGdalOnce();
    ds_.reset(static_cast<GDALDataset*>(GDALOpen(path_.c_str(), GA_ReadOnly)));
    if (!ds_) throw std::runtime_error("GeoTiffHeightProvider: GDALOpen failed: " + path_);
    band_ = ds_->GetRasterBand(1);
    if (!band_) throw std::runtime_error("GeoTiffHeightProvider: missing band 1");
    cols_ = ds_->GetRasterXSize();
    rows_ = ds_->GetRasterYSize();
    if (cols_ < 2 || rows_ < 2) throw std::runtime_error("GeoTiffHeightProvider: need >=2x2");
    if (ds_->GetGeoTransform(gt_) != CE_None)
      throw std::runtime_error("GeoTiffHeightProvider: missing GeoTransform");
    if (!GDALInvGeoTransform(gt_, invGt_))
      throw std::runtime_error("GeoTiffHeightProvider: non-invertible GeoTransform");
    const char* aop = ds_->GetMetadataItem("AREA_OR_POINT");
    pixelIsPoint_ = (aop && EQUAL(aop, "Point"));
    nodata_ = band_->GetNoDataValue(&hasNodata_);
    bounds_ = boundsFromGeoTransform();
  }

  std::string datasetId() const override { return id_; }
  LonLatBounds bounds() const override { return bounds_; }
  int cols() const { return cols_; }
  int rows() const { return rows_; }
  const std::string& path() const { return path_; }
  bool pixelIsPoint() const { return pixelIsPoint_; }

  HeightQueryResult sampleHeight(double lonDeg, double latDeg) const override {
    HeightQueryResult r;
    r.datasetId = id_;
    r.vertical = geo::VerticalDatum::Ellipsoidal;
    r.source = HeightSourceKind::GeoTiff;
    r.resolutionM = approxCellMeters(latDeg);

    if (!bounds_.contains(lonDeg, latDeg)) {
      r.status = HeightStatus::OutOfBounds;
      return r;
    }

    double px = 0, py = 0;
    GDALApplyGeoTransform(const_cast<double*>(invGt_), lonDeg, latDeg, &px, &py);
    // PixelIsArea GT 映射像素角；中心采样 => 偏移 -0.5。
    if (!pixelIsPoint_) {
      px -= 0.5;
      py -= 0.5;
    }

    if (px < -1e-9 || py < -1e-9 || px > (cols_ - 1) + 1e-9 || py > (rows_ - 1) + 1e-9) {
      r.status = HeightStatus::OutOfBounds;
      return r;
    }

    const double x = std::min(std::max(px, 0.0), static_cast<double>(cols_ - 1));
    const double y = std::min(std::max(py, 0.0), static_cast<double>(rows_ - 1));
    const int i0 = static_cast<int>(std::floor(x));
    const int j0 = static_cast<int>(std::floor(y));
    const int i1 = std::min(i0 + 1, cols_ - 1);
    const int j1 = std::min(j0 + 1, rows_ - 1);
    const double tx = x - i0;
    const double ty = y - j0;

    const double z00 = readPixel(i0, j0);
    const double z10 = readPixel(i1, j0);
    const double z01 = readPixel(i0, j1);
    const double z11 = readPixel(i1, j1);
    if (!usable(z00) || !usable(z10) || !usable(z01) || !usable(z11)) {
      r.status = HeightStatus::NoData;
      return r;
    }
    const double z0 = z00 * (1.0 - tx) + z10 * tx;
    const double z1 = z01 * (1.0 - tx) + z11 * tx;
    r.heightM = z0 * (1.0 - ty) + z1 * ty;
    r.status = HeightStatus::Ok;
    return r;
  }

  TerrainResolutionInfo queryResolution(double lonDeg, double latDeg) const override {
    TerrainResolutionInfo info;
    info.datasetId = id_;
    if (!bounds_.contains(lonDeg, latDeg)) return info;
    info.ok = true;
    info.cellSizeLonDeg = std::fabs(gt_[1]);
    info.cellSizeLatDeg = std::fabs(gt_[5]);
    info.approxMeters = approxCellMeters(latDeg);
    return info;
  }

private:
  struct GdalDatasetDeleter {
    void operator()(GDALDataset* p) const { if (p) GDALClose(p); }
  };

  static void ensureGdalOnce(){
    static std::once_flag once;
    std::call_once(once, []{ GDALAllRegister(); });
  }

  LonLatBounds boundsFromGeoTransform() const {
    auto atPixel = [&](double px, double py){
      double lon = 0, lat = 0;
      GDALApplyGeoTransform(const_cast<double*>(gt_), px, py, &lon, &lat);
      return std::pair<double,double>{lon, lat};
    };
    // 覆盖范围 = 采样中心矩形（Point）或像素外角（Area）。
    const double x0 = pixelIsPoint_ ? 0.0 : 0.0;
    const double y0 = pixelIsPoint_ ? 0.0 : 0.0;
    const double x1 = pixelIsPoint_ ? static_cast<double>(cols_ - 1) : static_cast<double>(cols_);
    const double y1 = pixelIsPoint_ ? static_cast<double>(rows_ - 1) : static_cast<double>(rows_);
    const auto c00 = atPixel(x0, y0);
    const auto c10 = atPixel(x1, y0);
    const auto c01 = atPixel(x0, y1);
    const auto c11 = atPixel(x1, y1);
    LonLatBounds b;
    b.westDeg  = std::min(std::min(c00.first, c10.first), std::min(c01.first, c11.first));
    b.eastDeg  = std::max(std::max(c00.first, c10.first), std::max(c01.first, c11.first));
    b.southDeg = std::min(std::min(c00.second, c10.second), std::min(c01.second, c11.second));
    b.northDeg = std::max(std::max(c00.second, c10.second), std::max(c01.second, c11.second));
    return b;
  }

  bool usable(double z) const {
    if (!std::isfinite(z)) return false;
    if (hasNodata_ && z == nodata_) return false;
    return true;
  }

  double readPixel(int i, int j) const {
    double v = 0;
    const CPLErr err = band_->RasterIO(GF_Read, i, j, 1, 1, &v, 1, 1, GDT_Float64, 0, 0);
    if (err != CE_None) return std::numeric_limits<double>::quiet_NaN();
    return v;
  }

  double approxCellMeters(double latDeg) const {
    const double lat = latDeg * 0.017453292519943295769;
    const double mPerDegLat = 111132.92;
    const double mPerDegLon = 111412.84 * std::cos(lat);
    const double a = std::fabs(gt_[1] * mPerDegLon);
    const double b = std::fabs(gt_[5] * mPerDegLat);
    return a > b ? a : b;
  }

  std::string id_;
  std::string path_;
  std::unique_ptr<GDALDataset, GdalDatasetDeleter> ds_;
  GDALRasterBand* band_ = nullptr;
  int cols_ = 0;
  int rows_ = 0;
  double gt_[6]{};
  double invGt_[6]{};
  LonLatBounds bounds_{};
  bool pixelIsPoint_ = false;
  int hasNodata_ = 0;
  double nodata_ = 0;
};

} // namespace terrain
