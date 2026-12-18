#pragma once
#include "imagery_provider.h"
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

namespace imagery {

// 经 GDAL 离线 RGB(A) GeoTIFF。优先 PixelIsPoint。仅地理经纬 GT。
class GeoTiffImageryProvider final : public ImageryProvider {
public:
  explicit GeoTiffImageryProvider(std::string path, std::string datasetId = "geotiff-imagery")
    : id_(std::move(datasetId)), path_(std::move(path)) {
    ensureGdalOnce();
    ds_.reset(static_cast<GDALDataset*>(GDALOpen(path_.c_str(), GA_ReadOnly)));
    if (!ds_) throw std::runtime_error("GeoTiffImageryProvider: GDALOpen failed: " + path_);
    cols_ = ds_->GetRasterXSize();
    rows_ = ds_->GetRasterYSize();
    bands_ = ds_->GetRasterCount();
    if (cols_ < 2 || rows_ < 2) throw std::runtime_error("GeoTiffImageryProvider: need >=2x2");
    if (bands_ < 3) throw std::runtime_error("GeoTiffImageryProvider: need >=3 bands (RGB)");
    if (ds_->GetGeoTransform(gt_) != CE_None)
      throw std::runtime_error("GeoTiffImageryProvider: missing GeoTransform");
    if (!GDALInvGeoTransform(gt_, invGt_))
      throw std::runtime_error("GeoTiffImageryProvider: non-invertible GeoTransform");
    const char* aop = ds_->GetMetadataItem("AREA_OR_POINT");
    pixelIsPoint_ = (aop && EQUAL(aop, "Point"));
    bounds_ = boundsFromGeoTransform();
    for (int b = 1; b <= std::min(bands_, 4); ++b) {
      int has = 0;
      const double nd = ds_->GetRasterBand(b)->GetNoDataValue(&has);
      nodata_[b - 1] = nd;
      hasNodata_[b - 1] = has != 0;
    }
  }

  std::string datasetId() const override { return id_; }
  LonLatBounds bounds() const override { return bounds_; }
  int cols() const { return cols_; }
  int rows() const { return rows_; }
  int bands() const { return bands_; }
  bool pixelIsPoint() const { return pixelIsPoint_; }

  ColorQueryResult sampleColor(double lonDeg, double latDeg) const override {
    ColorQueryResult r;
    r.datasetId = id_;
    r.source = ColorSourceKind::GeoTiff;
    r.crs = geo::HorizontalCrs::Wgs84Geographic;
    r.resolutionM = approxCellMeters(latDeg);
    if (!bounds_.contains(lonDeg, latDeg)) {
      r.status = ColorStatus::OutOfBounds;
      return r;
    }
    double px = 0, py = 0;
    GDALApplyGeoTransform(const_cast<double*>(invGt_), lonDeg, latDeg, &px, &py);
    if (!pixelIsPoint_) { px -= 0.5; py -= 0.5; }
    if (px < -1e-9 || py < -1e-9 || px > (cols_ - 1) + 1e-9 || py > (rows_ - 1) + 1e-9) {
      r.status = ColorStatus::OutOfBounds;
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

    double rgb[3]{};
    for (int c = 0; c < 3; ++c) {
      const double z00 = readBand(c + 1, i0, j0);
      const double z10 = readBand(c + 1, i1, j0);
      const double z01 = readBand(c + 1, i0, j1);
      const double z11 = readBand(c + 1, i1, j1);
      if (!usable(c, z00) || !usable(c, z10) || !usable(c, z01) || !usable(c, z11)) {
        r.status = ColorStatus::NoData;
        return r;
      }
      const double z0 = z00 * (1.0 - tx) + z10 * tx;
      const double z1 = z01 * (1.0 - tx) + z11 * tx;
      rgb[c] = z0 * (1.0 - ty) + z1 * ty;
    }
    r.rgba.r = toByte(rgb[0]);
    r.rgba.g = toByte(rgb[1]);
    r.rgba.b = toByte(rgb[2]);
    r.rgba.a = 255;
    if (bands_ >= 4) {
      const double a00 = readBand(4, i0, j0);
      const double a10 = readBand(4, i1, j0);
      const double a01 = readBand(4, i0, j1);
      const double a11 = readBand(4, i1, j1);
      if (usable(3, a00) && usable(3, a10) && usable(3, a01) && usable(3, a11)) {
        const double a0 = a00 * (1.0 - tx) + a10 * tx;
        const double a1 = a01 * (1.0 - tx) + a11 * tx;
        r.rgba.a = toByte(a0 * (1.0 - ty) + a1 * ty);
      }
    }
    r.status = ColorStatus::Ok;
    return r;
  }

  ImageryResolutionInfo queryResolution(double lonDeg, double latDeg) const override {
    ImageryResolutionInfo info;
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
    const double x1 = pixelIsPoint_ ? static_cast<double>(cols_ - 1) : static_cast<double>(cols_);
    const double y1 = pixelIsPoint_ ? static_cast<double>(rows_ - 1) : static_cast<double>(rows_);
    const auto c00 = atPixel(0, 0), c10 = atPixel(x1, 0), c01 = atPixel(0, y1), c11 = atPixel(x1, y1);
    LonLatBounds b;
    b.westDeg  = std::min(std::min(c00.first, c10.first), std::min(c01.first, c11.first));
    b.eastDeg  = std::max(std::max(c00.first, c10.first), std::max(c01.first, c11.first));
    b.southDeg = std::min(std::min(c00.second, c10.second), std::min(c01.second, c11.second));
    b.northDeg = std::max(std::max(c00.second, c10.second), std::max(c01.second, c11.second));
    return b;
  }
  bool usable(int bandIdx0, double z) const {
    if (!std::isfinite(z)) return false;
    if (hasNodata_[bandIdx0] && z == nodata_[bandIdx0]) return false;
    return true;
  }
  double readBand(int band1, int i, int j) const {
    double v = 0;
    GDALRasterBand* band = ds_->GetRasterBand(band1);
    if (!band) return std::numeric_limits<double>::quiet_NaN();
    if (band->RasterIO(GF_Read, i, j, 1, 1, &v, 1, 1, GDT_Float64, 0, 0) != CE_None)
      return std::numeric_limits<double>::quiet_NaN();
    return v;
  }
  static std::uint8_t toByte(double v){
    if (v < 0) return 0;
    if (v > 255) return 255;
    return static_cast<std::uint8_t>(std::lround(v));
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
  int cols_ = 0, rows_ = 0, bands_ = 0;
  double gt_[6]{};
  double invGt_[6]{};
  LonLatBounds bounds_{};
  bool pixelIsPoint_ = false;
  int hasNodata_[4]{};
  double nodata_[4]{};
};

} // namespace imagery
