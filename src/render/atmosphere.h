#pragma once

#include <vsg/all.h>
#include <array>
#include <cstdint>
#include <vector>

namespace geocloud {

struct AtmosphereSettings {
  bool globeActive = false;
  bool skyBoxShow = true;
  bool skyAtmosphereShow = true;
  bool groundAtmosphereShow = true;
  bool enableLighting = true;
  bool shadowsEnabled = false;
  bool fogEnabled = true;
  float fogDensity = 0.0006f;
  float heightFogDensity = 0.00018f;
  float heightFogFalloff = 0.0012f;
  float heightFogBaseHeight = 0.0f;
  float heightFogMaxOpacity = 0.62f;
  float atmosphereLightIntensity = 50.0f;
  float hueShift = 0.0f;
  float saturationShift = 0.0f;
  float brightnessShift = 0.0f;
  bool sunDiscShow = true;
  bool moonShow = true;
  // 阶段 3：丁达尔光束、光学星芒/镜头光晕、Bloom 与自动曝光
  bool bloomEnabled = true;
  float bloomIntensity = 1.0f;
  bool lightShaftsEnabled = true;
  float lightShaftsIntensity = 0.65f;
  bool lensFlareEnabled = true;
  float lensFlareIntensity = 0.55f;
  bool autoExposureEnabled = true;
  float exposureBias = 0.0f;
  float minExposure = 0.55f;
  float maxExposure = 1.35f;
  // 阶段 4：3D 体积云（Nubis / Hillaire 风格）与地表云影，默认开启
  bool cloudsShow = true;
  float cloudCoverage = 0.36f;
  float cloudDensity = 1.0f;
  float cloudAltitude = 2200.0f;
  float cloudThickness = 3600.0f;
  float cloudWindSpeed = 18.0f;
  float cloudShadowStrength = 0.45f;
  // 默认 2026-06-21T10:30:00Z（夏至上午，欧美非与大西洋自然日照充足且西侧可见晨昏线过渡）
  double unixTimeSec = 1782037800.0;
  float clockMultiplier = 1.0f;
  bool clockShouldAnimate = false;
};

struct SolarLightingState {
  vsg::dvec3 sunDirection{-0.5, -0.5, -0.7};
  vsg::vec3 sunColor{1.0f, 0.98f, 0.95f};
  float sunIntensity = 1.25f;
  vsg::vec3 skyAmbientColor{0.58f, 0.72f, 0.96f};
  float skyAmbientIntensity = 0.34f;
  vsg::dvec3 moonDirection{0.5, 0.5, 0.7};
  vsg::vec3 moonColor{0.62f, 0.74f, 0.95f};
  float moonIntensity = 0.0f;
};

// 根据当前 UTC 时间与相机参考位置计算物理太阳透射光色、天空半球环境光与夜面月光。
SolarLightingState computeSolarLighting(const AtmosphereSettings& settings,
                                        const vsg::dvec3& cameraEcef);

// 基于 Hillaire (EGSR 2020) 物理大气、Jendersie & d'Eon (EGSR 2023) HG-Draine 混合相位、
// 指数高度雾与 Jimenez (SIGGRAPH 2014) 多级 HDR Bloom 的全屏天空/日月/星空渲染管线。
class AtmospherePass {
public:
  AtmospherePass(vsg::Device* device,
                 int width, int height,
                 const vsg::ref_ptr<vsg::ImageView>& sceneColorView,
                 const vsg::ref_ptr<vsg::ImageView>& sceneDepthView,
                 const vsg::ref_ptr<vsg::Framebuffer>& finalFramebuffer,
                 const vsg::ref_ptr<vsg::CommandGraph>& commandGraph);

  vsg::ref_ptr<vsg::RenderGraph> finalRenderGraph() const { return finalGraph_; }

  void update(const vsg::LookAt& look, const vsg::Perspective& projection,
              const vsg::dvec3& earthOriginEcef, const AtmosphereSettings& settings);

private:
  vsg::ref_ptr<vsg::Image> skyViewImage_;
  vsg::ref_ptr<vsg::ImageView> skyViewView_;
  vsg::ref_ptr<vsg::Framebuffer> skyViewFramebuffer_;
  vsg::ref_ptr<vsg::Image> aerialPerspImage_;
  vsg::ref_ptr<vsg::ImageView> aerialPerspView_;
  vsg::ref_ptr<vsg::Framebuffer> aerialPerspFramebuffer_;
  vsg::ref_ptr<vsg::Image> hdrImage_;
  vsg::ref_ptr<vsg::ImageView> hdrView_;
  vsg::ref_ptr<vsg::Framebuffer> hdrFramebuffer_;
  vsg::ref_ptr<vsg::Image> cloudRawImage_;
  vsg::ref_ptr<vsg::ImageView> cloudRawView_;
  vsg::ref_ptr<vsg::Framebuffer> cloudRawFramebuffer_;
  vsg::ref_ptr<vsg::Image> cloudImage_;
  vsg::ref_ptr<vsg::ImageView> cloudView_;
  vsg::ref_ptr<vsg::Framebuffer> cloudFramebuffer_;
  vsg::ref_ptr<vsg::Image> cloudHistoryImage_;
  vsg::ref_ptr<vsg::ImageView> cloudHistoryView_;
  vsg::ref_ptr<vsg::Framebuffer> cloudHistoryFramebuffer_;
  vsg::ref_ptr<vsg::Switch> initCloudHistorySwitch_;
  vsg::ref_ptr<vsg::Switch> cloudPassSwitch_;
  std::vector<vsg::ref_ptr<vsg::Image>> bloomImages_;
  std::vector<vsg::ref_ptr<vsg::ImageView>> bloomViews_;
  std::vector<vsg::ref_ptr<vsg::Framebuffer>> bloomDownFramebuffers_;
  std::vector<vsg::ref_ptr<vsg::Framebuffer>> bloomUpFramebuffers_;
  vsg::ref_ptr<vsg::Image> lightShaftsImage_;
  vsg::ref_ptr<vsg::ImageView> lightShaftsView_;
  vsg::ref_ptr<vsg::Framebuffer> lightShaftsFramebuffer_;
  vsg::ref_ptr<vsg::Image> lumaImage_;
  vsg::ref_ptr<vsg::ImageView> lumaView_;
  vsg::ref_ptr<vsg::Framebuffer> lumaFramebuffer_;
  vsg::ref_ptr<vsg::RenderGraph> finalGraph_;
  vsg::ref_ptr<vsg::vec4Array> uniformData_;

  // 时域重投影所需的上一帧相机状态与帧计数
  uint64_t updateCount_ = 0;
  double prevWindAngle_ = 0.0;
  AtmosphereSettings prevSettings_{};
  vsg::dvec3 prevEyeScaled_{0.0, 0.0, 0.0};
  vsg::dvec3 prevFwd_{-1.0, 0.0, 0.0};
  vsg::dvec3 prevRight_{0.0, 1.0, 0.0};
  vsg::dvec3 prevUp_{0.0, 0.0, 1.0};
  double prevTanHalf_ = 0.5;
  double prevAspect_ = 1.7777;
  bool prevCloudsActive_ = false;
};

} // namespace geocloud
