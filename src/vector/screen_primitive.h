#pragma once
#include "../geo/camera_relative_origin.h"
#include <vsg/all.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

// 点、图标和像素宽的线按当前画面的像素尺寸展开，缩放时屏幕大小不变。
// 米制线宽仍走世界空间方管。视口宽高写进着色器常量，与这一帧的编码分辨率一致。
namespace vector {

struct ScreenStroke {
  std::vector<geo::LonLatHeight> points;
  bool closed = false;
};

namespace screen_detail {

inline constexpr const char* kPointVert = R"glsl(
#version 450
layout(push_constant) uniform PushConstants {
    mat4 projection;
    mat4 modelView;
} pc;
layout(constant_id = 0) const float kViewportWidth = 1920.0;
layout(constant_id = 1) const float kViewportHeight = 1080.0;
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec2 inCorner;
layout(location = 3) in float inPixelSize;
layout(location = 0) out vec4 vColor;
layout(location = 1) out vec2 vCorner;
void main() {
    vec4 clip = pc.projection * pc.modelView * vec4(inPosition, 1.0);
    vec2 ndc = inCorner * (inPixelSize * 0.5) * vec2(2.0 / kViewportWidth, 2.0 / kViewportHeight);
    clip.xy += ndc * clip.w;
    gl_Position = clip;
    vColor = inColor;
    vCorner = inCorner;
}
)glsl";

inline constexpr const char* kPointFrag = R"glsl(
#version 450
layout(constant_id = 2) const int kCircle = 0;
layout(location = 0) in vec4 vColor;
layout(location = 1) in vec2 vCorner;
layout(location = 0) out vec4 outColor;
void main() {
    if (kCircle == 1 && dot(vCorner, vCorner) > 1.0) discard;
    outColor = vColor;
}
)glsl";

inline constexpr const char* kLineVert = R"glsl(
#version 450
layout(push_constant) uniform PushConstants {
    mat4 projection;
    mat4 modelView;
} pc;
layout(constant_id = 0) const float kViewportWidth = 1920.0;
layout(constant_id = 1) const float kViewportHeight = 1080.0;
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inPrev;
layout(location = 2) in vec3 inNext;
layout(location = 3) in vec4 inColor;
layout(location = 4) in vec2 inSideWidth;
layout(location = 0) out vec4 vColor;
vec2 screenOf(vec3 p) {
    vec4 clip = pc.projection * pc.modelView * vec4(p, 1.0);
    float w = abs(clip.w) < 1e-4 ? 1e-4 : clip.w;
    return (clip.xy / w) * vec2(kViewportWidth, kViewportHeight) * 0.5;
}
void main() {
    vec4 clip = pc.projection * pc.modelView * vec4(inPosition, 1.0);
    vec2 sPrev = screenOf(inPrev);
    vec2 sPos = screenOf(inPosition);
    vec2 sNext = screenOf(inNext);
    vec2 dirIn = sPos - sPrev;
    vec2 dirOut = sNext - sPos;
    float lenIn = length(dirIn);
    float lenOut = length(dirOut);
    vec2 n = vec2(0.0, 1.0);
    float miter = 1.0;
    if (lenIn > 0.01 && lenOut > 0.01) {
        vec2 a = dirIn / lenIn;
        vec2 b = dirOut / lenOut;
        vec2 na = vec2(-a.y, a.x);
        vec2 nb = vec2(-b.y, b.x);
        vec2 sum = na + nb;
        float sl = length(sum);
        if (sl > 0.05) {
            n = sum / sl;
            miter = clamp(1.0 / max(dot(n, na), 0.25), 0.0, 4.0);
        } else {
            n = na;
        }
    } else if (lenOut > 0.01) {
        vec2 b = dirOut / lenOut;
        n = vec2(-b.y, b.x);
    } else if (lenIn > 0.01) {
        vec2 a = dirIn / lenIn;
        n = vec2(-a.y, a.x);
    }
    vec2 offsetPx = n * inSideWidth.x * (inSideWidth.y * 0.5) * miter;
    vec2 ndc = offsetPx * vec2(2.0 / kViewportWidth, 2.0 / kViewportHeight);
    clip.xy += ndc * clip.w;
    gl_Position = clip;
    vColor = inColor;
}
)glsl";

inline constexpr const char* kLineFrag = R"glsl(
#version 450
layout(location = 0) in vec4 vColor;
layout(location = 0) out vec4 outColor;
void main() { outColor = vColor; }
)glsl";

enum class Kind { Circle = 0, Quad = 1, Line = 2 };

struct Pipe {
  vsg::ref_ptr<vsg::BindGraphicsPipeline> bind;
  vsg::ref_ptr<vsg::PipelineLayout> layout;
};

inline Pipe makePipeline(int width, int height, Kind kind) {
  const int w = std::max(width, 1);
  const int h = std::max(height, 1);
  vsg::ref_ptr<vsg::ShaderStage> vert;
  vsg::ref_ptr<vsg::ShaderStage> frag;
  vsg::VertexInputState::Bindings bindings;
  vsg::VertexInputState::Attributes attributes;
  if (kind == Kind::Line) {
    vert = vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", kLineVert);
    frag = vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", kLineFrag);
    bindings = {
      {0, sizeof(vsg::vec3), VK_VERTEX_INPUT_RATE_VERTEX},
      {1, sizeof(vsg::vec3), VK_VERTEX_INPUT_RATE_VERTEX},
      {2, sizeof(vsg::vec3), VK_VERTEX_INPUT_RATE_VERTEX},
      {3, sizeof(vsg::vec4), VK_VERTEX_INPUT_RATE_VERTEX},
      {4, sizeof(vsg::vec2), VK_VERTEX_INPUT_RATE_VERTEX},
    };
    attributes = {
      {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
      {1, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
      {2, 2, VK_FORMAT_R32G32B32_SFLOAT, 0},
      {3, 3, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
      {4, 4, VK_FORMAT_R32G32_SFLOAT, 0},
    };
  } else {
    vert = vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", kPointVert);
    frag = vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", kPointFrag);
    frag->specializationConstants[2] = vsg::intValue::create(kind == Kind::Circle ? 1 : 0);
    bindings = {
      {0, sizeof(vsg::vec3), VK_VERTEX_INPUT_RATE_VERTEX},
      {1, sizeof(vsg::vec4), VK_VERTEX_INPUT_RATE_VERTEX},
      {2, sizeof(vsg::vec2), VK_VERTEX_INPUT_RATE_VERTEX},
      {3, sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX},
    };
    attributes = {
      {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
      {1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
      {2, 2, VK_FORMAT_R32G32_SFLOAT, 0},
      {3, 3, VK_FORMAT_R32_SFLOAT, 0},
    };
  }
  vert->specializationConstants[0] = vsg::floatValue::create(static_cast<float>(w));
  vert->specializationConstants[1] = vsg::floatValue::create(static_cast<float>(h));

  auto layout = vsg::PipelineLayout::create(
    vsg::DescriptorSetLayouts{},
    vsg::PushConstantRanges{{VK_SHADER_STAGE_VERTEX_BIT, 0, 128}});
  auto raster = vsg::RasterizationState::create();
  raster->cullMode = VK_CULL_MODE_NONE;
  raster->depthBiasEnable = VK_TRUE;
  raster->depthBiasConstantFactor = 2.0f;
  raster->depthBiasSlopeFactor = 1.5f;
  auto depth = vsg::DepthStencilState::create();
  depth->depthTestEnable = VK_TRUE;
  depth->depthWriteEnable = VK_TRUE;
  depth->depthCompareOp = VK_COMPARE_OP_GREATER;
  auto blend = vsg::ColorBlendState::create();
  VkPipelineColorBlendAttachmentState att{};
  att.blendEnable = VK_TRUE;
  att.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  att.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  att.colorBlendOp = VK_BLEND_OP_ADD;
  att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  att.alphaBlendOp = VK_BLEND_OP_ADD;
  att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  blend->attachments = {att};
  auto pipeline = vsg::GraphicsPipeline::create(
    layout,
    vsg::ShaderStages{vert, frag},
    vsg::GraphicsPipelineStates{
      vsg::VertexInputState::create(bindings, attributes),
      vsg::InputAssemblyState::create(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST),
      vsg::ViewportState::create(0, 0, static_cast<uint32_t>(w), static_cast<uint32_t>(h)),
      raster,
      vsg::MultisampleState::create(),
      depth,
      blend,
    },
    0);
  Pipe pipe;
  pipe.layout = layout;
  pipe.bind = vsg::BindGraphicsPipeline::create(pipeline);
  return pipe;
}

inline const Pipe& pipelineFor(int width, int height, Kind kind) {
  struct Key {
    int w;
    int h;
    int kind;
    bool operator<(const Key& rhs) const {
      if (w != rhs.w) return w < rhs.w;
      if (h != rhs.h) return h < rhs.h;
      return kind < rhs.kind;
    }
  };
  static std::mutex mu;
  static std::map<Key, Pipe> cache;
  const Key key{std::max(width, 1), std::max(height, 1), static_cast<int>(kind)};
  std::lock_guard<std::mutex> lock(mu);
  auto found = cache.find(key);
  if (found == cache.end()) found = cache.emplace(key, makePipeline(key.w, key.h, kind)).first;
  return found->second;
}

class ScreenDraw : public vsg::Inherit<vsg::Node, ScreenDraw> {
public:
  vsg::ref_ptr<vsg::MatrixTransform> xform;
  vsg::ref_ptr<vsg::BindGraphicsPipeline> bind;
  vsg::ref_ptr<vsg::PipelineLayout> layout;
  vsg::ref_ptr<vsg::VertexIndexDraw> draw;

  void traverse(vsg::Visitor& visitor) override {
    if (bind) bind->accept(visitor);
    if (draw) draw->accept(visitor);
  }
  void traverse(vsg::ConstVisitor& visitor) const override {
    if (bind) bind->accept(visitor);
    if (draw) draw->accept(visitor);
  }
  void traverse(vsg::RecordTraversal& visitor) const override {
    if (!bind || !draw || !layout || !xform) return;
    auto state = visitor.getState();
    if (!state || !state->_commandBuffer) return;
    state->modelviewMatrixStack.push(*xform);
    state->push(vsg::ref_ptr<vsg::StateCommand>(bind));
    state->record();
    auto& cb = *state->_commandBuffer;
    const vsg::mat4 proj(state->projectionMatrixStack.top());
    const vsg::mat4 modelView(state->modelviewMatrixStack.top());
    const VkPipelineLayout pipeLayout = layout->vk(cb.deviceID);
    vkCmdPushConstants(cb, pipeLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(proj), proj.data());
    vkCmdPushConstants(cb, pipeLayout, VK_SHADER_STAGE_VERTEX_BIT, sizeof(proj), sizeof(modelView), modelView.data());
    draw->record(cb);
    state->pop(vsg::ref_ptr<vsg::StateCommand>(bind));
    state->modelviewMatrixStack.pop();
    state->projectionMatrixStack.dirty = true;
    state->modelviewMatrixStack.dirty = true;
  }
};

inline bool samePlace(const geo::LonLatHeight& a, const geo::LonLatHeight& b) {
  const geo::Ecef ea = geo::lonLatHeightToEcef(a);
  const geo::Ecef eb = geo::lonLatHeightToEcef(b);
  const double dx = ea.x - eb.x, dy = ea.y - eb.y, dz = ea.z - eb.z;
  return dx * dx + dy * dy + dz * dz < 0.01;
}

inline vsg::vec3 localOf(const geo::LonLatHeight& llh, const geo::Ecef& rtc) {
  const geo::Ecef e = geo::lonLatHeightToEcef(llh);
  return {static_cast<float>(e.x - rtc.x), static_cast<float>(e.y - rtc.y), static_cast<float>(e.z - rtc.z)};
}

inline vsg::ref_ptr<vsg::Node> finishDraw(const Pipe& pipe, const vsg::dvec3& relCenter,
                                         const vsg::DataList& arrays, vsg::ref_ptr<vsg::uintArray> indices) {
  if (!indices || indices->empty()) return {};
  auto draw = vsg::VertexIndexDraw::create();
  draw->assignArrays(arrays);
  draw->assignIndices(indices);
  draw->indexCount = static_cast<std::uint32_t>(indices->size());
  draw->instanceCount = 1;
  auto node = ScreenDraw::create();
  node->xform = vsg::MatrixTransform::create(vsg::translate(relCenter));
  node->bind = pipe.bind;
  node->layout = pipe.layout;
  node->draw = draw;
  return node;
}

} // namespace screen_detail

inline vsg::ref_ptr<vsg::Node> buildScreenMarker(const geo::LonLatHeight& at, float pixelSize, const vsg::vec4& color,
                                                bool circle, const geo::CameraRelativeOrigin& origin,
                                                int viewportWidth, int viewportHeight) {
  if (!(pixelSize > 0.f) || !std::isfinite(pixelSize)) return {};
  const auto& pipe = screen_detail::pipelineFor(viewportWidth, viewportHeight,
                                                circle ? screen_detail::Kind::Circle : screen_detail::Kind::Quad);
  const geo::Ecef ecef = geo::lonLatHeightToEcef(at);
  const vsg::dvec3 rel{ecef.x - origin.ecef.x, ecef.y - origin.ecef.y, ecef.z - origin.ecef.z};
  auto positions = vsg::vec3Array::create(4, vsg::vec3{0.f, 0.f, 0.f});
  auto colors = vsg::vec4Array::create(4, color);
  auto corners = vsg::vec2Array::create(4);
  corners->set(0, {-1.f, -1.f});
  corners->set(1, {1.f, -1.f});
  corners->set(2, {1.f, 1.f});
  corners->set(3, {-1.f, 1.f});
  auto sizes = vsg::floatArray::create(4, pixelSize);
  auto indices = vsg::uintArray::create(6);
  const std::uint32_t idx[6] = {0, 1, 2, 0, 2, 3};
  for (int i = 0; i < 6; ++i) indices->set(i, idx[i]);
  return screen_detail::finishDraw(pipe, rel, {positions, colors, corners, sizes}, indices);
}

inline vsg::ref_ptr<vsg::Node> buildScreenLines(const std::vector<ScreenStroke>& strokes, const geo::CameraRelativeOrigin& origin,
                                               float widthPx, const vsg::vec4& color,
                                               int viewportWidth, int viewportHeight) {
  if (!(widthPx > 0.f) || !std::isfinite(widthPx)) return {};
  struct Stroke {
    std::vector<geo::LonLatHeight> points;
    bool closed = false;
  };
  std::vector<Stroke> ready;
  double sx = 0, sy = 0, sz = 0;
  size_t count = 0;
  for (const auto& stroke : strokes) {
    std::vector<geo::LonLatHeight> points = stroke.points;
    bool closed = stroke.closed;
    if (points.size() >= 2 && screen_detail::samePlace(points.front(), points.back())) {
      points.pop_back();
      closed = true;
    }
    if (points.size() < 2) continue;
    if (closed && points.size() < 3) closed = false;
    for (const auto& p : points) {
      const geo::Ecef e = geo::lonLatHeightToEcef(p);
      sx += e.x; sy += e.y; sz += e.z; ++count;
    }
    ready.push_back({std::move(points), closed});
  }
  if (ready.empty() || count == 0) return {};
  const double inv = 1.0 / static_cast<double>(count);
  const geo::Ecef rtc{sx * inv, sy * inv, sz * inv};
  size_t vertCount = 0;
  size_t indexCount = 0;
  for (const auto& stroke : ready) {
    const size_t n = stroke.points.size();
    vertCount += n * 2;
    indexCount += (stroke.closed ? n : n - 1) * 6;
  }
  auto positions = vsg::vec3Array::create(vertCount);
  auto prevs = vsg::vec3Array::create(vertCount);
  auto nexts = vsg::vec3Array::create(vertCount);
  auto colors = vsg::vec4Array::create(vertCount, color);
  auto sides = vsg::vec2Array::create(vertCount);
  auto indices = vsg::uintArray::create(indexCount);
  size_t v = 0;
  size_t i = 0;
  for (const auto& stroke : ready) {
    const size_t n = stroke.points.size();
    const auto base = static_cast<std::uint32_t>(v);
    std::vector<vsg::vec3> local(n);
    for (size_t p = 0; p < n; ++p) local[p] = screen_detail::localOf(stroke.points[p], rtc);
    for (size_t p = 0; p < n; ++p) {
      const size_t prev = stroke.closed ? (p + n - 1) % n : (p == 0 ? 0 : p - 1);
      const size_t next = stroke.closed ? (p + 1) % n : (p + 1 == n ? p : p + 1);
      for (int side = 0; side < 2; ++side) {
        positions->set(v, local[p]);
        prevs->set(v, local[prev]);
        nexts->set(v, local[next]);
        sides->set(v, {side == 0 ? -1.f : 1.f, widthPx});
        ++v;
      }
    }
    const size_t segments = stroke.closed ? n : n - 1;
    for (size_t s = 0; s < segments; ++s) {
      const std::uint32_t a = base + static_cast<std::uint32_t>(s * 2);
      const std::uint32_t b = base + static_cast<std::uint32_t>(((s + 1) % n) * 2);
      const std::uint32_t tri[6] = {a, a + 1, b, a + 1, b + 1, b};
      for (std::uint32_t id : tri) indices->set(i++, id);
    }
  }
  const auto& pipe = screen_detail::pipelineFor(viewportWidth, viewportHeight, screen_detail::Kind::Line);
  const vsg::dvec3 rel{rtc.x - origin.ecef.x, rtc.y - origin.ecef.y, rtc.z - origin.ecef.z};
  return screen_detail::finishDraw(pipe, rel, {positions, prevs, nexts, colors, sides}, indices);
}

} // namespace vector
