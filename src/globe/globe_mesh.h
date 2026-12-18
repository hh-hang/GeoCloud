#pragma once
#include "globe_tile.h"
#include "../geo/camera_relative_origin.h"
#include "../imagery/imagery_engine.h"
#include "../terrain/terrain_engine.h"
#include <cmath>
#include <cstdint>
#include <vector>

namespace globe {

struct GlobeMesh {
  GlobeTileId id{};
  std::vector<float> positions; // xyz 相机相对 float，长度 3*vertexCount
  std::vector<float> normals;   // xyz 单位法线（ECEF 外法，同坐标系）
  std::vector<float> colors;    // rgba float 0..1，长度 4*vertexCount（未覆盖时为空）
  std::vector<float> uvs;       // uv float，长度 2*vertexCount（无 GPU 纹理时为空）
  std::vector<std::uint32_t> indices; // 三角形
  int gridN = 0; // 每边内部采样数（不含裙边）
  bool hasSkirt = false;
  bool demDeformed = false;
  bool imageryDraped = false;
  bool gpuTextured = false;
};

struct GlobeMeshOptions {
  int samplesPerEdge = 9;     // >=2
  bool skirt = true;
  double skirtDepthM = 0;     // 0 => 由几何误差自动
  const geo::Ellipsoid* ell = &geo::kWgs84;
  // 可选 DEM：内部用 sampleHeight；裙边 = surfaceH - skirtDepth。
  const terrain::TerrainEngine* terrain = nullptr;
  // 可选影像：逐顶点 RGBA 覆盖（CPU 采样回退）。
  const imagery::ImageryEngine* imagery = nullptr;
  // C4b：设置时将 UV 写入此经纬窗口（GPU 纹理路径）。
  const imagery::LonLatBounds* textureBounds = nullptr;
  // 影像与 textureBounds 皆有时优先 GPU UV 而非顶点色。
  bool preferGpuTexture = false;
  // C4 遮挡（B）：内部 DEM 面下沉该米数，使融合 tileset 赢深度。
  // 裙边仅用 surfaceH - skirtDepth（无额外下沉）。0 = 关。
  double occlusionSinkM = 0;
};

// 构建地理瓦片网格（椭球或 DEM 变形），位置相对原点。
inline GlobeMesh buildEllipsoidTileMesh(const GlobeTile& tile,
                                        const geo::CameraRelativeOrigin& origin,
                                        const GlobeMeshOptions& opt = {}){
  GlobeMesh mesh;
  mesh.id = tile.id;
  const int n = opt.samplesPerEdge < 2 ? 2 : opt.samplesPerEdge;
  mesh.gridN = n;
  mesh.hasSkirt = opt.skirt;
  mesh.demDeformed = (opt.terrain != nullptr);
  const bool useGpuUv = (opt.textureBounds && opt.textureBounds->valid() && opt.preferGpuTexture);
  mesh.gpuTextured = useGpuUv;
  mesh.imageryDraped = (opt.imagery != nullptr) || useGpuUv;
  const geo::Ellipsoid& ell = opt.ell ? *opt.ell : geo::kWgs84;

  const double skirtDepth = (opt.skirtDepthM > 0)
    ? opt.skirtDepthM
    : std::max(50.0, geometricErrorMeters(tile, ell) * 0.15);

  auto surfaceHeight = [&](double lonDeg, double latDeg) -> double {
    if (!opt.terrain) return 0.0;
    const auto r = opt.terrain->sampleHeight(lonDeg, latDeg);
    if (r.status == terrain::HeightStatus::Ok) return r.heightM;
    return 0.0;
  };

  auto pushVertex = [&](double lonDeg, double latDeg, double h){
    const geo::Ecef e = geo::lonLatHeightToEcef({lonDeg, latDeg, h}, ell);
    const geo::Vec3f p = geo::toCameraRelativeFloat(e, origin);
    mesh.positions.push_back(p.x);
    mesh.positions.push_back(p.y);
    mesh.positions.push_back(p.z);
    // 外法线 ≈ 大地表面法线（ECEF 径向近似）。
    const double len = std::sqrt(e.x * e.x + e.y * e.y + e.z * e.z);
    if (len > 1.0) {
      mesh.normals.push_back(static_cast<float>(e.x / len));
      mesh.normals.push_back(static_cast<float>(e.y / len));
      mesh.normals.push_back(static_cast<float>(e.z / len));
    } else {
      mesh.normals.push_back(0.f); mesh.normals.push_back(0.f); mesh.normals.push_back(1.f);
    }
    if (useGpuUv) {
      const double lonSpan = opt.textureBounds->eastDeg - opt.textureBounds->westDeg;
      const double latSpan = opt.textureBounds->northDeg - opt.textureBounds->southDeg;
      float u = static_cast<float>((lonDeg - opt.textureBounds->westDeg) / lonSpan);
      float v = static_cast<float>((opt.textureBounds->northDeg - latDeg) / latSpan);
      u = std::min(std::max(u, 0.f), 1.f);
      v = std::min(std::max(v, 0.f), 1.f);
      mesh.uvs.push_back(u);
      mesh.uvs.push_back(v);
    } else if (opt.imagery) {
      const auto c = opt.imagery->sampleColor(lonDeg, latDeg);
      mesh.colors.push_back(c.rgba.r / 255.f);
      mesh.colors.push_back(c.rgba.g / 255.f);
      mesh.colors.push_back(c.rgba.b / 255.f);
      mesh.colors.push_back(c.rgba.a / 255.f);
    }
  };

  const double sink = (opt.occlusionSinkM > 0) ? opt.occlusionSinkM : 0.0;

  // 内部网格：行主序，y 南→北，x 西→东。
  for (int j = 0; j < n; ++j) {
    const double v = (n == 1) ? 0.0 : static_cast<double>(j) / static_cast<double>(n - 1);
    const double lat = tile.southDeg + v * tile.latSpanDeg();
    for (int i = 0; i < n; ++i) {
      const double u = (n == 1) ? 0.0 : static_cast<double>(i) / static_cast<double>(n - 1);
      const double lon = tile.westDeg + u * tile.lonSpanDeg();
      // 略下沉 DEM，共面时倾斜摄影/tileset 绘于上层（遮挡 B）。
      pushVertex(lon, lat, surfaceHeight(lon, lat) - sink);
    }
  }

  auto idx = [&](int i, int j) -> std::uint32_t {
    return static_cast<std::uint32_t>(j * n + i);
  };
  for (int j = 0; j < n - 1; ++j) {
    for (int i = 0; i < n - 1; ++i) {
      const std::uint32_t i00 = idx(i, j);
      const std::uint32_t i10 = idx(i + 1, j);
      const std::uint32_t i01 = idx(i, j + 1);
      const std::uint32_t i11 = idx(i + 1, j + 1);
      mesh.indices.push_back(i00); mesh.indices.push_back(i10); mesh.indices.push_back(i11);
      mesh.indices.push_back(i00); mesh.indices.push_back(i11); mesh.indices.push_back(i01);
    }
  }

  if (opt.skirt) {
    // 裙边环：边顶点在 surfaceH - skirtDepth，缝到内部边。
    const std::uint32_t base = static_cast<std::uint32_t>(n * n);
    struct EdgeSample { int i; int j; double lon; double lat; };
    std::vector<EdgeSample> edge;
    for (int i = 0; i < n; ++i) {
      const double u = static_cast<double>(i) / static_cast<double>(n - 1);
      edge.push_back({i, 0, tile.westDeg + u * tile.lonSpanDeg(), tile.southDeg});
    }
    for (int j = 1; j < n; ++j) {
      const double v = static_cast<double>(j) / static_cast<double>(n - 1);
      edge.push_back({n - 1, j, tile.eastDeg, tile.southDeg + v * tile.latSpanDeg()});
    }
    for (int i = n - 2; i >= 0; --i) {
      const double u = static_cast<double>(i) / static_cast<double>(n - 1);
      edge.push_back({i, n - 1, tile.westDeg + u * tile.lonSpanDeg(), tile.northDeg});
    }
    for (int j = n - 2; j >= 1; --j) {
      const double v = static_cast<double>(j) / static_cast<double>(n - 1);
      edge.push_back({0, j, tile.westDeg, tile.southDeg + v * tile.latSpanDeg()});
    }

    const std::uint32_t edgeCount = static_cast<std::uint32_t>(edge.size());
    for (const auto& e : edge) {
      pushVertex(e.lon, e.lat, surfaceHeight(e.lon, e.lat) - skirtDepth);
    }
    for (std::uint32_t k = 0; k < edgeCount; ++k) {
      const std::uint32_t k1 = (k + 1) % edgeCount;
      const std::uint32_t top0 = idx(edge[k].i, edge[k].j);
      const std::uint32_t top1 = idx(edge[k1].i, edge[k1].j);
      const std::uint32_t bot0 = base + k;
      const std::uint32_t bot1 = base + k1;
      mesh.indices.push_back(top0); mesh.indices.push_back(bot0); mesh.indices.push_back(bot1);
      mesh.indices.push_back(top0); mesh.indices.push_back(bot1); mesh.indices.push_back(top1);
    }
  }

  return mesh;
}

inline size_t vertexCount(const GlobeMesh& m){ return m.positions.size() / 3; }

inline bool hasVertexColors(const GlobeMesh& m){
  return m.imageryDraped && m.colors.size() == vertexCount(m) * 4;
}

inline bool hasGpuUvs(const GlobeMesh& m){
  return m.gpuTextured && m.uvs.size() == vertexCount(m) * 2;
}

inline void vertexColorRgba(const GlobeMesh& m, size_t vi, float& r, float& g, float& b, float& a){
  if (!hasVertexColors(m) || vi >= vertexCount(m)) {
    r = 0.2f; g = 0.45f; b = 0.7f; a = 1.f;
    return;
  }
  r = m.colors[vi * 4 + 0];
  g = m.colors[vi * 4 + 1];
  b = m.colors[vi * 4 + 2];
  a = m.colors[vi * 4 + 3];
}

inline geo::LonLatHeight interiorVertexLlh(const GlobeMesh& m,
                                             const geo::CameraRelativeOrigin& origin,
                                             size_t vi,
                                             const geo::Ellipsoid& ell = geo::kWgs84){
  const double px = m.positions[vi * 3 + 0];
  const double py = m.positions[vi * 3 + 1];
  const double pz = m.positions[vi * 3 + 2];
  geo::Ecef e{
    origin.ecef.x + px,
    origin.ecef.y + py,
    origin.ecef.z + pz
  };
  return geo::ecefToLonLatHeight(e, ell);
}

// 内部采样 |h| 最大（纯椭球网格期望 ~0）。
inline double maxRadialErrorMeters(const GlobeMesh& m,
                                   const geo::CameraRelativeOrigin& origin,
                                   const geo::Ellipsoid& ell = geo::kWgs84){
  const size_t interior = static_cast<size_t>(m.gridN * m.gridN);
  double maxErr = 0;
  for (size_t vi = 0; vi < interior; ++vi) {
    const double err = std::fabs(interiorVertexLlh(m, origin, vi, ell).h);
    if (err > maxErr) maxErr = err;
  }
  return maxErr;
}

inline double meanInteriorHeightMeters(const GlobeMesh& m,
                                       const geo::CameraRelativeOrigin& origin,
                                       const geo::Ellipsoid& ell = geo::kWgs84){
  const size_t interior = static_cast<size_t>(m.gridN * m.gridN);
  if (interior == 0) return 0;
  double sum = 0;
  for (size_t vi = 0; vi < interior; ++vi) {
    sum += interiorVertexLlh(m, origin, vi, ell).h;
  }
  return sum / static_cast<double>(interior);
}

// 内部采样 |mesh.h - terrain.sampleHeight| 最大。
inline double maxHeightErrorVsTerrainMeters(const GlobeMesh& m,
                                            const geo::CameraRelativeOrigin& origin,
                                            const terrain::TerrainEngine& terrain,
                                            const geo::Ellipsoid& ell = geo::kWgs84){
  const size_t interior = static_cast<size_t>(m.gridN * m.gridN);
  double maxErr = 0;
  for (size_t vi = 0; vi < interior; ++vi) {
    const auto llh = interiorVertexLlh(m, origin, vi, ell);
    const auto q = terrain.sampleHeight(llh.lonDeg, llh.latDeg);
    const double expect = (q.status == terrain::HeightStatus::Ok) ? q.heightM : 0.0;
    const double err = std::fabs(llh.h - expect);
    if (err > maxErr) maxErr = err;
  }
  return maxErr;
}

} // namespace globe
