#pragma once
#include "../geo/entity_shapes.h"
#include "../vector/polygon_fill.h"
#include "../vector/screen_primitive.h"
#include "../vector/vector_vsg.h"
#include <vsg/all.h>
#include <vsgXchange/all.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace geocloud::mesh {

struct Solid {
  std::vector<vsg::vec3> verts;
  std::vector<std::uint32_t> indices;
  std::uint32_t add(const vsg::vec3& p) {
    verts.push_back(p);
    return static_cast<std::uint32_t>(verts.size() - 1);
  }
  void tri(std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    indices.push_back(a);
    indices.push_back(b);
    indices.push_back(c);
  }
  void quad(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
    tri(a, b, c);
    tri(a, c, d);
  }
};

inline vsg::vec3 cameraPoint(const geo::Ecef& p, const geo::CameraRelativeOrigin& origin) {
  return {static_cast<float>(p.x - origin.ecef.x), static_cast<float>(p.y - origin.ecef.y), static_cast<float>(p.z - origin.ecef.z)};
}

inline vsg::ref_ptr<vsg::Node> drawSolid(const Solid& solid, const vsg::vec4& color) {
  if (solid.indices.size() < 3 || solid.verts.empty()) return {};
  auto vertices = vsg::vec3Array::create(solid.verts.size());
  auto normals = vsg::vec3Array::create(solid.verts.size(), vsg::vec3{0.f, 0.f, 1.f});
  for (size_t i = 0; i < solid.verts.size(); ++i) vertices->set(i, solid.verts[i]);
  auto colors = vsg::vec4Array::create(1, color);
  auto indices = vsg::uintArray::create(solid.indices.size());
  for (size_t i = 0; i < solid.indices.size(); ++i) indices->set(i, solid.indices[i]);
  auto draw = vsg::VertexIndexDraw::create();
  vsg::DataList arrays;
  arrays.push_back(vertices);
  arrays.push_back(normals);
  arrays.push_back(colors);
  draw->assignArrays(arrays);
  draw->assignIndices(indices);
  draw->indexCount = static_cast<std::uint32_t>(indices->size());
  draw->instanceCount = 1;
  auto options = vsg::Options::create();
  options->add(vsgXchange::all::create());
  auto builder = vsg::Builder::create();
  builder->options = options;
  vsg::StateInfo state;
  state.lighting = false;
  state.blending = color.a < 0.999f;
  state.two_sided = true;
  auto group = builder->createStateGroup(state);
  if (!group) return {};
  group->addChild(draw);
  return group;
}

inline std::vector<std::vector<geo::LonLatHeight>> ringsFrom(const Entity& e, bool top) {
  std::vector<std::vector<geo::LonLatHeight>> rings;
  std::vector<std::uint32_t> counts = e.ringCounts;
  const size_t total = e.positions.size() / 3;
  if (counts.empty() && total >= 3) counts.push_back(static_cast<std::uint32_t>(total));
  if (top && e.topHeights.size() < total) throw std::runtime_error("extrusion-unresolved");
  size_t cursor = 0;
  for (std::uint32_t count : counts) {
    std::vector<geo::LonLatHeight> ring;
    for (std::uint32_t i = 0; i < count && cursor < total; ++i, ++cursor) {
      const double height = top ? e.topHeights[cursor] : e.positions[cursor * 3 + 2];
      ring.push_back({e.positions[cursor * 3], e.positions[cursor * 3 + 1], height});
    }
    if (ring.size() >= 3) rings.push_back(std::move(ring));
  }
  return rings;
}

inline void addCap(Solid& solid, const std::vector<std::vector<geo::LonLatHeight>>& rings, const geo::CameraRelativeOrigin& origin) {
  const auto mesh = vector::triangulatePolygonFill(rings);
  if (mesh.indices.size() < 3) return;
  const auto base = static_cast<std::uint32_t>(solid.verts.size());
  for (const auto& vert : mesh.verts) solid.add(cameraPoint(geo::lonLatHeightToEcef(vert), origin));
  for (std::uint32_t index : mesh.indices) solid.indices.push_back(base + index);
}

inline void addWalls(Solid& solid, const std::vector<std::vector<geo::LonLatHeight>>& bottom,
                     const std::vector<std::vector<geo::LonLatHeight>>& top, const geo::CameraRelativeOrigin& origin) {
  const size_t rings = std::min(bottom.size(), top.size());
  for (size_t r = 0; r < rings; ++r) {
    const size_t count = std::min(bottom[r].size(), top[r].size());
    if (count < 3) continue;
    const auto base = static_cast<std::uint32_t>(solid.verts.size());
    for (size_t i = 0; i < count; ++i) solid.add(cameraPoint(geo::lonLatHeightToEcef(bottom[r][i]), origin));
    const auto topBase = static_cast<std::uint32_t>(solid.verts.size());
    for (size_t i = 0; i < count; ++i) solid.add(cameraPoint(geo::lonLatHeightToEcef(top[r][i]), origin));
    for (size_t i = 0; i < count; ++i) {
      const size_t j = (i + 1) % count;
      solid.quad(base + static_cast<std::uint32_t>(i), base + static_cast<std::uint32_t>(j),
                 topBase + static_cast<std::uint32_t>(j), topBase + static_cast<std::uint32_t>(i));
    }
  }
}

inline vsg::ref_ptr<vsg::Node> drawLines(const std::vector<vector::ClampedFeature>& lines, const geo::CameraRelativeOrigin& origin,
                                        const vsg::vec4& color, float widthM) {
  if (lines.empty()) return {};
  vector::VectorVsgOptions opt;
  opt.fillPolygons = false;
  opt.drawOutline = false;
  opt.overrideLineColor = true;
  opt.lineColor = color;
  opt.lineWidthM = widthM;
  return vector::buildVectorVsgNode(lines, origin, opt);
}

inline vector::ClampedFeature lineOf(std::vector<geo::LonLatHeight> points, bool closed) {
  vector::ClampedFeature feature;
  feature.kind = vector::GeomKind::LineString;
  if (closed && !points.empty()) points.push_back(points.front());
  feature.rings.push_back(std::move(points));
  return feature;
}

inline vsg::ref_ptr<vsg::Node> buildSolidEntityNode(const Entity& e, const geo::CameraRelativeOrigin& origin,
                                                   const vsg::vec4& fill, const vsg::vec4& outline,
                                                   int viewportWidth, int viewportHeight) {
  Solid solid;
  std::vector<vector::ClampedFeature> lines;
  const float widthM = static_cast<float>(std::clamp(e.style.width, 0.05, 5000.0));
  const bool footprint = e.kind == EntityKind::Polygon || e.kind == EntityKind::Rectangle || e.kind == EntityKind::Ellipse;
  if (footprint) {
    const auto bottom = ringsFrom(e, false);
    const auto top = ringsFrom(e, true);
    if (e.fill) {
      addCap(solid, bottom, origin);
      addCap(solid, top, origin);
      addWalls(solid, bottom, top, origin);
    }
    if (e.outline) {
      for (const auto& ring : bottom) lines.push_back(lineOf(ring, true));
      for (const auto& ring : top) lines.push_back(lineOf(ring, true));
      const size_t rings = std::min(bottom.size(), top.size());
      for (size_t r = 0; r < rings; ++r) {
        const size_t count = std::min(bottom[r].size(), top[r].size());
        const size_t step = std::max<size_t>(1, count / 4);
        for (size_t i = 0; i < count; i += step) lines.push_back(lineOf({bottom[r][i], top[r][i]}, false));
      }
    }
  } else {
    const geo::ModelFrame frame = geo::modelFrame(e.lon, e.lat, e.orientation.x, e.orientation.y, e.orientation.z, 1, 1, 1);
    const geo::Ecef at = geo::lonLatHeightToEcef({e.lon, e.lat, e.heightM});
    const double sx = e.scale.x, sy = e.scale.y, sz = e.scale.z;
    auto place = [&](double x, double y, double z) {
      const geo::Ecef p{
        at.x + frame.x.x * x + frame.y.x * y + frame.z.x * z,
        at.y + frame.x.y * x + frame.y.y * y + frame.z.y * z,
        at.z + frame.x.z * x + frame.y.z * y + frame.z.z * z
      };
      return cameraPoint(p, origin);
    };
    auto geographic = [&](double x, double y, double z) {
      const geo::Ecef p{
        at.x + frame.x.x * x + frame.y.x * y + frame.z.x * z,
        at.y + frame.x.y * x + frame.y.y * y + frame.z.y * z,
        at.z + frame.x.z * x + frame.y.z * y + frame.z.z * z
      };
      return geo::ecefToLonLatHeight(p);
    };
    if (e.kind == EntityKind::Box) {
      const double hx = e.dimensions.x * sx * 0.5;
      const double hy = e.dimensions.y * sy * 0.5;
      const double hz = e.dimensions.z * sz * 0.5;
      vsg::vec3 corner[8];
      geo::LonLatHeight llh[8];
      for (int i = 0; i < 8; ++i) {
        const double x = (i & 1) ? hx : -hx;
        const double y = (i & 2) ? hy : -hy;
        const double z = (i & 4) ? hz : -hz;
        corner[i] = place(x, y, z);
        llh[i] = geographic(x, y, z);
      }
      if (e.fill) {
        const auto base = solid.add(corner[0]);
        for (int i = 1; i < 8; ++i) solid.add(corner[i]);
        const int faces[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
        for (const auto& face : faces) solid.quad(base + face[0], base + face[1], base + face[2], base + face[3]);
      }
      if (e.outline) {
        const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (const auto& edge : edges) lines.push_back(lineOf({llh[edge[0]], llh[edge[1]]}, false));
      }
    } else if (e.kind == EntityKind::Cylinder) {
      constexpr int slices = 32;
      const double length = e.dimensions.x * sz;
      const double bottomX = e.dimensions.y * sx;
      const double bottomY = e.dimensions.y * sy;
      const double topX = e.dimensions.z * sx;
      const double topY = e.dimensions.z * sy;
      std::vector<std::uint32_t> bottom(slices), top(slices);
      std::vector<geo::LonLatHeight> bottomLlh, topLlh;
      for (int i = 0; i < slices; ++i) {
        const double theta = (6.283185307179586 * i) / slices;
        const double c = std::cos(theta), s = std::sin(theta);
        bottom[i] = solid.add(place(c * bottomX, s * bottomY, -length * 0.5));
        top[i] = solid.add(place(c * topX, s * topY, length * 0.5));
        bottomLlh.push_back(geographic(c * bottomX, s * bottomY, -length * 0.5));
        topLlh.push_back(geographic(c * topX, s * topY, length * 0.5));
      }
      if (e.fill) {
        for (int i = 0; i < slices; ++i) {
          const int j = (i + 1) % slices;
          solid.quad(bottom[i], bottom[j], top[j], top[i]);
          if (bottomX > 0 || bottomY > 0) solid.tri(bottom[0], bottom[j], bottom[i]);
          if (topX > 0 || topY > 0) solid.tri(top[0], top[i], top[j]);
        }
      }
      if (e.outline) {
        if (bottomX > 0 || bottomY > 0) lines.push_back(lineOf(bottomLlh, true));
        if (topX > 0 || topY > 0) lines.push_back(lineOf(topLlh, true));
        for (int i = 0; i < slices; i += slices / 4) lines.push_back(lineOf({bottomLlh[i], topLlh[i]}, false));
      }
    } else {
      constexpr int stacks = 12;
      constexpr int slices = 24;
      const double rx = e.dimensions.x * sx;
      const double ry = e.dimensions.y * sy;
      const double rz = e.dimensions.z * sz;
      std::vector<std::uint32_t> index((stacks + 1) * slices);
      for (int stack = 0; stack <= stacks; ++stack) {
        const double phi = 3.141592653589793 * stack / stacks;
        const double z = std::cos(phi) * rz;
        const double ring = std::sin(phi);
        for (int slice = 0; slice < slices; ++slice) {
          const double theta = 6.283185307179586 * slice / slices;
          index[stack * slices + slice] = solid.add(place(ring * std::cos(theta) * rx, ring * std::sin(theta) * ry, z));
        }
      }
      if (e.fill) {
        for (int stack = 0; stack < stacks; ++stack) {
          for (int slice = 0; slice < slices; ++slice) {
            const int next = (slice + 1) % slices;
            solid.quad(index[stack * slices + slice], index[stack * slices + next],
                       index[(stack + 1) * slices + next], index[(stack + 1) * slices + slice]);
          }
        }
      }
      if (e.outline) {
        for (int slice = 0; slice < slices; slice += slices / 4) {
          std::vector<geo::LonLatHeight> meridian;
          for (int stack = 0; stack <= stacks; ++stack) {
            const double phi = 3.141592653589793 * stack / stacks;
            const double theta = 6.283185307179586 * slice / slices;
            meridian.push_back(geographic(std::sin(phi) * std::cos(theta) * rx, std::sin(phi) * std::sin(theta) * ry, std::cos(phi) * rz));
          }
          lines.push_back(lineOf(std::move(meridian), false));
        }
      }
    }
    if (!e.fill) {
      solid.verts.clear();
      solid.indices.clear();
    }
  }
  auto root = vsg::Group::create();
  if (e.fill) {
    if (auto shaded = drawSolid(solid, fill)) root->addChild(shaded);
  }
  if (e.outline) {
    if (e.widthIsPixels) {
      std::vector<vector::ScreenStroke> strokes;
      for (const auto& feature : lines) {
        if (feature.rings.empty()) continue;
        vector::ScreenStroke stroke;
        stroke.points = feature.rings[0];
        strokes.push_back(std::move(stroke));
      }
      if (auto wire = vector::buildScreenLines(strokes, origin, static_cast<float>(e.style.width), outline, viewportWidth, viewportHeight))
        root->addChild(wire);
    } else if (auto wire = drawLines(lines, origin, outline, widthM)) {
      root->addChild(wire);
    }
  }
  if (root->children.empty()) throw std::runtime_error("entity-build-failed");
  return root;
}

} // namespace geocloud::mesh
