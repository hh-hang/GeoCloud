#pragma once
#if GEOCLOUD_HAS_CESIUM

#include "../geo/geo_pick.h"
#include <CesiumGltf/Model.h>
#include <CesiumImage/ImageAsset.h>
#include <CesiumRasterOverlays/RasterOverlayTile.h>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <vsg/all.h>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace geocloud::cesium_detail {

using ImageData = vsg::ref_ptr<vsg::Data>;

struct PrimitiveMesh {
  vsg::ref_ptr<vsg::vec3Array> positions;
  vsg::ref_ptr<vsg::vec3Array> normals;
  vsg::ref_ptr<vsg::uintArray> indices;
  std::unordered_map<int32_t, vsg::ref_ptr<vsg::vec2Array>> overlayUv;
  vsg::ref_ptr<vsg::vec2Array> baseUv;
  ImageData baseImage;
  vsg::vec4 baseColor{1.f, 1.f, 1.f, 1.f};
  glm::dmat4 nodeWorld{1.0};
  bool twoSided = false;
  bool blending = false;
};

struct CpuMesh {
  std::vector<PrimitiveMesh> primitives;
  glm::dmat4 relative{1.0};
};

struct TileNode {
  vsg::ref_ptr<vsg::MatrixTransform> xform;
  std::vector<PrimitiveMesh> primitives;
  vsg::ref_ptr<vsg::Group> base;
  const CesiumRasterOverlays::RasterOverlayTile* imageryTile = nullptr;
  ImageData rasterImage;
  int32_t rasterCoordId = -1;
  glm::dvec2 rasterTranslation{};
  glm::dvec2 rasterScale{1.0};
  geo::WorldAabb bounds;
};

vsg::dmat4 toVsg(const glm::dmat4& m);
ImageData toImageData(const CesiumImage::ImageAsset& image);
std::unique_ptr<CpuMesh> extractMesh(const CesiumGltf::Model& model, const glm::dmat4& tileTransform,
                                     double originX, double originY, double originZ);
vsg::ref_ptr<vsg::Group> drawTile(const std::vector<PrimitiveMesh>& primitives, ImageData raster = {},
                                  int32_t overlayId = -1, glm::dvec2 offset = {}, glm::dvec2 scale = glm::dvec2(1.0),
                                  float rasterAlpha = 1.0f, bool awaitingImagery = false);

} // namespace geocloud::cesium_detail
#endif
