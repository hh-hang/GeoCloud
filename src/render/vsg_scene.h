#pragma once
#include "atmosphere.h"
#include <vsg/all.h>
#include <vsgXchange/all.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <iostream>
#include <string>
#include <vector>
#include <vsg/commands/WriteTimestamp.h>
#include <vsg/commands/ResetQueryPool.h>
#include <vsg/state/QueryPool.h>

// VkImage 归属仍由 Interop 持有。勿对已绑定内存使用 createImageView 辅助函数。
struct BorrowedImage : vsg::Image {
 uint32_t id;
 BorrowedImage(VkImage image,vsg::Device* device):vsg::Image(image,device),id(device->deviceID){}
 ~BorrowedImage() override {_vulkanData[id].image=VK_NULL_HANDLE;}
};

// 全部 VSG 操作在 producer 线程执行，共享其 Vulkan 设备/队列。
struct SceneRenderer {
 vsg::ref_ptr<vsg::Instance> instance;
 vsg::ref_ptr<vsg::PhysicalDevice> physical;
 vsg::ref_ptr<vsg::Device> device;
 uint32_t graphicsFamily=0;
 vsg::ref_ptr<vsg::Image> color;
 vsg::ref_ptr<vsg::Image> sceneColor;
 vsg::ref_ptr<vsg::Image> sceneDepth;
 vsg::ref_ptr<vsg::RenderGraph> graph;
 vsg::ref_ptr<vsg::RenderGraph> sceneGraph;
 vsg::ref_ptr<vsg::View> sceneView;
 vsg::ref_ptr<vsg::AmbientLight> skyLight;
 vsg::ref_ptr<vsg::DirectionalLight> sunLight;
 vsg::ref_ptr<vsg::DirectionalLight> moonLight;
 vsg::ref_ptr<vsg::SoftShadows> sunShadows;
 std::unique_ptr<geocloud::AtmospherePass> atmospherePass;
 geocloud::AtmosphereSettings atmosphereSettings{};
 vsg::dvec3 earthOriginEcef{0.0, 0.0, 0.0};
 std::vector<vsg::ref_ptr<vsg::Framebuffer>> directFrames;
 std::vector<VkImage> directHandles;
 vsg::ref_ptr<vsg::QueryPool> timestamps;
 bool direct=false; uint32_t timestampBits=0; double timestampPeriod=0,renderGpuMs=0;
 vsg::ref_ptr<vsg::Viewer> viewer;
 vsg::ref_ptr<vsg::LookAt> look;
 vsg::dvec3 center{0,0,0}, homeCenter{0,0,0}, travelTarget{0,0,0};
 double radius=5, distance=15, yaw=0.7, elevation=0.45, travelPhase=0;
 bool hasTravelTarget=false;
 void createInstance(const vsg::Names& extraExtensions={}){
  uint32_t availCount=0;vkEnumerateInstanceExtensionProperties(nullptr,&availCount,nullptr);
  std::vector<VkExtensionProperties> avail(availCount);
  if(availCount>0)vkEnumerateInstanceExtensionProperties(nullptr,&availCount,avail.data());
  auto hasExt=[&](const char* name){
   for(const auto& e:avail)if(std::strcmp(e.extensionName,name)==0)return true;
   return false;
  };
  vsg::Names exts=extraExtensions;
  auto pushExt=[&](const char* name){
   if(!hasExt(name))return;
   for(const auto* cur:exts)if(cur&&std::strcmp(cur,name)==0)return;
   exts.push_back(name);
  };
  pushExt(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
  pushExt(VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME);
  pushExt(VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME);
  pushExt(VK_KHR_EXTERNAL_FENCE_CAPABILITIES_EXTENSION_NAME);
  pushExt(VK_KHR_SURFACE_EXTENSION_NAME);
  pushExt(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
  instance=vsg::Instance::create(exts,vsg::Names{},VK_API_VERSION_1_1);
 }
 void createDevice(VkPhysicalDevice p,uint32_t family,const std::vector<std::string>& extraDeviceExtensions={},bool enableAuxQueues=false){
  for(auto& candidate:instance->getPhysicalDevices())if(candidate->vk()==p)physical=candidate;
  if(!physical)throw std::runtime_error("VSG physical device mismatch");
  auto features=vsg::DeviceFeatures::create();
  features->get().samplerAnisotropy=physical->getFeatures().samplerAnisotropy;
  graphicsFamily=family;
  vsg::QueueSettings queues{{int(family),{1.0f}}};
  if(enableAuxQueues){
   uint32_t qn=0;vkGetPhysicalDeviceQueueFamilyProperties(p,&qn,nullptr);
   std::vector<VkQueueFamilyProperties> qs(qn);
   vkGetPhysicalDeviceQueueFamilyProperties(p,&qn,qs.data());
   for(uint32_t i=0;i<qn;++i){
    if(i==family||qs[i].queueCount==0)continue;
    const VkQueueFlags flags=qs[i].queueFlags;
    if(flags&(VK_QUEUE_COMPUTE_BIT|VK_QUEUE_TRANSFER_BIT|VK_QUEUE_VIDEO_ENCODE_BIT_KHR|VK_QUEUE_VIDEO_DECODE_BIT_KHR)){
     queues.push_back({int(i),{1.0f}});
    }
   }
  }
  uint32_t availCount=0;vkEnumerateDeviceExtensionProperties(p,nullptr,&availCount,nullptr);
  std::vector<VkExtensionProperties> avail(availCount);
  if(availCount>0)vkEnumerateDeviceExtensionProperties(p,nullptr,&availCount,avail.data());
  auto hasExt=[&](const char* name){
   for(const auto& e:avail)if(std::strcmp(e.extensionName,name)==0)return true;
   return false;
  };
  std::vector<std::string> ownedExts;
  auto pushExt=[&](const std::string& name){
   if(!hasExt(name.c_str()))return;
   if(std::find(ownedExts.begin(),ownedExts.end(),name)==ownedExts.end())ownedExts.push_back(name);
  };
  pushExt(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
  pushExt(VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
  for(const auto& ext:extraDeviceExtensions)pushExt(ext);
  vsg::Names deviceExts;
  deviceExts.reserve(ownedExts.size());
  for(const auto& ext:ownedExts)deviceExts.push_back(ext.c_str());
  device=vsg::Device::create(physical.get(),queues,vsg::Names{},deviceExts,features.get());
 }
 void init(uint32_t family,int w,int h,const std::vector<VkImage>& shared={},bool timing=false,bool pipeline=false, const std::string* modelOverride=nullptr, vsg::ref_ptr<vsg::Node> prepared={}){
  direct=!shared.empty();directHandles=shared;
  if(timing){uint32_t n=0;vkGetPhysicalDeviceQueueFamilyProperties(physical->vk(),&n,nullptr);std::vector<VkQueueFamilyProperties> q(n);vkGetPhysicalDeviceQueueFamilyProperties(physical->vk(),&n,q.data());timestampBits=q.at(family).timestampValidBits;VkPhysicalDeviceProperties props{};vkGetPhysicalDeviceProperties(physical->vk(),&props);timestampPeriod=props.limits.timestampPeriod;if(timestampBits)timestamps=vsg::QueryPool::create(device.get(),0,VK_QUERY_TYPE_TIMESTAMP,2,0);}
  auto options=vsg::Options::create(); options->add(vsgXchange::all::create());
  options->setValue("culling", false);
  auto scene=vsg::Group::create();
  const char* model=modelOverride?modelOverride->c_str():std::getenv("GEOCLOUD_MODEL");
  if(prepared){
   scene->addChild(prepared);
   std::cout<<"[OK] Mounted prepared VSG node (tileset/shared)\n";
  }else if(model&&*model){
   // vsgXchange::gltf 将 glTF Y-up 重映射到 Options::sceneCoordinateConvention（Z_UP）。
   auto node=vsg::read_cast<vsg::Node>(vsg::Path(model),options);
   if(!node)throw std::runtime_error("Cannot load requested VSG model: "+std::string(model));
   scene->addChild(node);
   std::cout<<"[OK] Loaded VSG model: "<<model<<"\n";
  }
  else{
   auto builder=vsg::Builder::create();builder->options=options;
   vsg::GeometryInfo g;vsg::StateInfo state;state.lighting=false;
   g.position={0,0,-0.35f};g.dx={10,0,0};g.dy={0,10,0};g.dz={0,0,0.5f};g.color=vsg::vec4{0.20f,0.32f,0.38f,1};scene->addChild(builder->createBox(g,state));
   for(int i=0;i<5;++i){g.position={float(i-2)*1.6f,0,0.8f};g.dx={1.2f,0,0};g.dy={0,1.2f,0};g.dz={0,0,1.6f};g.color=vsg::vec4{0.2f+0.14f*i,0.65f,0.8f-0.13f*i,1};scene->addChild(builder->createBox(g,state));}
   g.position={0,2,1};g.dx={2,0,0};g.dy={0,2,0};g.dz={0,0,2};g.color=vsg::vec4{0.95f,0.45f,0.13f,1};scene->addChild(builder->createSphere(g,state));
   g.position={-2,-2,1};g.color=vsg::vec4{0.25f,0.8f,0.45f,1};scene->addChild(builder->createCone(g,state));
   std::cout<<"[OK] Built VSG procedural 3D scene\n";
  }
  vsg::ComputeBounds bounds;scene->accept(bounds);auto bb=bounds.bounds;
  if(bb.valid()){center=(bb.min+bb.max)*0.5;radius=std::max(0.01,0.5*vsg::length(bb.max-bb.min));}homeCenter=center;distance=radius*3;
  VkFormatProperties depthProps{};vkGetPhysicalDeviceFormatProperties(physical->vk(),VK_FORMAT_D32_SFLOAT,&depthProps);if(!(depthProps.optimalTilingFeatures&VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))throw std::runtime_error("D32 depth unsupported");
  auto makeImage=[&](VkFormat format,VkImageUsageFlags usage){auto im=vsg::Image::create();im->format=format;im->extent={uint32_t(w),uint32_t(h),1};im->mipLevels=1;im->arrayLayers=1;im->usage=usage;return im;};
  auto sceneColorImg=makeImage(VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
  auto sceneDepthImg=makeImage(VK_FORMAT_D32_SFLOAT,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
  sceneColor=sceneColorImg; sceneDepth=sceneDepthImg;
  auto sceneCv=vsg::createImageView(device.get(),sceneColorImg,VK_IMAGE_ASPECT_COLOR_BIT);
  auto sceneDv=vsg::createImageView(device.get(),sceneDepthImg,VK_IMAGE_ASPECT_DEPTH_BIT);
  if(!sceneCv||!sceneDv)throw std::runtime_error("VSG scene attachment allocation failed");

  if(!direct)color=makeImage(VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
  else {color=vsg::ref_ptr<vsg::Image>(new BorrowedImage(shared.front(),device.get()));color->format=VK_FORMAT_R8G8B8A8_UNORM;color->extent={uint32_t(w),uint32_t(h),1};color->mipLevels=1;color->arrayLayers=1;color->usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;}
  auto cv=direct?vsg::ImageView::create(color,VK_IMAGE_ASPECT_COLOR_BIT):vsg::createImageView(device.get(),color,VK_IMAGE_ASPECT_COLOR_BIT);if(direct)cv->compile(device.get());
  if(!cv)throw std::runtime_error("VSG output attachment allocation failed");

  // Pass 1：主场景几何（RGBA8 + Reverse-Z D32 可采样缓冲）
  vsg::AttachmentDescription sceneCa{};
  sceneCa.format=VK_FORMAT_R8G8B8A8_UNORM; sceneCa.samples=VK_SAMPLE_COUNT_1_BIT;
  sceneCa.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR; sceneCa.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
  sceneCa.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE; sceneCa.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
  sceneCa.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED; sceneCa.finalLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  vsg::AttachmentDescription sceneDa{};
  sceneDa.format=VK_FORMAT_D32_SFLOAT; sceneDa.samples=VK_SAMPLE_COUNT_1_BIT;
  sceneDa.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR; sceneDa.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
  sceneDa.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE; sceneDa.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
  sceneDa.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED; sceneDa.finalLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
  vsg::SubpassDescription sceneSp;
  sceneSp.colorAttachments.push_back({0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
  sceneSp.depthStencilAttachments.push_back({1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL});
  vsg::SubpassDependency sceneDepIn{};
  sceneDepIn.srcSubpass=VK_SUBPASS_EXTERNAL; sceneDepIn.dstSubpass=0;
  sceneDepIn.srcStageMask=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  sceneDepIn.dstStageMask=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
  sceneDepIn.srcAccessMask=VK_ACCESS_SHADER_READ_BIT;
  sceneDepIn.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  sceneDepIn.dependencyFlags=VK_DEPENDENCY_BY_REGION_BIT;
  vsg::SubpassDependency sceneDepOut{};
  sceneDepOut.srcSubpass=0; sceneDepOut.dstSubpass=VK_SUBPASS_EXTERNAL;
  sceneDepOut.srcStageMask=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  sceneDepOut.dstStageMask=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  sceneDepOut.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  sceneDepOut.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
  sceneDepOut.dependencyFlags=VK_DEPENDENCY_BY_REGION_BIT;
  auto scenePass=vsg::RenderPass::create(device.get(),vsg::RenderPass::Attachments{sceneCa,sceneDa},vsg::RenderPass::Subpasses{sceneSp},vsg::RenderPass::Dependencies{sceneDepIn,sceneDepOut});
  auto sceneFb=vsg::Framebuffer::create(scenePass,vsg::ImageViews{sceneCv,sceneDv},w,h,1);

  // Pass 2：全屏星空/太阳/物理大气/空气透视合成，写入最终输出图像
  vsg::AttachmentDescription postCa{};
  postCa.format=color->format; postCa.samples=VK_SAMPLE_COUNT_1_BIT;
  postCa.loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE; postCa.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
  postCa.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE; postCa.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
  postCa.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
  postCa.finalLayout=direct?VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  vsg::SubpassDescription postSp;
  postSp.colorAttachments.push_back({0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
  vsg::SubpassDependency postDep{};
  postDep.srcSubpass=0; postDep.dstSubpass=VK_SUBPASS_EXTERNAL;
  postDep.srcStageMask=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  postDep.dstStageMask=direct?VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT:VK_PIPELINE_STAGE_TRANSFER_BIT;
  postDep.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  postDep.dstAccessMask=direct?(VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT):VK_ACCESS_TRANSFER_READ_BIT;
  postDep.dependencyFlags=0;
  auto postPass=vsg::RenderPass::create(device.get(),vsg::RenderPass::Attachments{postCa},vsg::RenderPass::Subpasses{postSp},vsg::RenderPass::Dependencies{postDep});
  auto fb=vsg::Framebuffer::create(postPass,vsg::ImageViews{cv},w,h,1);
  if(direct){directFrames.push_back(fb);for(size_t i=1;i<shared.size();++i){auto im=vsg::ref_ptr<vsg::Image>(new BorrowedImage(shared[i],device.get()));im->format=color->format;im->extent=color->extent;im->mipLevels=1;im->arrayLayers=1;im->usage=color->usage;auto view=vsg::ImageView::create(im,VK_IMAGE_ASPECT_COLOR_BIT);view->compile(device.get());directFrames.push_back(vsg::Framebuffer::create(postPass,vsg::ImageViews{view},w,h,1));}}

  look=vsg::LookAt::create();updateCamera();
  projection=vsg::Perspective::create(45.0,double(w)/h,radius*0.001,radius*1000);
  auto camera=vsg::Camera::create(projection,look,vsg::ViewportState::create(0,0,w,h));
  auto view=vsg::View::create(camera,scene);
  sceneView=view;
  // 世界空间日照 + 天空环境光 + 月光 + 级联软阴影（编译前预挂载 SoftShadows 使 ViewDependentState 分配阴影图，运行期按 viewer.shadows 动态开关）
  {
   skyLight=vsg::AmbientLight::create();skyLight->name="skyAmbient";skyLight->color.set(0.58f,0.74f,0.98f);skyLight->intensity=0.34f;
   sunLight=vsg::DirectionalLight::create();sunLight->name="sun";sunLight->color.set(1.f,0.98f,0.94f);sunLight->intensity=1.08f;sunLight->direction.set(-0.5,-0.5,-0.7);
   sunShadows=vsg::SoftShadows::create(3,0.035f);
   sunLight->shadowSettings=sunShadows;
   moonLight=vsg::DirectionalLight::create();moonLight->name="moon";moonLight->color.set(0.64f,0.76f,0.98f);moonLight->intensity=0.0f;moonLight->direction.set(0.5,0.5,0.7);
   view->addChild(skyLight);view->addChild(sunLight);view->addChild(moonLight);
   if(view->viewDependentState){
    view->viewDependentState->maxShadowDistance=18000.0;
    view->viewDependentState->shadowMapBias=0.003;
    view->viewDependentState->lambda=0.65;
   }
  }
  auto sceneRg=vsg::RenderGraph::create();sceneRg->framebuffer=sceneFb;sceneRg->renderArea={{0,0},{uint32_t(w),uint32_t(h)}};sceneRg->setClearValues({{0.f,0.f,0.f,1.f}},{0.f,0});sceneRg->addChild(view);
  sceneGraph=sceneRg;
  auto cg=vsg::CommandGraph::create(device,int(family));
  if(timestamps){cg->addChild(vsg::ResetQueryPool::create(timestamps));cg->addChild(vsg::WriteTimestamp::create(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,timestamps,0));}
  cg->addChild(sceneRg);
  atmospherePass=std::make_unique<geocloud::AtmospherePass>(device.get(),w,h,sceneCv,sceneDv,fb,cg);
  atmospherePass->update(*look,*projection,earthOriginEcef,atmosphereSettings);
  graph=atmospherePass->finalRenderGraph();
  if(timestamps)cg->addChild(vsg::WriteTimestamp::create(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,timestamps,1));
  viewer=vsg::Viewer::create();viewer->assignRecordAndSubmitTaskAndPresentation({cg});auto compiled=viewer->compile();if(!compiled)throw std::runtime_error("VSG compile: "+compiled.message);
  std::cout<<"[OK] VSG offscreen framebuffer compiled (RGBA8 + D32, same VkDevice, "<<(direct?"direct external attachment":"GPU-copy path")<<")\n";
 }
 bool holdLook=false;
 vsg::ref_ptr<vsg::Perspective> projection;
 void updateCamera(){if(holdLook)return;look->center=center;look->eye=center+vsg::dvec3{distance*std::cos(elevation)*std::cos(yaw),distance*std::cos(elevation)*std::sin(yaw),distance*std::sin(elevation)};look->up={0,0,1};}
 void setLook(const vsg::dvec3& eye,const vsg::dvec3& target,const vsg::dvec3& up){look->eye=eye;look->center=target;look->up=up;holdLook=true;}
 void setEarthOrigin(const vsg::dvec3& originEcef){earthOriginEcef=originEcef;}
 void setAtmosphereActive(bool active){atmosphereSettings.globeActive=active;}
 void setAtmosphereSettings(const geocloud::AtmosphereSettings& s){
  const bool keepActive=atmosphereSettings.globeActive;
  atmosphereSettings=s;
  atmosphereSettings.globeActive=keepActive||s.globeActive;
 }
 // 椭球半径约 6e6，按包围盒估的 near 有十几公里。贴地时地表会被裁掉，画面只剩清屏色。
 void setClipRange(double nearM,double farM){if(!projection||!(nearM>0)||!(farM>nearM))return;projection->nearDistance=nearM;projection->farDistance=farM;}
 // 调整轨道架，使 LookAt 与 tileset 空间眼点/目标一致（阶段 D-1.1）。
 void setEyeTarget(const vsg::dvec3& eye,const vsg::dvec3& target){
  center=target;homeCenter=target;
  auto delta=eye-center;distance=std::max(0.01,vsg::length(delta));
  elevation=std::asin(std::clamp(delta.z/distance,-1.0,1.0));
  yaw=std::atan2(delta.y,delta.x);
  updateCamera();
 }
 void setTravelTarget(const vsg::dvec3& target){travelTarget=target;hasTravelTarget=true;}
 // 编译新挂载的动态子图（如 live tile refresh），无需重建整个会话。
 void compileDynamic(){if(!viewer)return;auto compiled=viewer->compile();if(!compiled)throw std::runtime_error("VSG dynamic compile: "+compiled.message);}
 void input(double dx,double dy,double zoom,double panx,double pany){yaw+=dx*0.006;elevation=std::clamp(elevation+dy*0.006,-1.4,1.4);distance=std::clamp(distance*std::exp(zoom*0.001),radius*.05,radius*100);center+=vsg::dvec3{-std::sin(yaw),std::cos(yaw),0}*(-panx*distance*.002);center.z+=pany*distance*.002;}
 void updateLighting(double altM){
  if(!skyLight||!sunLight||!moonLight)return;
  if(!atmosphereSettings.globeActive){
   skyLight->color.set(1.f,1.f,1.f);skyLight->intensity=0.55f;
   sunLight->color.set(1.f,1.f,1.f);sunLight->intensity=1.0f;sunLight->direction.set(0.2,-0.3,-1.0);
   sunLight->shadowSettings={};
   moonLight->intensity=0.0f;
   return;
  }
  const auto ls=geocloud::computeSolarLighting(atmosphereSettings,look?look->eye+earthOriginEcef:vsg::dvec3{0.0,0.0,6378137.0});
  skyLight->color=ls.skyAmbientColor;skyLight->intensity=ls.skyAmbientIntensity;
  sunLight->direction=ls.sunDirection;sunLight->color=ls.sunColor;sunLight->intensity=ls.sunIntensity;
  moonLight->direction=ls.moonDirection;moonLight->color=ls.moonColor;moonLight->intensity=ls.moonIntensity;
  const bool activeShadows=atmosphereSettings.enableLighting&&atmosphereSettings.shadowsEnabled&&ls.sunIntensity>0.05f&&altM<60000.0;
  sunLight->shadowSettings=activeShadows?sunShadows:vsg::ref_ptr<vsg::SoftShadows>{};
  if(sceneView&&sceneView->viewDependentState&&activeShadows){
   sceneView->viewDependentState->maxShadowDistance=std::clamp(altM*10.0,2500.0,60000.0);
   sceneView->viewDependentState->shadowMapBias=altM>15000.0?0.005:0.003;
   sceneView->viewDependentState->lambda=0.65;
  }
 }
 void render(int frame,size_t slot=0,bool pipeline=false){if(direct)graph->framebuffer=directFrames.at(slot);if(std::getenv("GEOCLOUD_AUTO_ORBIT"))yaw+=0.003;if(std::getenv("GEOCLOUD_AUTO_TRAVEL")&&hasTravelTarget){travelPhase+=0.004;const double w=0.5+0.5*std::sin(travelPhase);center=homeCenter*(1.0-w)+travelTarget*w;}yaw=std::remainder(yaw,6.283185307179586);updateCamera();double altM=1.0e6;if(atmosphereSettings.globeActive&&projection&&look){const double eyeR=vsg::length(look->eye+earthOriginEcef);altM=std::max(1.0,eyeR-6356752.314245179);const double nearM=altM>20000.0?std::clamp((altM-20000.0)*0.002,1.0,50000.0):1.0;const double farM=std::max(2.5e8,(eyeR+6378137.0)*4.0);projection->nearDistance=nearM;projection->farDistance=farM;}updateLighting(altM);if(atmospherePass)atmospherePass->update(*look,*projection,earthOriginEcef,atmosphereSettings);if(!viewer->advanceToNextFrame())throw std::runtime_error("VSG viewer stopped");viewer->handleEvents();viewer->update();viewer->recordAndSubmit();if(pipeline)return;if(vkDeviceWaitIdle(device->vk())!=VK_SUCCESS)throw std::runtime_error("VSG GPU wait failed");if(timestamps){std::vector<uint64_t> q(2);if(timestamps->getResults(q)!=VK_SUCCESS)throw std::runtime_error("VSG timestamp read failed");uint64_t mask=timestampBits==64?~uint64_t(0):((uint64_t(1)<<timestampBits)-1);renderGpuMs=double((q[1]-q[0])&mask)*timestampPeriod/1e6;}}
 VkImage image()const{return color->vk(device->deviceID);}
 void shutdown(){atmospherePass.reset();viewer={};sceneView={};skyLight={};sunLight={};moonLight={};sunShadows={};sceneGraph={};graph={};directFrames.clear();directHandles.clear();sceneColor={};sceneDepth={};color={};timestamps={};}
};
