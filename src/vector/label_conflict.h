#pragma once
#include "label.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace vector {

struct LabelConflictOptions {
  double halfHeightM = 6.0;
  double charWidthM = 5.0;   // 每 UTF-8 码点近似 ENU 宽度
  double minHalfWidthM = 8.0;
  double maxHalfWidthM = 80.0;
  double padM = 1.0;         // 两侧额外边距
};

struct LabelConflictResult {
  std::vector<LabelAnchor> kept;
  std::vector<LabelAnchor> dropped;
};

namespace detail {

inline int geomPriority(GeomKind k){
  switch (k) {
    case GeomKind::Point: return 3;
    case GeomKind::LineString: return 2;
    case GeomKind::Polygon: return 1;
  }
  return 0;
}

// 统计 UTF-8 码点（近似显示单位）。
inline size_t utf8Units(const std::string& s){
  size_t n = 0;
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) { ++i; ++n; }
    else if ((c & 0xE0) == 0xC0) { i += 2; ++n; }
    else if ((c & 0xF0) == 0xE0) { i += 3; ++n; }
    else if ((c & 0xF8) == 0xF0) { i += 4; ++n; }
    else { ++i; ++n; }
  }
  return n ? n : 1;
}

struct Box {
  double e0 = 0, e1 = 0, n0 = 0, n1 = 0; // ENU relative to a common origin
  size_t index = 0;
  int priority = 0;
  size_t textLen = 0;
};

inline bool overlap(const Box& a, const Box& b){
  return !(a.e1 < b.e0 || b.e1 < a.e0 || a.n1 < b.n0 || b.n1 < a.n0);
}

} // namespace detail

// 贪心 ENU AABB 冲突：保留高优先级，丢弃重叠低优先级。
// 框为相对全部锚点均值 lon/lat 的 ENU 米。
inline LabelConflictResult resolveLabelConflicts(const std::vector<LabelAnchor>& labels,
                                                 const LabelConflictOptions& opt = {}){
  LabelConflictResult out;
  if (labels.empty()) return out;

  double lon0 = 0, lat0 = 0;
  for (const auto& a : labels) { lon0 += a.llh.lonDeg; lat0 += a.llh.latDeg; }
  lon0 /= static_cast<double>(labels.size());
  lat0 /= static_cast<double>(labels.size());
  const double cosLat = std::cos(lat0 * 0.017453292519943295769);
  const double mLon = 111320.0 * cosLat;
  const double mLat = 111320.0;

  std::vector<detail::Box> boxes;
  boxes.reserve(labels.size());
  for (size_t i = 0; i < labels.size(); ++i) {
    const auto& a = labels[i];
    const double e = (a.llh.lonDeg - lon0) * mLon;
    const double n = (a.llh.latDeg - lat0) * mLat;
    const size_t units = detail::utf8Units(a.text);
    double halfW = opt.charWidthM * static_cast<double>(units) * 0.5;
    halfW = std::max(opt.minHalfWidthM, std::min(opt.maxHalfWidthM, halfW));
    const double halfH = opt.halfHeightM;
    const double pad = opt.padM;
    detail::Box b;
    b.e0 = e - halfW - pad;
    b.e1 = e + halfW + pad;
    b.n0 = n - halfH - pad;
    b.n1 = n + halfH + pad;
    b.index = i;
    b.priority = detail::geomPriority(a.sourceKind);
    b.textLen = a.text.size();
    boxes.push_back(b);
  }

  std::sort(boxes.begin(), boxes.end(), [](const detail::Box& a, const detail::Box& b){
    if (a.priority != b.priority) return a.priority > b.priority;
    if (a.textLen != b.textLen) return a.textLen < b.textLen;
    return a.index < b.index;
  });

  std::vector<detail::Box> keptBoxes;
  keptBoxes.reserve(boxes.size());
  std::vector<char> keepFlags(labels.size(), 0);

  for (const auto& b : boxes) {
    bool hit = false;
    for (const auto& k : keptBoxes) {
      if (detail::overlap(b, k)) { hit = true; break; }
    }
    if (hit) continue;
    keptBoxes.push_back(b);
    keepFlags[b.index] = 1;
  }

  out.kept.reserve(keptBoxes.size());
  out.dropped.reserve(labels.size() - keptBoxes.size());
  for (size_t i = 0; i < labels.size(); ++i) {
    if (keepFlags[i]) out.kept.push_back(labels[i]);
    else out.dropped.push_back(labels[i]);
  }
  return out;
}

} // namespace vector
