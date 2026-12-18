#if GEOCLOUD_HAS_CESIUM
#include "cesium_gltf_mesh.h"
#include <CesiumGltf/AccessorView.h>
#include <CesiumGltfContent/GltfUtilities.h>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace geocloud::cesium_detail {

vsg::dmat4 toVsg(const glm::dmat4& m) {
  return vsg::dmat4{
      m[0][0], m[0][1], m[0][2], m[0][3],
      m[1][0], m[1][1], m[1][2], m[1][3],
      m[2][0], m[2][1], m[2][2], m[2][3],
      m[3][0], m[3][1], m[3][2], m[3][3]};
}

ImageData toBlockImage(const CesiumImage::ImageAsset& image) {
  if (image.compressedPixelFormat != CesiumImage::GpuCompressedPixelFormat::BC7_RGBA ||
      image.width <= 0 || image.height <= 0) return {};
  constexpr uint32_t block = 4;
  const uint32_t blocksX = (static_cast<uint32_t>(image.width) + block - 1) / block;
  const uint32_t blocksY = (static_cast<uint32_t>(image.height) + block - 1) / block;
  const size_t bytes = static_cast<size_t>(blocksX) * blocksY * sizeof(vsg::block128);
  size_t offset = 0;
  if (!image.mipPositions.empty()) {
    offset = image.mipPositions.front().byteOffset;
    if (image.mipPositions.front().byteSize < bytes) return {};
  }
  if (image.pixelData.size() < offset + bytes) {
    static std::atomic<int> rejected{0};
    if (rejected.fetch_add(1) == 0) {
      std::cout << "[CESIUM] BC7 image rejected " << image.width << "x" << image.height
                << " bytes=" << image.pixelData.size() << " need=" << bytes << std::endl;
    }
    return {};
  }
  auto out = vsg::block128Array2D::create(blocksX, blocksY);
  std::memcpy(out->dataPointer(), image.pixelData.data() + offset, bytes);
  out->properties.format = VK_FORMAT_BC7_UNORM_BLOCK;
  out->properties.blockWidth = block;
  out->properties.blockHeight = block;
  out->properties.mipLevels = 1;
  out->properties.origin = vsg::Origin::TOP_LEFT;
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1) == 0) {
    std::cout << "[CESIUM] tile texture stays BC7 " << image.width << "x" << image.height << std::endl;
  }
  return out;
}

ImageData toImageData(const CesiumImage::ImageAsset& image) {
  if (image.compressedPixelFormat != CesiumImage::GpuCompressedPixelFormat::NONE) {
    static std::atomic<int> loggedCompressed{0};
    if (loggedCompressed.fetch_add(1) == 0) {
      std::cout << "[CESIUM] compressed tile image format="
                << static_cast<int>(image.compressedPixelFormat) << " " << image.width << "x"
                << image.height << " bytes=" << image.pixelData.size() << std::endl;
    }
    return toBlockImage(image);
  }
  if (image.bytesPerChannel != 1 || image.width <= 0 || image.height <= 0 ||
      image.channels < 1 || image.channels > 4) return {};

  const size_t pixels = static_cast<size_t>(image.width) * image.height;
  if (image.pixelData.size() / image.channels < pixels) return {};
  auto out = vsg::ubvec4Array2D::create(image.width, image.height);
  out->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
  out->properties.origin = vsg::Origin::TOP_LEFT;
  if (image.channels == 4) {
    std::memcpy(out->dataPointer(), image.pixelData.data(), pixels * 4);
    return out;
  }
  const auto* src = reinterpret_cast<const std::uint8_t*>(image.pixelData.data());
  for (size_t i = 0; i < pixels; ++i, src += image.channels) {
    if (image.channels == 3) (*out)[i] = vsg::ubvec4{src[0], src[1], src[2], 255};
    else (*out)[i] = vsg::ubvec4{src[0], src[0], src[0], image.channels == 2 ? src[1] : std::uint8_t{255}};
  }
  return out;
}

template <typename T>
bool copyIndices(const CesiumGltf::Model& model, int32_t accessor, size_t vertices,
                 vsg::ref_ptr<vsg::uintArray>& indices) {
  CesiumGltf::AccessorView<T> view(model, accessor);
  if (view.status() != CesiumGltf::AccessorViewStatus::Valid || view.size() < 3) return false;
  auto out = vsg::uintArray::create(view.size());
  for (std::int64_t i = 0; i < view.size(); ++i) {
    if (view[i] >= vertices) return false;
    out->set(i, static_cast<std::uint32_t>(view[i]));
  }
  indices = out;
  return true;
}

vsg::ref_ptr<vsg::vec2Array> copyUv(const CesiumGltf::Model& model, int32_t accessor, std::int64_t count) {
  CesiumGltf::AccessorView<glm::vec2> uv(model, accessor);
  if (uv.status() != CesiumGltf::AccessorViewStatus::Valid || uv.size() != count) return {};
  auto out = vsg::vec2Array::create(count);
  for (std::int64_t i = 0; i < count; ++i) out->set(i, vsg::vec2{uv[i].x, uv[i].y});
  return out;
}

void appendPrimitive(const CesiumGltf::Model& model, const CesiumGltf::MeshPrimitive& primitive,
                     const glm::dmat4& nodeWorld, double originX, double originY, double originZ,
                     CpuMesh& mesh, std::unordered_map<int32_t, ImageData>& images) {
  if (static_cast<int>(primitive.mode) != 4) return;
  const auto position = primitive.attributes.find("POSITION");
  if (position == primitive.attributes.end()) return;
  const CesiumGltf::AccessorView<glm::vec3> positions(model, position->second);
  if (positions.status() != CesiumGltf::AccessorViewStatus::Valid || positions.size() < 3) return;

  PrimitiveMesh out;
  if (primitive.indices >= 0) {
    if (!copyIndices<std::uint32_t>(model, primitive.indices, positions.size(), out.indices) &&
        !copyIndices<std::uint16_t>(model, primitive.indices, positions.size(), out.indices) &&
        !copyIndices<std::uint8_t>(model, primitive.indices, positions.size(), out.indices)) return;
  } else {
    out.indices = vsg::uintArray::create(positions.size());
    for (std::int64_t i = 0; i < positions.size(); ++i) out.indices->set(i, static_cast<std::uint32_t>(i));
  }
  out.positions = vsg::vec3Array::create(positions.size());
  out.normals = vsg::vec3Array::create(positions.size(), vsg::vec3{0.f, 0.f, 1.f});
  out.baseUv = vsg::vec2Array::create(positions.size(), vsg::vec2{0.f, 0.f});

  out.nodeWorld = nodeWorld;
  const auto normal = primitive.attributes.find("NORMAL");
  std::optional<CesiumGltf::AccessorView<glm::vec3>> normals;
  if (normal != primitive.attributes.end()) normals.emplace(model, normal->second);
  const bool hasNormals = normals && normals->status() == CesiumGltf::AccessorViewStatus::Valid &&
                          normals->size() == positions.size();
  // 保持顶点与法线处于 glTF 节点局部小坐标空间（RTC），禁止将含 6378 km 平移的 nodeWorld 烘焙进 float32 顶点；
  // nodeWorld 在双精度 vsg::MatrixTransform(dmat4) 中与视图矩阵相消后再送 GPU，彻底消除近地地形抖动。
  for (std::int64_t i = 0; i < positions.size(); ++i) {
    const glm::vec3 p = positions[i];
    out.positions->set(i, vsg::vec3{p.x, p.y, p.z});
    if (hasNormals) {
      const glm::vec3 rawN = (*normals)[i];
      const float nLen = glm::length(rawN);
      const glm::vec3 n = nLen > 1e-6f ? (rawN / nLen) : glm::vec3(0.f, 0.f, 1.f);
      out.normals->set(i, vsg::vec3{n.x, n.y, n.z});
    }
  }
  if (!hasNormals) {
    // 量化网格地形与椭球瓦片往往不含 glTF NORMAL：
    // 先求每顶点精确椭球径向法线，再过滤垂直裙边（skirt）三角面并累加相对局部椭球面的坡度偏移，
    // 既消除高轨低 LOD 海洋瓦片边界接缝，又完整保留高山峻岭的立体光照起伏。
    const glm::dmat4 primRelative = mesh.relative * nodeWorld;
    const glm::dmat3 worldToLocalNormal = glm::transpose(glm::dmat3(primRelative));
    std::vector<glm::dvec3> radialLocal(positions.size(), glm::dvec3(0.0, 0.0, 1.0));
    for (size_t i = 0; i < positions.size(); ++i) {
      const auto& p = (*out.positions)[i];
      const glm::dvec4 world = primRelative * glm::dvec4(double(p.x), double(p.y), double(p.z), 1.0);
      const glm::dvec3 radial(world.x + originX, world.y + originY, world.z + originZ);
      const double rLen = glm::length(radial);
      const glm::dvec3 nWorld = rLen > 1e-6 ? (radial / rLen) : glm::dvec3(0.0, 0.0, 1.0);
      radialLocal[i] = glm::normalize(worldToLocalNormal * nWorld);
    }

    std::vector<glm::dvec3> accumDelta(positions.size(), glm::dvec3(0.0));
    std::vector<double> accumWeight(positions.size(), 0.0);
    const size_t idxCount = out.indices->size();
    for (size_t i = 0; i + 2 < idxCount; i += 3) {
      const std::uint32_t i0 = (*out.indices)[i];
      const std::uint32_t i1 = (*out.indices)[i + 1];
      const std::uint32_t i2 = (*out.indices)[i + 2];
      const auto& p0 = (*out.positions)[i0];
      const auto& p1 = (*out.positions)[i1];
      const auto& p2 = (*out.positions)[i2];
      const glm::dvec3 e1(double(p1.x - p0.x), double(p1.y - p0.y), double(p1.z - p0.z));
      const glm::dvec3 e2(double(p2.x - p0.x), double(p2.y - p0.y), double(p2.z - p0.z));
      const glm::dvec3 fn = glm::cross(e1, e2);
      const double area = glm::length(fn);
      if (area < 1e-12) continue;
      const glm::dvec3 faceDir = fn / area;
      const glm::dvec3 triRadialSum = radialLocal[i0] + radialLocal[i1] + radialLocal[i2];
      const double trLen = glm::length(triRadialSum);
      const glm::dvec3 triRadial = trLen > 1e-12 ? (triRadialSum / trLen) : radialLocal[i0];
      // 跳过近垂直的瓦片裙边（skirt）三角面，避免瓦片边缘法线外翻产生高轨棋盘网格
      if (glm::dot(faceDir, triRadial) < 0.25) continue;
      const glm::dvec3 delta = (faceDir - triRadial) * area;
      accumDelta[i0] += delta; accumWeight[i0] += area;
      accumDelta[i1] += delta; accumWeight[i1] += area;
      accumDelta[i2] += delta; accumWeight[i2] += area;
    }

    for (size_t i = 0; i < positions.size(); ++i) {
      glm::dvec3 n = radialLocal[i];
      if (accumWeight[i] > 1e-12) {
        n += accumDelta[i] / accumWeight[i];
      }
      const double nLen = glm::length(n);
      if (nLen > 1e-12) n /= nLen;
      else n = radialLocal[i];
      out.normals->set(i, vsg::vec3{float(n.x), float(n.y), float(n.z)});
    }
  }
  constexpr std::string_view overlayPrefix = "_CESIUMOVERLAY_";
  for (const auto& [name, accessor] : primitive.attributes) {
    if (std::string_view(name).starts_with(overlayPrefix)) {
      if (auto uv = copyUv(model, accessor, positions.size())) {
        out.overlayUv.emplace(std::atoi(name.c_str() + overlayPrefix.size()), uv);
      }
    }
  }

  if (const auto* material = CesiumGltf::Model::getSafe(&model.materials, primitive.material)) {
    out.twoSided = material->doubleSided;
    out.blending = material->alphaMode == "BLEND";
    if (const auto& pbr = material->pbrMetallicRoughness) {
      const auto& factor = pbr->baseColorFactor;
      if (factor.size() == 4) {
        out.baseColor = vsg::vec4{float(factor[0]), float(factor[1]), float(factor[2]), float(factor[3])};
      }
      if (const auto& base = pbr->baseColorTexture) {
        const auto uv = primitive.attributes.find("TEXCOORD_" + std::to_string(base->texCoord));
        const auto* texture = CesiumGltf::Model::getSafe(&model.textures, base->index);
        if (uv != primitive.attributes.end() && texture) {
          const auto* image = CesiumGltf::Model::getSafe(&model.images, texture->source);
          if (image && image->pAsset) {
            if (auto textureUv = copyUv(model, uv->second, positions.size())) {
              auto [entry, added] = images.try_emplace(texture->source);
              if (added) entry->second = toImageData(*image->pAsset);
              out.baseUv = textureUv;
              out.baseImage = entry->second;
            }
          }
        }
      }
    }
  }
  mesh.primitives.push_back(std::move(out));
}

std::unique_ptr<CpuMesh> extractMesh(const CesiumGltf::Model& model, const glm::dmat4& tileTransform,
                                     double originX, double originY, double originZ) {
  using CesiumGltfContent::GltfUtilities;
  auto mesh = std::make_unique<CpuMesh>();
  const glm::dmat4 rootTransform = GltfUtilities::applyGltfUpAxisTransform(
      model, GltfUtilities::applyRtcCenter(model, tileTransform));
  mesh->relative = rootTransform;
  mesh->relative[3].x -= originX;
  mesh->relative[3].y -= originY;
  mesh->relative[3].z -= originZ;
  std::unordered_map<int32_t, ImageData> images;
  model.forEachPrimitiveInScene(model.scene, [&](const CesiumGltf::Model& gltf, const CesiumGltf::Node&,
      const CesiumGltf::Mesh&, const CesiumGltf::MeshPrimitive& primitive, const glm::dmat4& nodeWorld) {
    appendPrimitive(gltf, primitive, nodeWorld, originX, originY, originZ, *mesh, images);
  });
  if (mesh->primitives.empty()) return {};
  // 若瓦片内所有 primitive 共用同一 nodeWorld（例如 Quantized-Mesh 地形），合并到瓦片级双精度矩阵以减少子变换节点。
  const glm::dmat4 firstNodeWorld = mesh->primitives.front().nodeWorld;
  const bool sharedNodeWorld = std::all_of(
      mesh->primitives.begin() + 1, mesh->primitives.end(),
      [&](const PrimitiveMesh& prim) { return prim.nodeWorld == firstNodeWorld; });
  if (sharedNodeWorld && firstNodeWorld != glm::dmat4(1.0)) {
    mesh->relative = rootTransform * firstNodeWorld;
    mesh->relative[3].x -= originX;
    mesh->relative[3].y -= originY;
    mesh->relative[3].z -= originZ;
    for (auto& prim : mesh->primitives) prim.nodeWorld = glm::dmat4(1.0);
  }
  return mesh;
}

ImageData blendOverWhite(const ImageData& src, float alpha) {
  if (!src || alpha >= 0.999f) return src;
  const auto pixels = src.cast<vsg::ubvec4Array2D>();
  if (!pixels || pixels->properties.format != VK_FORMAT_R8G8B8A8_UNORM) return src;
  const float a = std::clamp(alpha, 0.0f, 1.0f);
  const auto w = pixels->width();
  const auto h = pixels->height();
  auto out = vsg::ubvec4Array2D::create(w, h);
  out->properties = pixels->properties;
  const size_t n = static_cast<size_t>(w) * h;
  const auto* inPx = pixels->data();
  auto* outPx = out->data();
  for (size_t i = 0; i < n; ++i) {
    const float ea = a * (static_cast<float>(inPx[i].a) / 255.0f);
    const float inv = 255.0f * (1.0f - ea);
    outPx[i] = vsg::ubvec4{
        static_cast<uint8_t>(std::clamp(inv + static_cast<float>(inPx[i].r) * ea, 0.0f, 255.0f)),
        static_cast<uint8_t>(std::clamp(inv + static_cast<float>(inPx[i].g) * ea, 0.0f, 255.0f)),
        static_cast<uint8_t>(std::clamp(inv + static_cast<float>(inPx[i].b) * ea, 0.0f, 255.0f)),
        255};
  }
  return out;
}

vsg::ref_ptr<vsg::Group> drawTile(const std::vector<PrimitiveMesh>& primitives, ImageData raster,
                                  int32_t overlayId, glm::dvec2 offset, glm::dvec2 scale,
                                  float rasterAlpha, bool awaitingImagery) {
  auto builder = vsg::Builder::create();
  auto group = vsg::Group::create();
  ImageData blended = blendOverWhite(raster, rasterAlpha);
  for (const auto& primitive : primitives) {
    auto image = primitive.baseImage;
    auto uv = primitive.baseUv;
    auto color = primitive.baseColor;
    const auto mapped = primitive.overlayUv.find(overlayId);
    if (blended && mapped != primitive.overlayUv.end()) {
      image = blended;
      color = vsg::vec4{1.f, 1.f, 1.f, 1.f};
      uv = vsg::vec2Array::create(mapped->second->size());
      for (size_t i = 0; i < uv->size(); ++i) {
        const auto& p = (*mapped->second)[i];
        uv->set(i, vsg::vec2{float(p.x * scale.x + offset.x), float(1.0 - (p.y * scale.y + offset.y))});
      }
    } else if (!image && awaitingImagery && !primitive.overlayUv.empty()) {
      // 对齐 CesiumJS Globe.baseColor：影像尚未贴图前使用深海蓝底色过渡，避免刺眼白块
      color = vsg::vec4{0.05f, 0.12f, 0.24f, 1.f};
    }

    auto draw = vsg::VertexIndexDraw::create();
    auto colors = vsg::vec4Array::create(1, color);
    draw->assignArrays({primitive.positions, primitive.normals, uv, colors});
    draw->assignIndices(primitive.indices);
    draw->indexCount = static_cast<std::uint32_t>(primitive.indices->size());
    draw->instanceCount = 1;

    vsg::StateInfo state;
    state.lighting = true;
    state.two_sided = primitive.twoSided;
    state.blending = primitive.blending;
    state.image = image;
    if (auto stateGroup = builder->createStateGroup(state)) {
      // 降低地表默认镜面高光，避免卫星影像陆地/海洋出现塑料反光斑点
      for (auto& cmd : stateGroup->stateCommands) {
        if (auto* bds = cmd->cast<vsg::BindDescriptorSet>()) {
          if (!bds->descriptorSet) continue;
          for (auto& desc : bds->descriptorSet->descriptors) {
            if (auto* db = desc->cast<vsg::DescriptorBuffer>()) {
              for (auto& bi : db->bufferInfoList) {
                if (bi && bi->data) {
                  if (auto* pm = bi->data->cast<vsg::PhongMaterialValue>()) {
                    pm->value().diffuse.set(1.0f, 1.0f, 1.0f, 1.0f);
                    pm->value().specular.set(0.025f, 0.025f, 0.025f, 1.0f);
                    pm->value().shininess = 24.0f;
                  }
                }
              }
            }
          }
        }
      }
      stateGroup->addChild(draw);
      if (primitive.nodeWorld != glm::dmat4(1.0)) {
        auto nodeXform = vsg::MatrixTransform::create(toVsg(primitive.nodeWorld));
        nodeXform->addChild(stateGroup);
        group->addChild(nodeXform);
      } else {
        group->addChild(stateGroup);
      }
    }
  }
  return group;
}


} // namespace geocloud::cesium_detail
#endif
