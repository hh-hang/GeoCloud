// 物理大气、天文星历与多级 HDR Bloom 参考公开学术论文实现（无任何闭源引擎源码）：
// - Schneider, A. & Vos, N. (SIGGRAPH 2015 / GPU Pro 7): Real-Time Volumetric Cloudscapes (Perlin-Worley & Beer-Powder)
// - Hillaire, S. (SIGGRAPH 2016 / EGSR 2020): A Scalable and Production Ready Sky, Atmosphere and Cloud Rendering Technique
// - Bruneton, E. (2017): Precomputed Atmospheric Scattering
// - Jendersie, J. & d'Eon, E. (EGSR 2023): An Approximate Mie Scattering Function for Fog and Cloud Rendering (HG + Draine)
// - Jimenez, J. (SIGGRAPH 2014): Next Generation Post Processing in Call of Duty: Advanced Warfare (13-tap Bloom)
// - Mitchell, K. (GPU Gems 3, Ch. 13, 2007): Volumetric Light Scattering as a Post-Process (Light Shafts)
// - Chapman, J. (2012): Pseudo Lens Flare & Diffraction Starburst
// - Reinhard, E. et al. (2002): Photographic Tone Reproduction / Log-Luminance Auto Exposure
// - Narkowicz, K. (2015): ACES Filmic Tone Mapping Curve
// - Meeus, J.: Astronomical Algorithms (Solar / Lunar Ephemeris & GMST)
#include "atmosphere.h"
#include "atmosphere.h"
#include "atmosphere_lut.h"
#include "atmosphere_shaders.h"
#include "../geo/ephemeris.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace geocloud {
namespace {
using namespace atmosphere_shaders;
using Vec3d = AtmVec3d;
constexpr double kPi = kAtmPi;
constexpr double kRBottom = kAtmRBottom;
constexpr double kRTop = kAtmRTop;
constexpr double kWgsA = kAtmWgsA;
constexpr double kWgsB = kAtmWgsB;

vsg::ref_ptr<vsg::RenderPass> makeHdrRenderPass(vsg::Device* device, bool additiveLoad) {
  vsg::AttachmentDescription ca{};
  ca.format = VK_FORMAT_R16G16B16A16_SFLOAT;
  ca.samples = VK_SAMPLE_COUNT_1_BIT;
  ca.loadOp = additiveLoad ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  ca.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  ca.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  ca.initialLayout = additiveLoad ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
  ca.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

  vsg::SubpassDescription sp;
  sp.colorAttachments.push_back({0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});

  vsg::SubpassDependency depIn{};
  depIn.srcSubpass = VK_SUBPASS_EXTERNAL;
  depIn.dstSubpass = 0;
  depIn.srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  depIn.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  depIn.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  depIn.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | (additiveLoad ? VK_ACCESS_COLOR_ATTACHMENT_READ_BIT : 0);
  // LUT、历史重投影和跨分辨率采样会访问其他像素，不能使用仅按区域同步的依赖。
  depIn.dependencyFlags = 0;

  vsg::SubpassDependency depOut{};
  depOut.srcSubpass = 0;
  depOut.dstSubpass = VK_SUBPASS_EXTERNAL;
  depOut.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  depOut.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  depOut.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  depOut.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  depOut.dependencyFlags = 0;

  return vsg::RenderPass::create(
      device, vsg::RenderPass::Attachments{ca},
      vsg::RenderPass::Subpasses{sp},
      vsg::RenderPass::Dependencies{depIn, depOut});
}

vsg::ref_ptr<vsg::Group> makeFullscreenDraw(int width, int height,
                                            const vsg::ref_ptr<vsg::ShaderStage>& vertStage,
                                            const std::string& fragSource,
                                            const vsg::DescriptorSetLayoutBindings& bindings,
                                            const vsg::Descriptors& descriptors,
                                            bool additiveBlend) {
  vsg::DescriptorSetLayouts setLayouts;
  vsg::ref_ptr<vsg::DescriptorSet> descSet;
  if (!bindings.empty()) {
    auto setLayout = vsg::DescriptorSetLayout::create(bindings);
    descSet = vsg::DescriptorSet::create(setLayout, descriptors);
    setLayouts.push_back(setLayout);
  }
  auto pipelineLayout = vsg::PipelineLayout::create(setLayouts, vsg::PushConstantRanges{});
  auto fragStage = vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main", fragSource);

  auto raster = vsg::RasterizationState::create();
  raster->cullMode = VK_CULL_MODE_NONE;
  auto depthState = vsg::DepthStencilState::create();
  depthState->depthTestEnable = VK_FALSE;
  depthState->depthWriteEnable = VK_FALSE;
  auto blend = vsg::ColorBlendState::create();
  if (additiveBlend) {
    VkPipelineColorBlendAttachmentState att{};
    att.blendEnable = VK_TRUE;
    att.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    att.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
    att.colorBlendOp = VK_BLEND_OP_ADD;
    att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    att.alphaBlendOp = VK_BLEND_OP_ADD;
    att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    blend->attachments = {att};
  } else {
    blend->configureAttachments(false);
  }

  vsg::GraphicsPipelineStates states{
      vsg::VertexInputState::create(),
      vsg::InputAssemblyState::create(),
      vsg::ViewportState::create(0, 0, width, height),
      raster,
      vsg::MultisampleState::create(),
      depthState,
      blend,
  };
  auto pipeline = vsg::GraphicsPipeline::create(
      pipelineLayout, vsg::ShaderStages{vertStage, fragStage}, states, 0);

  auto stateGroup = vsg::StateGroup::create();
  stateGroup->add(vsg::BindGraphicsPipeline::create(pipeline));
  if (descSet) {
    stateGroup->add(vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, descSet));
  }
  stateGroup->addChild(vsg::Draw::create(3, 1, 0, 0));

  auto group = vsg::Group::create();
  group->addChild(stateGroup);
  return group;
}

vsg::ref_ptr<vsg::RenderGraph> appendFullscreenGraph(const vsg::ref_ptr<vsg::Group>& cg,
                                                     const vsg::ref_ptr<vsg::Framebuffer>& fb,
                                                     int width, int height,
                                                     const vsg::ref_ptr<vsg::Node>& node) {
  auto rg = vsg::RenderGraph::create();
  rg->framebuffer = fb;
  rg->renderArea = {{0, 0}, {uint32_t(width), uint32_t(height)}};
  auto cam = vsg::Camera::create(
      vsg::Orthographic::create(-1.0, 1.0, -1.0, 1.0, -1.0, 1.0),
      vsg::LookAt::create(),
      vsg::ViewportState::create(0, 0, width, height));
  auto view = vsg::View::create(cam, node, vsg::ViewFeatures(0));
  rg->addChild(view);
  cg->addChild(rg);
  return rg;
}

} // namespace

AtmospherePass::AtmospherePass(vsg::Device* device,
                               int width, int height,
                               const vsg::ref_ptr<vsg::ImageView>& sceneColorView,
                               const vsg::ref_ptr<vsg::ImageView>& sceneDepthView,
                               const vsg::ref_ptr<vsg::Framebuffer>& finalFramebuffer,
                               const vsg::ref_ptr<vsg::CommandGraph>& commandGraph) {
  uniformData_ = vsg::vec4Array::create(25);
  uniformData_->properties.dataVariance = vsg::DYNAMIC_DATA;
  for (size_t i = 0; i < 24; ++i) uniformData_->set(i, vsg::vec4{0.f, 0.f, 0.f, 0.f});

  auto linearSampler = vsg::Sampler::create();
  linearSampler->magFilter = VK_FILTER_LINEAR;
  linearSampler->minFilter = VK_FILTER_LINEAR;
  linearSampler->addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  linearSampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

  auto repeat3dSampler = vsg::Sampler::create();
  repeat3dSampler->magFilter = VK_FILTER_LINEAR;
  repeat3dSampler->minFilter = VK_FILTER_LINEAR;
  repeat3dSampler->addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  repeat3dSampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  repeat3dSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;

  auto repeat2dSampler = vsg::Sampler::create();
  repeat2dSampler->magFilter = VK_FILTER_LINEAR;
  repeat2dSampler->minFilter = VK_FILTER_LINEAR;
  repeat2dSampler->addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  repeat2dSampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;

  auto skyViewSampler = vsg::Sampler::create();
  skyViewSampler->magFilter = VK_FILTER_LINEAR;
  skyViewSampler->minFilter = VK_FILTER_LINEAR;
  skyViewSampler->addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  skyViewSampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

  auto depthSampler = vsg::Sampler::create();
  depthSampler->magFilter = VK_FILTER_NEAREST;
  depthSampler->minFilter = VK_FILTER_NEAREST;
  depthSampler->addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  depthSampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

  auto makeHdrImage = [&](int w, int h) {
    auto im = vsg::Image::create();
    im->format = VK_FORMAT_R16G16B16A16_SFLOAT;
    im->extent = {uint32_t(w), uint32_t(h), 1};
    im->mipLevels = 1;
    im->arrayLayers = 1;
    im->usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    return im;
  };

  auto hdrPass = makeHdrRenderPass(device, false);
  auto bloomUpPass = makeHdrRenderPass(device, true);

  hdrImage_ = makeHdrImage(width, height);
  hdrView_ = vsg::createImageView(device, hdrImage_, VK_IMAGE_ASPECT_COLOR_BIT);
  if (!hdrView_) throw std::runtime_error("VSG HDR atmosphere attachment allocation failed");
  hdrFramebuffer_ = vsg::Framebuffer::create(hdrPass, vsg::ImageViews{hdrView_}, width, height, 1);

  constexpr int kBloomMips = 6;
  std::array<int, kBloomMips> mipW{};
  std::array<int, kBloomMips> mipH{};
  int curW = width;
  int curH = height;
  for (int i = 0; i < kBloomMips; ++i) {
    curW = std::max(1, curW / 2);
    curH = std::max(1, curH / 2);
    mipW[i] = curW;
    mipH[i] = curH;
    auto img = makeHdrImage(curW, curH);
    auto view = vsg::createImageView(device, img, VK_IMAGE_ASPECT_COLOR_BIT);
    if (!view) throw std::runtime_error("VSG HDR bloom mip allocation failed");
    bloomImages_.push_back(img);
    bloomViews_.push_back(view);
    bloomDownFramebuffers_.push_back(vsg::Framebuffer::create(hdrPass, vsg::ImageViews{view}, curW, curH, 1));
    bloomUpFramebuffers_.push_back(vsg::Framebuffer::create(bloomUpPass, vsg::ImageViews{view}, curW, curH, 1));
  }

  auto vertStage = vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main", kAtmosphereVert);
  const vsg::DescriptorSetLayoutBindings singleSamplerBinding{
      {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
  };

  auto transImgShared = vsg::ImageInfo::create(linearSampler, cachedTransmittanceLut(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  auto multiImgShared = vsg::ImageInfo::create(linearSampler, cachedMultiScatLut(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  auto weatherImgShared = vsg::ImageInfo::create(repeat2dSampler, cachedCloudWeather2D(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

  // Pass 1a：Hillaire (EGSR 2020) 实时 Sky-View LUT（192x108 RGBA16F，地平线非线性加密）
  constexpr int kSkyViewW = 192;
  constexpr int kSkyViewH = 108;
  skyViewImage_ = makeHdrImage(kSkyViewW, kSkyViewH);
  skyViewView_ = vsg::createImageView(device, skyViewImage_, VK_IMAGE_ASPECT_COLOR_BIT);
  if (!skyViewView_) throw std::runtime_error("VSG Sky-View LUT attachment allocation failed");
  skyViewFramebuffer_ = vsg::Framebuffer::create(hdrPass, vsg::ImageViews{skyViewView_}, kSkyViewW, kSkyViewH, 1);
  {
    auto node = makeFullscreenDraw(
        kSkyViewW, kSkyViewH, vertStage, std::string(kAtmosphereLutCommon) + kSkyViewLutFrag,
        {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        },
        {
            vsg::DescriptorImage::create(transImgShared, 0),
            vsg::DescriptorImage::create(multiImgShared, 1),
            vsg::DescriptorBuffer::create(uniformData_, 2),
        },
        false);
    appendFullscreenGraph(commandGraph, skyViewFramebuffer_, kSkyViewW, kSkyViewH, node);
  }
  auto skyViewImgShared = vsg::ImageInfo::create(skyViewSampler, skyViewView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

  // Pass 1b：Hillaire (EGSR 2020) 空气透视 3D LUT（16 切片 x 32x32 打包为 512x32 RGBA16F）
  constexpr int kApW = 512;
  constexpr int kApH = 32;
  aerialPerspImage_ = makeHdrImage(kApW, kApH);
  aerialPerspView_ = vsg::createImageView(device, aerialPerspImage_, VK_IMAGE_ASPECT_COLOR_BIT);
  if (!aerialPerspView_) throw std::runtime_error("VSG Aerial Perspective LUT attachment allocation failed");
  aerialPerspFramebuffer_ = vsg::Framebuffer::create(hdrPass, vsg::ImageViews{aerialPerspView_}, kApW, kApH, 1);
  {
    auto node = makeFullscreenDraw(
        kApW, kApH, vertStage, std::string(kAtmosphereLutCommon) + kAerialPerspLutFrag,
        {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        },
        {
            vsg::DescriptorImage::create(transImgShared, 0),
            vsg::DescriptorImage::create(multiImgShared, 1),
            vsg::DescriptorBuffer::create(uniformData_, 2),
        },
        false);
    appendFullscreenGraph(commandGraph, aerialPerspFramebuffer_, kApW, kApH, node);
  }
  auto aerialPerspImgShared = vsg::ImageInfo::create(linearSampler, aerialPerspView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

  // Pass 2：近地 3D 体积云（半分辨率追踪 + 首帧历史布局初始化 + 时域重投影降噪 + 历史回写）
  const int cloudW = std::max(1, width / 2);
  const int cloudH = std::max(1, height / 2);
  cloudRawImage_ = makeHdrImage(cloudW, cloudH);
  cloudRawView_ = vsg::createImageView(device, cloudRawImage_, VK_IMAGE_ASPECT_COLOR_BIT);
  if (!cloudRawView_) throw std::runtime_error("VSG raw volumetric cloud attachment allocation failed");
  cloudRawFramebuffer_ = vsg::Framebuffer::create(hdrPass, vsg::ImageViews{cloudRawView_}, cloudW, cloudH, 1);

  cloudImage_ = makeHdrImage(cloudW, cloudH);
  cloudView_ = vsg::createImageView(device, cloudImage_, VK_IMAGE_ASPECT_COLOR_BIT);
  if (!cloudView_) throw std::runtime_error("VSG resolved volumetric cloud attachment allocation failed");
  cloudFramebuffer_ = vsg::Framebuffer::create(hdrPass, vsg::ImageViews{cloudView_}, cloudW, cloudH, 1);

  cloudHistoryImage_ = makeHdrImage(cloudW, cloudH);
  cloudHistoryView_ = vsg::createImageView(device, cloudHistoryImage_, VK_IMAGE_ASPECT_COLOR_BIT);
  if (!cloudHistoryView_) throw std::runtime_error("VSG volumetric cloud history attachment allocation failed");
  cloudHistoryFramebuffer_ = vsg::Framebuffer::create(hdrPass, vsg::ImageViews{cloudHistoryView_}, cloudW, cloudH, 1);

  // Pass 2a：仅首帧运行一次，把 cloudHistoryImage_ 安全转换至 SHADER_READ_ONLY_OPTIMAL
  {
    auto initNode = makeFullscreenDraw(cloudW, cloudH, vertStage, kCloudInitHistoryFrag, {}, {}, false);
    auto initGroup = vsg::Group::create();
    appendFullscreenGraph(initGroup, cloudHistoryFramebuffer_, cloudW, cloudH, initNode);
    initCloudHistorySwitch_ = vsg::Switch::create();
    initCloudHistorySwitch_->addChild(true, initGroup);
    commandGraph->addChild(initCloudHistorySwitch_);
  }

  auto cloudPasses = vsg::Group::create();
  cloudPassSwitch_ = vsg::Switch::create();
  cloudPassSwitch_->addChild(true, cloudPasses);
  commandGraph->addChild(cloudPassSwitch_);
  auto depthImgShared = vsg::ImageInfo::create(depthSampler, sceneDepthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);

  // 全球天气只在低分辨率图集中计算一次，主射线和阴影查询复用结果。
  constexpr int kWeatherW = 1024;
  constexpr int kWeatherH = 512;
  auto globalWeatherImage = makeHdrImage(kWeatherW, kWeatherH);
  auto globalWeatherView = vsg::createImageView(device, globalWeatherImage, VK_IMAGE_ASPECT_COLOR_BIT);
  if (!globalWeatherView) throw std::runtime_error("VSG global weather allocation failed");
  auto globalWeatherFramebuffer = vsg::Framebuffer::create(hdrPass, vsg::ImageViews{globalWeatherView}, kWeatherW, kWeatherH, 1);
  auto globalWeatherInfo = vsg::ImageInfo::create(skyViewSampler, globalWeatherView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  {
    auto node = makeFullscreenDraw(kWeatherW, kWeatherH, vertStage,
        std::string(kGlobalWeatherFrag) + kCloudCoordinates + kGlobalWeatherMain,
        {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        },
        {
            vsg::DescriptorImage::create(weatherImgShared, 0),
            vsg::DescriptorBuffer::create(uniformData_, 1),
        }, false);
    appendFullscreenGraph(cloudPasses, globalWeatherFramebuffer, kWeatherW, kWeatherH, node);
  }

  // Pass 2b：近地 3D 体积云光线步进 -> cloudRawFramebuffer_
  {
    auto base3dImg = vsg::ImageInfo::create(repeat3dSampler, cachedCloudNoise(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto node = makeFullscreenDraw(
        cloudW, cloudH, vertStage, std::string(kCloudRaymarchFragPart1) + kCloudCoordinates + kCloudWeather + kCloudRaymarchFragPart2,
        {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        },
        {
            vsg::DescriptorImage::create(depthImgShared, 0),
            vsg::DescriptorImage::create(transImgShared, 1),
            vsg::DescriptorImage::create(base3dImg, 2),
            vsg::DescriptorImage::create(weatherImgShared, 3),
            vsg::DescriptorImage::create(skyViewImgShared, 4),
            vsg::DescriptorImage::create(aerialPerspImgShared, 5),
            vsg::DescriptorBuffer::create(uniformData_, 6),
            vsg::DescriptorImage::create(globalWeatherInfo, 7),
        },
        false);
    appendFullscreenGraph(cloudPasses, cloudRawFramebuffer_, cloudW, cloudH, node);
  }

  // Pass 2c：时域重投影降噪 -> cloudFramebuffer_
  {
    auto rawImg = vsg::ImageInfo::create(linearSampler, cloudRawView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto histImg = vsg::ImageInfo::create(linearSampler, cloudHistoryView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto node = makeFullscreenDraw(
        cloudW, cloudH, vertStage, kCloudResolveFrag,
        {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        },
        {
            vsg::DescriptorImage::create(rawImg, 0),
            vsg::DescriptorImage::create(histImg, 1),
            vsg::DescriptorImage::create(depthImgShared, 2),
            vsg::DescriptorBuffer::create(uniformData_, 3),
        },
        false);
    appendFullscreenGraph(cloudPasses, cloudFramebuffer_, cloudW, cloudH, node);
  }

  // Pass 2d：保存当前帧已降噪云图到 cloudHistoryFramebuffer_ 供下一帧重投影
  {
    auto resolvedImg = vsg::ImageInfo::create(linearSampler, cloudView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto node = makeFullscreenDraw(
        cloudW, cloudH, vertStage, kCloudCopyFrag,
        singleSamplerBinding,
        {vsg::DescriptorImage::create(resolvedImg, 0)},
        false);
    appendFullscreenGraph(cloudPasses, cloudHistoryFramebuffer_, cloudW, cloudH, node);
  }

  // Pass 3：全屏物理大气（Sky-View LUT + Aerial Perspective LUT）+ 双边上采样体积云合成 -> HDR RGBA16F
  {
    auto colorImg = vsg::ImageInfo::create(linearSampler, sceneColorView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto cloudImg = vsg::ImageInfo::create(linearSampler, cloudView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto node = makeFullscreenDraw(
        width, height, vertStage, std::string(kAtmosphereFragPart1) + kCloudCoordinates + kCloudWeather + kAtmosphereFragPart2,
        {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        },
        {
            vsg::DescriptorImage::create(colorImg, 0),
            vsg::DescriptorImage::create(depthImgShared, 1),
            vsg::DescriptorImage::create(transImgShared, 2),
            vsg::DescriptorImage::create(multiImgShared, 3),
            vsg::DescriptorBuffer::create(uniformData_, 4),
            vsg::DescriptorImage::create(cloudImg, 5),
            vsg::DescriptorImage::create(weatherImgShared, 6),
            vsg::DescriptorImage::create(skyViewImgShared, 7),
            vsg::DescriptorImage::create(aerialPerspImgShared, 8),
            vsg::DescriptorImage::create(globalWeatherInfo, 9),
        },
        false);
    appendFullscreenGraph(commandGraph, hdrFramebuffer_, width, height, node);
  }

  // Pass 3a：Jimenez 2014 6 级降采样金字塔（Mip 0 做 Karis 软阈值高亮提取，Mip 1..5 能量守恒 13-tap）
  for (int i = 0; i < kBloomMips; ++i) {
    auto srcView = (i == 0) ? hdrView_ : bloomViews_[i - 1];
    auto srcImg = vsg::ImageInfo::create(linearSampler, srcView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto node = makeFullscreenDraw(
        mipW[i], mipH[i], vertStage,
        (i == 0) ? kBloomPrefilterFrag : kBloomDownsampleFrag,
        singleSamplerBinding,
        {vsg::DescriptorImage::create(srcImg, 0)},
        false);
    appendFullscreenGraph(commandGraph, bloomDownFramebuffers_[i], mipW[i], mipH[i], node);
  }

  // Pass 3b：Jimenez 2014 3x3 Tent 滤波逐级叠加升采样（Mip 5 -> 4 -> ... -> 0）
  for (int i = kBloomMips - 2; i >= 0; --i) {
    auto srcImg = vsg::ImageInfo::create(linearSampler, bloomViews_[i + 1], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto node = makeFullscreenDraw(
        mipW[i], mipH[i], vertStage, kBloomUpsampleFrag,
        singleSamplerBinding,
        {vsg::DescriptorImage::create(srcImg, 0)},
        true);
    appendFullscreenGraph(commandGraph, bloomUpFramebuffers_[i], mipW[i], mipH[i], node);
  }

  // Pass 3c：屏幕空间丁达尔光束（半分辨率 RGBA16F）
  const int lsW = std::max(1, width / 2);
  const int lsH = std::max(1, height / 2);
  lightShaftsImage_ = makeHdrImage(lsW, lsH);
  lightShaftsView_ = vsg::createImageView(device, lightShaftsImage_, VK_IMAGE_ASPECT_COLOR_BIT);
  if (!lightShaftsView_) throw std::runtime_error("VSG light shafts attachment allocation failed");
  lightShaftsFramebuffer_ = vsg::Framebuffer::create(hdrPass, vsg::ImageViews{lightShaftsView_}, lsW, lsH, 1);
  {
    auto depthInfo = vsg::ImageInfo::create(depthSampler, sceneDepthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    auto cloudInfo = vsg::ImageInfo::create(linearSampler, cloudView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto node = makeFullscreenDraw(
        lsW, lsH, vertStage, kLightShaftsFrag,
        {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        },
        {
            vsg::DescriptorImage::create(depthInfo, 0),
            vsg::DescriptorImage::create(cloudInfo, 1),
            vsg::DescriptorBuffer::create(uniformData_, 2),
        },
        false);
    appendFullscreenGraph(commandGraph, lightShaftsFramebuffer_, lsW, lsH, node);
  }

  // Pass 3d：HDR 对数亮度统计（32x18 RGBA16F，用于自动曝光）
  lumaImage_ = makeHdrImage(32, 18);
  lumaView_ = vsg::createImageView(device, lumaImage_, VK_IMAGE_ASPECT_COLOR_BIT);
  if (!lumaView_) throw std::runtime_error("VSG auto-exposure luma attachment allocation failed");
  lumaFramebuffer_ = vsg::Framebuffer::create(hdrPass, vsg::ImageViews{lumaView_}, 32, 18, 1);
  {
    auto hdrInfo = vsg::ImageInfo::create(linearSampler, hdrView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto node = makeFullscreenDraw(
        32, 18, vertStage, kLumaDownFrag,
        singleSamplerBinding,
        {vsg::DescriptorImage::create(hdrInfo, 0)},
        false);
    appendFullscreenGraph(commandGraph, lumaFramebuffer_, 32, 18, node);
  }

  // Pass 4：最终 HDR + 多级太阳 Bloom + 丁达尔光束 + 光学星芒/镜头光晕 + 自动曝光 + ACES 合成 -> 输出帧缓冲
  {
    auto hdrInfo = vsg::ImageInfo::create(linearSampler, hdrView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto bloomInfo = vsg::ImageInfo::create(linearSampler, bloomViews_[0], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto bloomMidInfo = vsg::ImageInfo::create(linearSampler, bloomViews_[2], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto lsInfo = vsg::ImageInfo::create(linearSampler, lightShaftsView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto lumaInfo = vsg::ImageInfo::create(linearSampler, lumaView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    auto depthInfo = vsg::ImageInfo::create(depthSampler, sceneDepthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    auto node = makeFullscreenDraw(
        width, height, vertStage, kCompositeFrag,
        {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        },
        {
            vsg::DescriptorImage::create(hdrInfo, 0),
            vsg::DescriptorImage::create(bloomInfo, 1),
            vsg::DescriptorImage::create(bloomMidInfo, 2),
            vsg::DescriptorImage::create(lsInfo, 3),
            vsg::DescriptorImage::create(lumaInfo, 4),
            vsg::DescriptorImage::create(depthInfo, 5),
            vsg::DescriptorBuffer::create(uniformData_, 6),
            vsg::DescriptorImage::create(vsg::ImageInfo::create(linearSampler, cloudView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL), 7),
        },
        false);
    finalGraph_ = appendFullscreenGraph(commandGraph, finalFramebuffer, width, height, node);
  }
}

void AtmospherePass::update(const vsg::LookAt& look, const vsg::Perspective& projection,
                            const vsg::dvec3& earthOriginEcef, const AtmosphereSettings& settings) {
  const vsg::dvec3 eyeEcef = look.eye + earthOriginEcef;
  const vsg::dvec3 eyeScaled{
      eyeEcef.x * (kRBottom / kWgsA),
      eyeEcef.y * (kRBottom / kWgsA),
      eyeEcef.z * (kRBottom / kWgsB),
  };

  vsg::dvec3 fwd = look.center - look.eye;
  const double fwdLen = vsg::length(fwd);
  fwd = fwdLen > 1e-12 ? (fwd / fwdLen) : vsg::dvec3{-1.0, 0.0, 0.0};
  vsg::dvec3 right = vsg::cross(fwd, look.up);
  const double rLen = vsg::length(right);
  right = rLen > 1e-12 ? (right / rLen) : vsg::dvec3{0.0, 1.0, 0.0};
  const vsg::dvec3 up = vsg::normalize(vsg::cross(right, fwd));

  const double tanHalf = std::tan(vsg::radians(projection.fieldOfViewY) * 0.5);
  const auto celestial = geo::computeCelestialState(settings.unixTimeSec);
  const vsg::dvec3 sunDir{celestial.sunEcef[0], celestial.sunEcef[1], celestial.sunEcef[2]};
  const vsg::dvec3 moonDir{celestial.moonEcef[0], celestial.moonEcef[1], celestial.moonEcef[2]};

  // 投影太阳到屏幕 UV（用于丁达尔光束与光学星芒/镜头光晕）
  const double sunForward = vsg::dot(sunDir, fwd);
  const double sunRight = vsg::dot(sunDir, right);
  const double sunUp = vsg::dot(sunDir, up);
  float sunUvX = -10.0f;
  float sunUvY = -10.0f;
  float sunWeight = 0.0f;
  if (sunForward > 0.05 && tanHalf > 1e-6 && projection.aspectRatio > 1e-6) {
    const double ndcX = sunRight / (sunForward * tanHalf * projection.aspectRatio);
    const double ndcY = sunUp / (sunForward * tanHalf);
    sunUvX = float(ndcX * 0.5 + 0.5);
    sunUvY = float(0.5 - ndcY * 0.5);
    const double offEdge = std::max(std::abs(ndcX) - 1.0, std::abs(ndcY) - 1.0);
    const double edgeFade = 1.0 - std::clamp(offEdge / 0.85, 0.0, 1.0);
    const double frontFade = std::clamp((sunForward - 0.05) / 0.25, 0.0, 1.0);
    sunWeight = float(edgeFade * frontFade);
  }
  const double camAltM = std::max(0.0, vsg::length(eyeScaled) - kRBottom);
  const double camR = vsg::length(eyeEcef);
  const vsg::dvec3 camUp = camR > 1e5 ? (eyeEcef / camR) : vsg::dvec3{0.0, 0.0, 1.0};
  const double sunCosCam = vsg::dot(camUp, sunDir);
  const Vec3d trCam = lookupTransmittance(*cachedTransmittanceLut(), kRBottom + std::min(camAltM, 12000.0), std::max(sunCosCam, 0.005));
  const double trMax = std::max({trCam.x, trCam.y, trCam.z, 1e-4});
  const float sunTintR = float(std::pow(std::clamp(trCam.x / trMax, 0.08, 1.0), 0.78));
  const float sunTintG = float(std::pow(std::clamp(trCam.y / trMax, 0.08, 1.0), 0.78));
  const float sunTintB = float(std::pow(std::clamp(trCam.z / trMax, 0.08, 1.0), 0.78));
  const float sunVisGate = settings.enableLighting
      ? float(std::clamp((sunCosCam + 0.08) / 0.16, 0.0, 1.0))
      : 1.0f;

  uniformData_->set(0, vsg::vec4{float(eyeScaled.x), float(eyeScaled.y), float(eyeScaled.z), float(kRBottom / kWgsA)});
  uniformData_->set(1, vsg::vec4{float(fwd.x), float(fwd.y), float(fwd.z), float(tanHalf)});
  uniformData_->set(2, vsg::vec4{float(right.x), float(right.y), float(right.z), float(projection.aspectRatio)});
  uniformData_->set(3, vsg::vec4{float(up.x), float(up.y), float(up.z),
                                 settings.bloomEnabled ? std::clamp(settings.bloomIntensity, 0.0f, 3.0f) : 0.0f});
  uniformData_->set(4, vsg::vec4{float(sunDir.x), float(sunDir.y), float(sunDir.z),
                                 std::clamp(settings.atmosphereLightIntensity / 50.0f, 0.0f, 10.0f)});
  uniformData_->set(5, vsg::vec4{float(projection.nearDistance), float(projection.farDistance),
                                 std::clamp(settings.fogDensity / 0.0006f, 0.0f, 10.0f),
                                 settings.globeActive ? 1.0f : 0.0f});
  uniformData_->set(6, vsg::vec4{settings.skyBoxShow ? 1.0f : 0.0f,
                                 settings.skyAtmosphereShow ? 1.0f : 0.0f,
                                 settings.groundAtmosphereShow ? 1.0f : 0.0f,
                                 settings.sunDiscShow ? 1.0f : 0.0f});
  uniformData_->set(7, vsg::vec4{settings.hueShift,
                                 settings.saturationShift,
                                 settings.brightnessShift,
                                 settings.fogEnabled ? 1.0f : 0.0f});
  uniformData_->set(8, vsg::vec4{float(moonDir.x), float(moonDir.y), float(moonDir.z),
                                 settings.moonShow ? 1.0f : 0.0f});
  uniformData_->set(9, vsg::vec4{float(std::cos(celestial.gmstRad)),
                                 float(std::sin(celestial.gmstRad)),
                                 std::clamp(settings.heightFogDensity, 0.0f, 0.05f),
                                 std::clamp(settings.heightFogFalloff, 1e-5f, 0.1f)});
  uniformData_->set(10, vsg::vec4{std::clamp(settings.heightFogBaseHeight, -1000.0f, 20000.0f),
                                  std::clamp(settings.heightFogMaxOpacity, 0.0f, 0.95f),
                                  settings.enableLighting ? 1.0f : 0.0f,
                                  (settings.lightShaftsEnabled && settings.sunDiscShow)
                                      ? std::clamp(settings.lightShaftsIntensity, 0.0f, 3.0f) * sunVisGate : 0.0f});
  uniformData_->set(11, vsg::vec4{sunUvX, sunUvY, sunWeight, float(camAltM)});
  uniformData_->set(12, vsg::vec4{sunTintR, sunTintG, sunTintB,
                                  (settings.lensFlareEnabled && settings.sunDiscShow)
                                      ? std::clamp(settings.lensFlareIntensity, 0.0f, 3.0f) * sunVisGate : 0.0f});
  uniformData_->set(13, vsg::vec4{settings.autoExposureEnabled ? 1.0f : 0.0f,
                                  std::clamp(settings.exposureBias, -4.0f, 4.0f),
                                  std::clamp(settings.minExposure, 0.2f, 2.0f),
                                  std::clamp(settings.maxExposure, 0.5f, 4.0f)});
  const double windAngle = (settings.unixTimeSec - 1782037800.0)
                         * std::clamp(settings.cloudWindSpeed, 0.0f, 150.0f) / kRBottom;
  const bool cloudsActive = settings.globeActive && settings.cloudsShow && camAltM < 90000.0 &&
                            settings.cloudCoverage > 0.0f && settings.cloudDensity > 0.0f;
  uniformData_->set(14, vsg::vec4{cloudsActive ? 1.0f : 0.0f,
                                  std::clamp(settings.cloudCoverage, 0.0f, 1.0f),
                                  std::clamp(settings.cloudDensity, 0.0f, 2.0f),
                                  std::clamp(settings.cloudAltitude, 500.0f, 15000.0f)});
  uniformData_->set(15, vsg::vec4{std::clamp(settings.cloudThickness, 500.0f, 12000.0f),
                                  float(std::cos(windAngle)),
                                  std::clamp(settings.cloudShadowStrength, 0.0f, 1.0f),
                                  float(std::sin(windAngle))});

  // 构建以相机天顶与太阳方位角为基准的局部正交基（供 Hillaire Sky-View LUT 使用）
  const double eyeScaledLen = vsg::length(eyeScaled);
  const vsg::dvec3 skyUp = eyeScaledLen > 1e5 ? (eyeScaled / eyeScaledLen) : vsg::dvec3{0.0, 0.0, 1.0};
  const vsg::dvec3 sunSphereV = vsg::normalize(vsg::dvec3{
      sunDir.x,
      sunDir.y,
      sunDir.z * (kWgsA / kWgsB),
  });
  vsg::dvec3 sunHoriz = sunSphereV - skyUp * vsg::dot(sunSphereV, skyUp);
  if (vsg::length(sunHoriz) < 1e-5) {
    const vsg::dvec3 ref = std::abs(skyUp.z) < 0.9 ? vsg::dvec3{0.0, 0.0, 1.0} : vsg::dvec3{1.0, 0.0, 0.0};
    sunHoriz = vsg::cross(ref, skyUp);
  }
  const vsg::dvec3 skyForward = vsg::normalize(sunHoriz);
  const vsg::dvec3 skyRight = vsg::normalize(vsg::cross(skyForward, skyUp));

  // VsgScene 在 compile 前和首帧提交前各更新一次。首次提交完成所有采样图的布局转换，
  // 此后不显示云时跳过步进、时域解析及历史复制，重新启用时直接采用当前帧。
  const bool initialize = updateCount_ < 2;
  initCloudHistorySwitch_->setAllChildren(initialize);
  cloudPassSwitch_->setAllChildren(initialize || cloudsActive);
  const double windStep = windAngle - prevWindAngle_;
  const bool historyValid = !initialize && cloudsActive && prevCloudsActive_ &&
      settings.cloudCoverage == prevSettings_.cloudCoverage && settings.cloudDensity == prevSettings_.cloudDensity &&
      settings.cloudAltitude == prevSettings_.cloudAltitude && settings.cloudThickness == prevSettings_.cloudThickness &&
      settings.enableLighting == prevSettings_.enableLighting && settings.fogEnabled == prevSettings_.fogEnabled &&
      settings.skyAtmosphereShow == prevSettings_.skyAtmosphereShow &&
      settings.atmosphereLightIntensity == prevSettings_.atmosphereLightIntensity &&
      std::abs(settings.unixTimeSec - prevSettings_.unixTimeSec) < 60.0 &&
      std::abs(windStep) * kRBottom < 200.0 && vsg::length(eyeScaled - prevEyeScaled_) < 1500.0 &&
      vsg::dot(fwd, prevFwd_) > 0.92;

  uniformData_->set(16, vsg::vec4{float(prevEyeScaled_.x), float(prevEyeScaled_.y), float(prevEyeScaled_.z),
                                  float(updateCount_ % 1024u)});
  uniformData_->set(17, vsg::vec4{float(prevFwd_.x), float(prevFwd_.y), float(prevFwd_.z), float(prevTanHalf_)});
  uniformData_->set(18, vsg::vec4{float(prevRight_.x), float(prevRight_.y), float(prevRight_.z), float(prevAspect_)});
  uniformData_->set(19, vsg::vec4{float(prevUp_.x), float(prevUp_.y), float(prevUp_.z), historyValid ? 1.0f : 0.0f});
  uniformData_->set(20, vsg::vec4{float(skyUp.x), float(skyUp.y), float(skyUp.z), float(sunCosCam)});
  uniformData_->set(21, vsg::vec4{float(skyForward.x), float(skyForward.y), float(skyForward.z), 128000.0f});
  uniformData_->set(22, vsg::vec4{float(skyRight.x), float(skyRight.y), float(skyRight.z),
                                  camAltM < 120000.0 ? 1.0f : 0.0f});
  uniformData_->set(23, vsg::vec4{sunVisGate, float(camAltM),
                                  float(std::cos(windStep) - 1.0), float(std::sin(windStep))});
  // 用双精度时间计算周期相位，跨越午夜和多年模拟时都不重置天气。
  const double weatherTime = settings.unixTimeSec - 1782037800.0;
  const double slowPhase = weatherTime * (2.0 * kPi / 172800.0);
  const double fastPhase = weatherTime * (2.0 * kPi / 28800.0);
  uniformData_->set(24, vsg::vec4{float(std::cos(slowPhase)), float(std::sin(slowPhase)),
                                  float(std::cos(fastPhase)), float(std::sin(fastPhase))});
  uniformData_->dirty();

  prevEyeScaled_ = eyeScaled;
  prevFwd_ = fwd;
  prevRight_ = right;
  prevUp_ = up;
  prevTanHalf_ = tanHalf;
  prevAspect_ = projection.aspectRatio;
  prevCloudsActive_ = cloudsActive;
  prevSettings_ = settings;
  prevWindAngle_ = windAngle;
  ++updateCount_;
}


} // namespace geocloud
