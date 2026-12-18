#pragma once
#include "clamp.h"
#include "polygon_fill.h"
#include "../geo/camera_relative_origin.h"
#include <vsg/all.h>
#include <vsgXchange/all.h>
#include <cmath>
#include <vector>

namespace vector {

struct VectorVsgOptions {
  float pointSizeM = 4.f;
  float lineWidthM = 1.5f;
  bool fillPolygons = true;
  bool drawOutline = true;
  vsg::vec4 fillColor{0.2f, 0.55f, 1.f, 0.35f};
  bool overridePointColor = false;
  bool overrideLineColor = false;
  bool overrideOutlineColor = false;
  vsg::vec4 pointColor{1.f, 0.85f, 0.1f, 1.f};
  vsg::vec4 lineColor{0.15f, 0.95f, 0.35f, 1.f};
  vsg::vec4 outlineColor{0.2f, 0.55f, 1.f, 1.f};
};

namespace detail {

inline vsg::dvec3 toRelDouble(const geo::LonLatHeight& llh, const geo::CameraRelativeOrigin& origin){
  const auto e = geo::lonLatHeightToEcef(llh);
  return vsg::dvec3{
    e.x - origin.ecef.x,
    e.y - origin.ecef.y,
    e.z - origin.ecef.z,
  };
}

inline vsg::vec3 toLocalFloat(const geo::Ecef& e, const geo::Ecef& rtcCenter){
  return vsg::vec3{
    static_cast<float>(e.x - rtcCenter.x),
    static_cast<float>(e.y - rtcCenter.y),
    static_cast<float>(e.z - rtcCenter.z),
  };
}

inline geo::Ecef computeFeatureRtcCenter(const ClampedFeature& f){
  double sx = 0.0, sy = 0.0, sz = 0.0;
  size_t count = 0;
  for (const auto& ring : f.rings) {
    for (const auto& llh : ring) {
      const auto e = geo::lonLatHeightToEcef(llh);
      sx += e.x;
      sy += e.y;
      sz += e.z;
      ++count;
    }
  }
  if (count == 0) return {};
  const double inv = 1.0 / static_cast<double>(count);
  return {sx * inv, sy * inv, sz * inv};
}

inline void addSegmentBox(vsg::Builder& builder,
                          vsg::Group& group,
                          const vsg::StateInfo& state,
                          const geo::Ecef& aEcef,
                          const geo::Ecef& bEcef,
                          const geo::Ecef& rtcCenter,
                          float widthM,
                          const vsg::vec4& color){
  const vsg::dvec3 dRaw{bEcef.x - aEcef.x, bEcef.y - aEcef.y, bEcef.z - aEcef.z};
  const double len = vsg::length(dRaw);
  if (len < 1e-4) return;
  const vsg::dvec3 d = dRaw / len;

  vsg::dvec3 up{0.0, 0.0, 1.0};
  if (std::fabs(vsg::dot(d, up)) > 0.9) up = vsg::dvec3{0.0, 1.0, 0.0};
  const vsg::dvec3 side = vsg::normalize(vsg::cross(d, up));
  const vsg::dvec3 nrm = vsg::normalize(vsg::cross(side, d));

  const vsg::dvec3 midRel{
    0.5 * (aEcef.x + bEcef.x) - rtcCenter.x,
    0.5 * (aEcef.y + bEcef.y) - rtcCenter.y,
    0.5 * (aEcef.z + bEcef.z) - rtcCenter.z,
  };

  vsg::GeometryInfo g;
  g.dx = vsg::vec3{static_cast<float>(d.x * len), static_cast<float>(d.y * len), static_cast<float>(d.z * len)};
  g.dy = vsg::vec3{static_cast<float>(side.x * widthM), static_cast<float>(side.y * widthM), static_cast<float>(side.z * widthM)};
  g.dz = vsg::vec3{static_cast<float>(nrm.x * widthM), static_cast<float>(nrm.y * widthM), static_cast<float>(nrm.z * widthM)};
  g.color = color;

  // 超大跨度折线（单段中点距要素中心 > 50 km）再下沉一层局部双精度平移，确保亚毫米精度。
  if (vsg::length(midRel) > 50000.0) {
    g.position = {0.f, 0.f, 0.f};
    auto segXform = vsg::MatrixTransform::create(vsg::translate(midRel));
    segXform->addChild(builder.createBox(g, state));
    group.addChild(segXform);
  } else {
    g.position = vsg::vec3{static_cast<float>(midRel.x), static_cast<float>(midRel.y), static_cast<float>(midRel.z)};
    group.addChild(builder.createBox(g, state));
  }
}

inline void addPolyline(vsg::Builder& builder,
                        vsg::Group& group,
                        const vsg::StateInfo& state,
                        const std::vector<geo::LonLatHeight>& ring,
                        const geo::Ecef& rtcCenter,
                        bool closed,
                        float widthM,
                        const vsg::vec4& color){
  if (ring.size() < 2) return;
  const size_t nSeg = closed ? ring.size() : (ring.size() - 1);
  for (size_t i = 0; i < nSeg; ++i) {
    const auto a = geo::lonLatHeightToEcef(ring[i]);
    const auto b = geo::lonLatHeightToEcef(ring[(i + 1) % ring.size()]);
    addSegmentBox(builder, group, state, a, b, rtcCenter, widthM, color);
  }
}

inline void addPolygonFill(vsg::Builder& builder,
                           vsg::Group& group,
                           const ClampedFeature& f,
                           const geo::Ecef& rtcCenter,
                           const vsg::vec4& fillColor){
  const auto mesh = triangulatePolygonFill(f);
  if (mesh.verts.empty() || mesh.indices.size() < 3) return;

  auto vertices = vsg::vec3Array::create(mesh.verts.size());
  auto normals = vsg::vec3Array::create(mesh.verts.size());
  for (size_t i = 0; i < mesh.verts.size(); ++i) {
    const auto e = geo::lonLatHeightToEcef(mesh.verts[i]);
    vertices->set(i, toLocalFloat(e, rtcCenter));
    // 相对坐标系下由 ECEF 位置方向近似外法线。
    const double len = std::sqrt(e.x * e.x + e.y * e.y + e.z * e.z);
    if (len > 1.0) normals->set(i, vsg::vec3{static_cast<float>(e.x / len),
                                             static_cast<float>(e.y / len),
                                             static_cast<float>(e.z / len)});
    else normals->set(i, vsg::vec3{0.f, 0.f, 1.f});
  }
  auto colors = vsg::vec4Array::create(1, fillColor);
  auto indices = vsg::uintArray::create(mesh.indices.size());
  for (size_t i = 0; i < mesh.indices.size(); ++i) indices->set(i, mesh.indices[i]);

  auto vid = vsg::VertexIndexDraw::create();
  vsg::DataList arrays;
  arrays.push_back(vertices);
  arrays.push_back(normals);
  arrays.push_back(colors);
  vid->assignArrays(arrays);
  vid->assignIndices(indices);
  vid->indexCount = static_cast<std::uint32_t>(indices->size());
  vid->instanceCount = 1;

  vsg::StateInfo fillState;
  fillState.lighting = false;
  fillState.blending = true;
  fillState.two_sided = true;
  auto sg = builder.createStateGroup(fillState);
  if (!sg) return;
  sg->addChild(vid);
  group.addChild(sg);
}

} // namespace detail

// 由相机相对坐标系中贴地要素构建无光照 VSG 叠加层（每要素采用 RTC 局部原点 + 双精度 MatrixTransform 防抖）。
inline vsg::ref_ptr<vsg::Node> buildVectorVsgNode(const std::vector<ClampedFeature>& features,
                                                 const geo::CameraRelativeOrigin& origin,
                                                 const VectorVsgOptions& opt = {}){
  auto options = vsg::Options::create();
  options->add(vsgXchange::all::create());
  options->setValue("culling", false);
  auto builder = vsg::Builder::create();
  builder->options = options;

  vsg::StateInfo state;
  state.lighting = false;

  auto group = vsg::Group::create();
  group->setValue("geo.layer", std::string("vector"));

  const vsg::vec4 pointColor = opt.overridePointColor ? opt.pointColor : vsg::vec4{1.f, 0.85f, 0.1f, 1.f};
  const vsg::vec4 lineColor = opt.overrideLineColor ? opt.lineColor : vsg::vec4{0.15f, 0.95f, 0.35f, 1.f};
  const vsg::vec4 polyColor = opt.overrideOutlineColor ? opt.outlineColor : vsg::vec4{0.2f, 0.55f, 1.f, 1.f};

  for (const auto& f : features) {
    if (f.kind == GeomKind::Point) {
      if (f.rings.empty() || f.rings[0].empty()) continue;
      const vsg::dvec3 relPos = detail::toRelDouble(f.rings[0][0], origin);
      vsg::GeometryInfo g;
      g.position = {0.f, 0.f, 0.f};
      g.dx = {opt.pointSizeM, 0.f, 0.f};
      g.dy = {0.f, opt.pointSizeM, 0.f};
      g.dz = {0.f, 0.f, opt.pointSizeM};
      g.color = pointColor;
      auto xform = vsg::MatrixTransform::create(vsg::translate(relPos));
      xform->addChild(builder->createBox(g, state));
      group->addChild(xform);
    } else if (f.kind == GeomKind::LineString) {
      if (f.rings.empty() || f.rings[0].size() < 2) continue;
      const geo::Ecef rtcCenter = detail::computeFeatureRtcCenter(f);
      const vsg::dvec3 relCenter{
        rtcCenter.x - origin.ecef.x,
        rtcCenter.y - origin.ecef.y,
        rtcCenter.z - origin.ecef.z,
      };
      auto xform = vsg::MatrixTransform::create(vsg::translate(relCenter));
      detail::addPolyline(*builder, *xform, state, f.rings[0], rtcCenter, false, opt.lineWidthM, lineColor);
      if (!xform->children.empty()) group->addChild(xform);
    } else if (f.kind == GeomKind::Polygon) {
      if (f.rings.empty()) continue;
      const geo::Ecef rtcCenter = detail::computeFeatureRtcCenter(f);
      const vsg::dvec3 relCenter{
        rtcCenter.x - origin.ecef.x,
        rtcCenter.y - origin.ecef.y,
        rtcCenter.z - origin.ecef.z,
      };
      auto xform = vsg::MatrixTransform::create(vsg::translate(relCenter));
      if (opt.fillPolygons) detail::addPolygonFill(*builder, *xform, f, rtcCenter, opt.fillColor);
      if (opt.drawOutline) {
        for (const auto& ring : f.rings)
          detail::addPolyline(*builder, *xform, state, ring, rtcCenter, true, opt.lineWidthM, polyColor);
      }
      if (!xform->children.empty()) group->addChild(xform);
    }
  }
  return group;
}

} // namespace vector
