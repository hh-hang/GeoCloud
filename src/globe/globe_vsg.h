#pragma once
#include "globe_mesh.h"
#include <vsg/all.h>
#include <vsgXchange/all.h>
#include <cstdint>
#include <vector>

namespace globe {

// 用 Builder 四边形（无光照）由地理瓦片网格构建 VSG 节点。
// 位置须已是相机相对/本地米。
// mesh.imageryDraped（顶点色）时，四边形色为三跨角平均值。
inline vsg::ref_ptr<vsg::Node> buildGlobeVsgNode(const std::vector<GlobeMesh>& meshes){
  auto options = vsg::Options::create();
  options->add(vsgXchange::all::create());
  options->setValue("culling", false);
  auto builder = vsg::Builder::create();
  builder->options = options;
  vsg::StateInfo state;
  state.lighting = false;
  auto group = vsg::Group::create();

  for (const auto& mesh : meshes) {
    const int n = mesh.gridN;
    if (n < 2) continue;
    auto idx = [&](int i, int j) {
      return static_cast<size_t>(j * n + i);
    };
    auto at = [&](size_t vi) {
      return vsg::vec3{
        mesh.positions[vi * 3 + 0],
        mesh.positions[vi * 3 + 1],
        mesh.positions[vi * 3 + 2]
      };
    };
    for (int j = 0; j < n - 1; ++j) {
      for (int i = 0; i < n - 1; ++i) {
        const size_t i00 = idx(i, j);
        const size_t i10 = idx(i + 1, j);
        const size_t i01 = idx(i, j + 1);
        const vsg::vec3 p00 = at(i00);
        const vsg::vec3 p10 = at(i10);
        const vsg::vec3 p01 = at(i01);
        vsg::GeometryInfo g;
        g.position = p00;
        g.dx = p10 - p00;
        g.dy = p01 - p00;
        g.dz = {0.f, 0.f, 0.f};
        if (hasVertexColors(mesh)) {
          float r0,g0,b0,a0, r1,g1,b1,a1, r2,g2,b2,a2;
          vertexColorRgba(mesh, i00, r0,g0,b0,a0);
          vertexColorRgba(mesh, i10, r1,g1,b1,a1);
          vertexColorRgba(mesh, i01, r2,g2,b2,a2);
          g.color = vsg::vec4{
            (r0 + r1 + r2) / 3.f,
            (g0 + g1 + g2) / 3.f,
            (b0 + b1 + b2) / 3.f,
            (a0 + a1 + a2) / 3.f
          };
        } else {
          const float t = 0.25f + 0.5f * static_cast<float>((mesh.id.x + mesh.id.y + mesh.id.level) % 5) / 5.f;
          g.color = vsg::vec4{0.15f, 0.35f + 0.2f * t, 0.55f, 1.f};
        }
        group->addChild(builder->createQuad(g, state));
      }
    }
  }
  return group;
}

// C4b：单共享漫反射纹理 + 逐顶点 UV（经纬映射）。无图或无 UV 时回退顶点色路径
//（与上行连读）
inline vsg::ref_ptr<vsg::Node> buildGlobeVsgNodeTextured(const std::vector<GlobeMesh>& meshes,
                                                        vsg::ref_ptr<vsg::ubvec4Array2D> image){
  if (!image) return buildGlobeVsgNode(meshes);

  bool anyUv = false;
  for (const auto& m : meshes) if (hasGpuUvs(m)) { anyUv = true; break; }
  if (!anyUv) return buildGlobeVsgNode(meshes);

  auto options = vsg::Options::create();
  options->add(vsgXchange::all::create());
  options->setValue("culling", false);
  auto builder = vsg::Builder::create();
  builder->options = options;

  vsg::StateInfo state;
  state.lighting = false;
  state.image = image;
  image->properties.origin = vsg::Origin::TOP_LEFT;

  // 统计顶点/索引数。
  size_t vertCount = 0, indexCount = 0;
  for (const auto& m : meshes) {
    if (!hasGpuUvs(m)) continue;
    vertCount += vertexCount(m);
    indexCount += m.indices.size();
  }
  if (vertCount == 0 || indexCount == 0) return buildGlobeVsgNode(meshes);

  auto vertices = vsg::vec3Array::create(vertCount);
  auto normals = vsg::vec3Array::create(vertCount);
  auto texcoords = vsg::vec2Array::create(vertCount);
  auto indices = vsg::uintArray::create(indexCount);
  auto colors = vsg::vec4Array::create(1, vsg::vec4{1.f, 1.f, 1.f, 1.f});

  size_t vBase = 0, iBase = 0;
  for (const auto& m : meshes) {
    if (!hasGpuUvs(m)) continue;
    const size_t nv = vertexCount(m);
    for (size_t vi = 0; vi < nv; ++vi) {
      vertices->set(vBase + vi, vsg::vec3{
        m.positions[vi * 3 + 0],
        m.positions[vi * 3 + 1],
        m.positions[vi * 3 + 2]
      });
      if (m.normals.size() >= (vi + 1) * 3) {
        normals->set(vBase + vi, vsg::vec3{
          m.normals[vi * 3 + 0],
          m.normals[vi * 3 + 1],
          m.normals[vi * 3 + 2]
        });
      } else {
        normals->set(vBase + vi, vsg::vec3{0.f, 0.f, 1.f});
      }
      texcoords->set(vBase + vi, vsg::vec2{m.uvs[vi * 2 + 0], m.uvs[vi * 2 + 1]});
    }
    for (size_t k = 0; k < m.indices.size(); ++k) {
      indices->set(iBase + k, static_cast<std::uint32_t>(vBase + m.indices[k]));
    }
    vBase += nv;
    iBase += m.indices.size();
  }

  auto vid = vsg::VertexIndexDraw::create();
  vsg::DataList arrays;
  arrays.push_back(vertices);
  arrays.push_back(normals);
  arrays.push_back(texcoords);
  arrays.push_back(colors);
  vid->assignArrays(arrays);
  vid->assignIndices(indices);
  vid->indexCount = static_cast<std::uint32_t>(indices->size());
  vid->instanceCount = 1;

  // createStateGroup 为 public；decorateAndCompileIfRequired 为 protected。
  auto stateGroup = builder->createStateGroup(state);
  if (!stateGroup) return buildGlobeVsgNode(meshes);
  stateGroup->addChild(vid);
  return stateGroup;
}

// 每块几何瓦片一张纹理。images 与 meshes 一一对应。
inline vsg::ref_ptr<vsg::Node> buildGlobeVsgNodesTextured(
    const std::vector<GlobeMesh>& meshes,
    const std::vector<vsg::ref_ptr<vsg::ubvec4Array2D>>& images) {
  auto group = vsg::Group::create();
  for (size_t i = 0; i < meshes.size(); ++i) {
    std::vector<GlobeMesh> one{meshes[i]};
    vsg::ref_ptr<vsg::ubvec4Array2D> image = i < images.size() ? images[i] : vsg::ref_ptr<vsg::ubvec4Array2D>{};
    group->addChild(buildGlobeVsgNodeTextured(one, image));
  }
  return group;
}

} // namespace globe
