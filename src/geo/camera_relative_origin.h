#pragma once
#include "geo_transform.h"
#include <cstdint>
#include <string>

namespace geo {

// 每会话相机相对原点（double ECEF 米）。
//
// 渲染契约（阶段 A）：
//   全局 ECEF（double）
//     + 瓦片局部几何（float，共享 GPU 资源）
//     + 每会话 CameraRelativeOrigin（double）用在视图/世界矩阵
//
// 变更原点不得重写共享 tile/GLB 顶点缓冲，且不得
// 出现在 SharedSceneResources 内容键中。其他会话保留各自原点。

struct Vec3f {
  float x = 0, y = 0, z = 0;
};

struct CameraRelativeOrigin {
  Ecef ecef{};                 // 会话原点（ECEF 米）
  std::uint64_t revision = 0;  // set 时递增；永不计入共享资源键

  void set(const Ecef& p){
    ecef = p;
    ++revision;
  }

  void setFromLonLatHeight(const LonLatHeight& llh, const Ellipsoid& ell = kWgs84){
    set(lonLatHeightToEcef(llh, ell));
  }
};

inline Ecef ecefMinusOrigin(const Ecef& p, const CameraRelativeOrigin& o){
  return { p.x - o.ecef.x, p.y - o.ecef.y, p.z - o.ecef.z };
}

// double 精度相对向量；仅在 GPU 上传边界转为 float，
// 用于会话局部矩阵/眼点，永不用于 ECEF 共享瓦片顶点。
inline Vec3f toCameraRelativeFloat(const Ecef& p, const CameraRelativeOrigin& o){
  const Ecef d = ecefMinusOrigin(p, o);
  return { static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z) };
}

// 共享 GPU 内容标识必须忽略会话相机原点。
inline std::string sharedContentKey(const std::string& datasetId,
                                    const std::string& absolutePath,
                                    std::uint64_t deviceGeneration){
  return datasetId + "|" + absolutePath + "|dev" + std::to_string(deviceGeneration);
}

// 演示 float 绝对 ECEF 相对相机相对 float 的精度损失。
inline double floatAbsEcefErrorMeters(const Ecef& p){
  const float fx = static_cast<float>(p.x);
  const float fy = static_cast<float>(p.y);
  const float fz = static_cast<float>(p.z);
  const double dx = static_cast<double>(fx) - p.x;
  const double dy = static_cast<double>(fy) - p.y;
  const double dz = static_cast<double>(fz) - p.z;
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

inline double floatRelativeErrorMeters(const Ecef& p, const CameraRelativeOrigin& o){
  const Vec3f f = toCameraRelativeFloat(p, o);
  const Ecef d = ecefMinusOrigin(p, o);
  const double dx = static_cast<double>(f.x) - d.x;
  const double dy = static_cast<double>(f.y) - d.y;
  const double dz = static_cast<double>(f.z) - d.z;
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

} // namespace geo
