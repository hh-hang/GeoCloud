#pragma once
#include "../geo/geo_transform.h"
#include "terrain_provider.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace terrain {

// quantized-mesh-1.0 瓦片（小端、已解压 gzip）。解码 + 高度采样。
struct QuantizedMeshHeader {
  double centerX = 0, centerY = 0, centerZ = 0;
  float minimumHeight = 0, maximumHeight = 0;
  double bsCenterX = 0, bsCenterY = 0, bsCenterZ = 0, bsRadius = 0;
  double hopX = 0, hopY = 0, hopZ = 0;
};
static_assert(sizeof(QuantizedMeshHeader) == 88, "QM header must be 88 bytes");

struct QuantizedMeshTile {
  LonLatBounds bounds{};
  QuantizedMeshHeader header{};
  std::vector<double> lonDeg;
  std::vector<double> latDeg;
  std::vector<double> heightM;
  std::vector<std::uint32_t> indices; // triangle list
  int level = 0, x = 0, y = 0;

  size_t vertexCount() const { return lonDeg.size(); }
  size_t triangleCount() const { return indices.size() / 3; }
};

inline int zigZagDecode(std::uint16_t encoded){
  const int v = static_cast<int>(encoded);
  return (v >> 1) ^ (-(v & 1));
}

inline std::uint16_t zigZagEncode(int n){
  return static_cast<std::uint16_t>((n << 1) ^ (n >> 31));
}

inline QuantizedMeshTile decodeQuantizedMesh(const std::uint8_t* data, size_t size,
                                             const LonLatBounds& bounds){
  if (size < sizeof(QuantizedMeshHeader) + 4)
    throw std::runtime_error("QuantizedMesh: truncated header");
  QuantizedMeshTile tile;
  tile.bounds = bounds;
  std::memcpy(&tile.header, data, sizeof(QuantizedMeshHeader));
  size_t off = sizeof(QuantizedMeshHeader);

  auto need = [&](size_t n){
    if (off + n > size) throw std::runtime_error("QuantizedMesh: truncated body");
  };
  need(4);
  std::uint32_t vertexCount = 0;
  std::memcpy(&vertexCount, data + off, 4);
  off += 4;
  if (vertexCount < 3) throw std::runtime_error("QuantizedMesh: vertexCount < 3");
  need(static_cast<size_t>(vertexCount) * 2 * 3);
  std::vector<std::uint16_t> uRaw(vertexCount), vRaw(vertexCount), hRaw(vertexCount);
  std::memcpy(uRaw.data(), data + off, vertexCount * 2); off += vertexCount * 2;
  std::memcpy(vRaw.data(), data + off, vertexCount * 2); off += vertexCount * 2;
  std::memcpy(hRaw.data(), data + off, vertexCount * 2); off += vertexCount * 2;

  int uAcc = 0, vAcc = 0, hAcc = 0;
  tile.lonDeg.resize(vertexCount);
  tile.latDeg.resize(vertexCount);
  tile.heightM.resize(vertexCount);
  const double lonSpan = bounds.eastDeg - bounds.westDeg;
  const double latSpan = bounds.northDeg - bounds.southDeg;
  const double hSpan = static_cast<double>(tile.header.maximumHeight - tile.header.minimumHeight);
  for (std::uint32_t i = 0; i < vertexCount; ++i) {
    uAcc += zigZagDecode(uRaw[i]);
    vAcc += zigZagDecode(vRaw[i]);
    hAcc += zigZagDecode(hRaw[i]);
    const double uu = std::clamp(uAcc, 0, 32767) / 32767.0;
    const double vv = std::clamp(vAcc, 0, 32767) / 32767.0;
    const double hh = std::clamp(hAcc, 0, 32767) / 32767.0;
    tile.lonDeg[i] = bounds.westDeg + uu * lonSpan;
    tile.latDeg[i] = bounds.southDeg + vv * latSpan;
    tile.heightM[i] = tile.header.minimumHeight + hh * hSpan;
  }

  const size_t align = (vertexCount > 65536) ? 4 : 2;
  while (off % align) {
    need(1);
    ++off;
  }
  need(4);
  std::uint32_t triCount = 0;
  std::memcpy(&triCount, data + off, 4);
  off += 4;
  if (triCount == 0) throw std::runtime_error("QuantizedMesh: no triangles");

  tile.indices.resize(static_cast<size_t>(triCount) * 3);
  if (vertexCount > 65536) {
    need(tile.indices.size() * 4);
    std::vector<std::uint32_t> raw(tile.indices.size());
    std::memcpy(raw.data(), data + off, raw.size() * 4);
    off += raw.size() * 4;
    std::uint32_t highest = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
      const std::uint32_t code = raw[i];
      tile.indices[i] = highest - code;
      if (code == 0) ++highest;
    }
  } else {
    need(tile.indices.size() * 2);
    std::vector<std::uint16_t> raw(tile.indices.size());
    std::memcpy(raw.data(), data + off, raw.size() * 2);
    off += raw.size() * 2;
    std::uint32_t highest = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
      const std::uint16_t code = raw[i];
      tile.indices[i] = highest - code;
      if (code == 0) ++highest;
    }
  }
  // 边索引表对高度采样可选 — 跳过余下部分。
  return tile;
}

inline QuantizedMeshTile loadQuantizedMeshFile(const std::string& path, const LonLatBounds& bounds){
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("QuantizedMesh: cannot open " + path);
  in.seekg(0, std::ios::end);
  const auto sz = static_cast<size_t>(in.tellg());
  in.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> buf(sz);
  in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(sz));
  return decodeQuantizedMesh(buf.data(), buf.size(), bounds);
}

// 将规则 UV 高程网格（行南→北、列西→东）编码为 QM 1.0。
inline std::vector<std::uint8_t> encodeQuantizedMeshGrid(const LonLatBounds& bounds,
                                                         int cols, int rows,
                                                         const std::vector<double>& heightsRowMajorSouthToNorth){
  if (cols < 2 || rows < 2) throw std::runtime_error("encodeQuantizedMeshGrid: need >=2x2");
  if (static_cast<int>(heightsRowMajorSouthToNorth.size()) != cols * rows)
    throw std::runtime_error("encodeQuantizedMeshGrid: size mismatch");

  double hMin = heightsRowMajorSouthToNorth[0], hMax = hMin;
  for (double h : heightsRowMajorSouthToNorth) {
    hMin = std::min(hMin, h);
    hMax = std::max(hMax, h);
  }
  if (hMax <= hMin) hMax = hMin + 1.0;

  const geo::Ecef c = geo::lonLatHeightToEcef({
    0.5 * (bounds.westDeg + bounds.eastDeg),
    0.5 * (bounds.southDeg + bounds.northDeg),
    0.5 * (hMin + hMax)
  });
  QuantizedMeshHeader hdr{};
  hdr.centerX = c.x; hdr.centerY = c.y; hdr.centerZ = c.z;
  hdr.minimumHeight = static_cast<float>(hMin);
  hdr.maximumHeight = static_cast<float>(hMax);
  hdr.bsCenterX = c.x; hdr.bsCenterY = c.y; hdr.bsCenterZ = c.z;
  hdr.bsRadius = 1.0e5;
  hdr.hopX = 0; hdr.hopY = 0; hdr.hopZ = 0;

  const int nVert = cols * rows;
  std::vector<int> uAbsOld(nVert), vAbsOld(nVert), hAbsOld(nVert);
  for (int j = 0; j < rows; ++j) {
    for (int i = 0; i < cols; ++i) {
      const int idx = j * cols + i;
      uAbsOld[idx] = static_cast<int>(std::lround((static_cast<double>(i) / (cols - 1)) * 32767.0));
      vAbsOld[idx] = static_cast<int>(std::lround((static_cast<double>(j) / (rows - 1)) * 32767.0));
      const double t = (heightsRowMajorSouthToNorth[static_cast<size_t>(idx)] - hMin) / (hMax - hMin);
      hAbsOld[idx] = static_cast<int>(std::lround(std::clamp(t, 0.0, 1.0) * 32767.0));
    }
  }

  // 按网格序三角形，再将顶点重映射为首次出现序，使
  // 高水位编码不会见到 id > 当前最高。
  std::vector<std::uint32_t> trisOld;
  trisOld.reserve(static_cast<size_t>((cols - 1) * (rows - 1) * 6));
  auto vid = [&](int i, int j){ return static_cast<std::uint32_t>(j * cols + i); };
  for (int j = 0; j < rows - 1; ++j) {
    for (int i = 0; i < cols - 1; ++i) {
      const auto i00 = vid(i, j), i10 = vid(i + 1, j), i01 = vid(i, j + 1), i11 = vid(i + 1, j + 1);
      trisOld.push_back(i00); trisOld.push_back(i10); trisOld.push_back(i01);
      trisOld.push_back(i10); trisOld.push_back(i11); trisOld.push_back(i01);
    }
  }

  std::vector<int> oldToNew(static_cast<size_t>(nVert), -1);
  std::vector<int> uAbs, vAbs, hAbs;
  uAbs.reserve(static_cast<size_t>(nVert));
  vAbs.reserve(static_cast<size_t>(nVert));
  hAbs.reserve(static_cast<size_t>(nVert));
  std::vector<std::uint32_t> tris;
  tris.reserve(trisOld.size());
  std::uint32_t nextId = 0;
  for (std::uint32_t old : trisOld) {
    if (oldToNew[old] < 0) {
      oldToNew[old] = static_cast<int>(nextId++);
      uAbs.push_back(uAbsOld[old]);
      vAbs.push_back(vAbsOld[old]);
      hAbs.push_back(hAbsOld[old]);
    }
    tris.push_back(static_cast<std::uint32_t>(oldToNew[old]));
  }

  auto zigEncodeSeq = [](const std::vector<int>& absVals){
    std::vector<std::uint16_t> out(absVals.size());
    int prev = 0;
    for (size_t i = 0; i < absVals.size(); ++i) {
      const int delta = absVals[i] - prev;
      out[i] = zigZagEncode(delta);
      prev = absVals[i];
    }
    return out;
  };
  const auto uEnc = zigEncodeSeq(uAbs);
  const auto vEnc = zigEncodeSeq(vAbs);
  const auto hEnc = zigEncodeSeq(hAbs);

  // 高水位编码（重映射后安全）。
  std::vector<std::uint16_t> idxEnc(tris.size());
  std::uint32_t highest = 0;
  for (size_t i = 0; i < tris.size(); ++i) {
    const std::uint32_t index = tris[i];
    if (index > highest) throw std::runtime_error("encodeQuantizedMeshGrid: HWM violation");
    const std::uint32_t code = highest - index;
    idxEnc[i] = static_cast<std::uint16_t>(code);
    if (code == 0) ++highest;
  }

  // 边表使用重映射后 id。
  std::vector<std::uint16_t> west, south, east, north;
  for (int j = 0; j < rows; ++j) west.push_back(static_cast<std::uint16_t>(oldToNew[vid(0, j)]));
  for (int i = 0; i < cols; ++i) south.push_back(static_cast<std::uint16_t>(oldToNew[vid(i, 0)]));
  for (int j = 0; j < rows; ++j) east.push_back(static_cast<std::uint16_t>(oldToNew[vid(cols - 1, j)]));
  for (int i = 0; i < cols; ++i) north.push_back(static_cast<std::uint16_t>(oldToNew[vid(i, rows - 1)]));

  std::vector<std::uint8_t> out;
  auto append = [&](const void* p, size_t n){
    const auto* b = static_cast<const std::uint8_t*>(p);
    out.insert(out.end(), b, b + n);
  };
  append(&hdr, sizeof(hdr));
  const std::uint32_t vc = static_cast<std::uint32_t>(uAbs.size());
  append(&vc, 4);
  append(uEnc.data(), uEnc.size() * 2);
  append(vEnc.data(), vEnc.size() * 2);
  append(hEnc.data(), hEnc.size() * 2);
  while (out.size() % 2) out.push_back(0);
  const std::uint32_t triCount = static_cast<std::uint32_t>(tris.size() / 3);
  append(&triCount, 4);
  append(idxEnc.data(), idxEnc.size() * 2);
  auto appendEdge = [&](const std::vector<std::uint16_t>& e){
    const std::uint32_t n = static_cast<std::uint32_t>(e.size());
    append(&n, 4);
    if (!e.empty()) append(e.data(), e.size() * 2);
  };
  appendEdge(west); appendEdge(south); appendEdge(east); appendEdge(north);
  return out;
}

inline bool pointInTriangle2D(double px, double py,
                              double ax, double ay, double bx, double by, double cx, double cy,
                              double& w0, double& w1, double& w2){
  const double v0x = bx - ax, v0y = by - ay;
  const double v1x = cx - ax, v1y = cy - ay;
  const double v2x = px - ax, v2y = py - ay;
  const double den = v0x * v1y - v1x * v0y;
  if (std::fabs(den) < 1e-18) return false;
  const double a = (v2x * v1y - v1x * v2y) / den;
  const double b = (v0x * v2y - v2x * v0y) / den;
  const double c = 1.0 - a - b;
  // 边采样略加 epsilon。
  if (a < -1e-9 || b < -1e-9 || c < -1e-9) return false;
  w0 = c; w1 = a; w2 = b; // weights for A,B,C
  return true;
}

inline bool sampleQuantizedMeshHeight(const QuantizedMeshTile& tile, double lonDeg, double latDeg, double& outH){
  if (!tile.bounds.contains(lonDeg, latDeg)) return false;
  for (size_t t = 0; t + 2 < tile.indices.size(); t += 3) {
    const auto i0 = tile.indices[t], i1 = tile.indices[t + 1], i2 = tile.indices[t + 2];
    double w0 = 0, w1 = 0, w2 = 0;
    if (!pointInTriangle2D(lonDeg, latDeg,
                           tile.lonDeg[i0], tile.latDeg[i0],
                           tile.lonDeg[i1], tile.latDeg[i1],
                           tile.lonDeg[i2], tile.latDeg[i2],
                           w0, w1, w2)) continue;
    outH = w0 * tile.heightM[i0] + w1 * tile.heightM[i1] + w2 * tile.heightM[i2];
    return true;
  }
  // 回退：最近顶点（边/数值）。
  double best = 1e300;
  size_t bestI = 0;
  for (size_t i = 0; i < tile.vertexCount(); ++i) {
    const double dx = tile.lonDeg[i] - lonDeg;
    const double dy = tile.latDeg[i] - latDeg;
    const double d2 = dx * dx + dy * dy;
    if (d2 < best) { best = d2; bestI = i; }
  }
  outH = tile.heightM[bestI];
  return true;
}

} // namespace terrain
