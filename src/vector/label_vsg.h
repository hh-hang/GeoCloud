#pragma once
#include "label.h"
#include "label_bake.h"
#include "../geo/camera_relative_origin.h"
#include "../geo/geo_transform.h"
#include <vsg/all.h>
#include <vsgXchange/all.h>
#include <cmath>
#include <cstring>
#include <vector>

namespace vector {

struct LabelVsgOptions {
  float heightM = 12.f; // 标注四边形世界高度
  float extraLiftM = 2.f;
  // 为真时四边形正对相机：cameraRight / cameraUp 为 ECEF 单位向量。
  bool faceCamera = false;
  geo::Ecef cameraRight{};
  geo::Ecef cameraUp{};
};

namespace detail {

inline vsg::vec3 enuDeltaToRel(const geo::Enu& enu, double lonDeg, double latDeg){
  const geo::Ecef d = geo::enuToEcefDelta(enu, lonDeg, latDeg);
  return vsg::vec3{
    static_cast<float>(d.x),
    static_cast<float>(d.y),
    static_cast<float>(d.z)
  };
}

} // namespace detail

// 为贴地标注锚点构建纹理四边形（每标注一纹理）。
inline vsg::ref_ptr<vsg::Node> buildLabelBillboards(FontFace& font,
                                                   const std::vector<LabelAnchor>& labels,
                                                   const geo::CameraRelativeOrigin& origin,
                                                   const LabelVsgOptions& opt = {}){
  auto options = vsg::Options::create();
  options->add(vsgXchange::all::create());
  options->setValue("culling", false);
  auto builder = vsg::Builder::create();
  builder->options = options;

  auto group = vsg::Group::create();
  group->setValue("geo.layer", std::string("labels"));

  for (const auto& a : labels) {
    if (a.text.empty()) continue;
    BakedLabel baked;
    try {
      baked = bakeLabelTexture(font, a.text);
    } catch (...) {
      continue;
    }
    if (baked.width < 1 || baked.height < 1 || baked.rgba.empty()) continue;

    auto image = vsg::ubvec4Array2D::create(
      static_cast<uint32_t>(baked.width), static_cast<uint32_t>(baked.height));
    image->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
    image->properties.origin = vsg::Origin::TOP_LEFT;
    std::memcpy(image->dataPointer(), baked.rgba.data(), baked.rgba.size());

    vsg::StateInfo state;
    state.lighting = false;
    state.blending = true;
    state.image = image;

    const float aspect = static_cast<float>(baked.width) / static_cast<float>(baked.height);
    const float h = opt.heightM;
    const float w = h * aspect;

    geo::LonLatHeight llh = a.llh;
    llh.h += opt.extraLiftM;
    const geo::Ecef anchorEcef = geo::lonLatHeightToEcef(llh);
    const vsg::dvec3 relAnchor{
      anchorEcef.x - origin.ecef.x,
      anchorEcef.y - origin.ecef.y,
      anchorEcef.z - origin.ecef.z,
    };
    vsg::vec3 dx;
    vsg::vec3 dy;
    if (opt.faceCamera) {
      dx = vsg::vec3{
        static_cast<float>(opt.cameraRight.x * w),
        static_cast<float>(opt.cameraRight.y * w),
        static_cast<float>(opt.cameraRight.z * w)};
      dy = vsg::vec3{
        static_cast<float>(opt.cameraUp.x * h),
        static_cast<float>(opt.cameraUp.y * h),
        static_cast<float>(opt.cameraUp.z * h)};
    } else {
      dx = detail::enuDeltaToRel({w, 0, 0}, llh.lonDeg, llh.latDeg);
      dy = detail::enuDeltaToRel({0, 0, h}, llh.lonDeg, llh.latDeg);
    }

    vsg::GeometryInfo g;
    // 顶点保持在 RTC 局部原点附近，双精度平移留在 MatrixTransform(dmat4) 中消除大坐标 float32 抖动。
    g.position = -dx * 0.5f; // 四边形底边中心在锚点
    g.dx = dx;
    g.dy = dy;
    g.dz = {0.f, 0.f, 0.f};
    g.color = vsg::vec4{1.f, 1.f, 1.f, 1.f};
    auto xform = vsg::MatrixTransform::create(vsg::translate(relAnchor));
    xform->addChild(builder->createQuad(g, state));
    group->addChild(xform);
  }
  return group;
}

} // namespace vector
