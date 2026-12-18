#pragma once
#include <windows.h>
#include <vulkan/vulkan.h>
#include <cuda_runtime.h>
#include <vector>
#include <stdexcept>
#include <cstring>
#include <string>
#include <iostream>
#include <mutex>
#include "nv12_convert.h"
#include "vsg_scene.h"
#define VKC(x) do{VkResult r=(x);if(r!=VK_SUCCESS)throw std::runtime_error(std::string(#x)+": VkResult="+std::to_string(r));}while(0)
#define CR(x) do{auto _cr=(x);if(_cr!=cudaSuccess)throw std::runtime_error(std::string(#x)+": "+cudaGetErrorString(_cr));}while(0)
inline void need(bool b,const char* m){if(!b)throw std::runtime_error(m);}
struct Interop {
 SceneRenderer scene;
 bool adoptedDevice=false; // 为 true 时 Instance/Device 归 GpuRenderEngine；析构时不 wait-idle 整台设备
 std::mutex* sharedQueueMutex=nullptr; // 非拥有；同一 VkQueue 上多会话串行化 vkQueueSubmit
 bool direct=true, pipeline=false; VkQueryPool copyQueries{},pipelineQueries{}; uint32_t timestampBits{}; double timestampPeriod{}; size_t copyCount=0;
 VkInstance instance{}; VkPhysicalDevice phys{}; VkDevice dev{}; VkQueue queue{}; uint32_t family{}; VkCommandPool pool{}; VkRenderPass pass{};
 int frameWidth=W,frameHeight=H;
 size_t pitch{},bytes{};
 struct Slot {VkImage image{};VkDeviceMemory imem{},bmem{};VkBuffer buffer{};VkImageView view{};VkFramebuffer fb{};VkSemaphore ready{},done{};VkCommandBuffer cmd{},pre{};VkFence fence{};cudaExternalMemory_t ci{},cb{};cudaMipmappedArray_t mip{};cudaSurfaceObject_t surface{};unsigned char* ptr{};cudaExternalSemaphore_t cr{},cd{};bool used=false; cudaStream_t stream{}; cudaEvent_t start{},stop{},readyEvent{};};
 std::vector<Slot> slots;
 PFN_vkGetMemoryWin32HandleKHR memHandle{}; PFN_vkGetSemaphoreWin32HandleKHR semHandle{};
 static constexpr auto mh=VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
 static constexpr auto sh=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
 uint32_t type(uint32_t bits){VkPhysicalDeviceMemoryProperties p{};vkGetPhysicalDeviceMemoryProperties(phys,&p);for(uint32_t i=0;i<p.memoryTypeCount;i++)if((bits&(1u<<i))&&(p.memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))return i;throw std::runtime_error("No device-local memory type");}
 VkDeviceMemory alloc(VkMemoryRequirements req,VkImage im,VkBuffer b){VkMemoryDedicatedAllocateInfo d{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};d.image=im;d.buffer=b;VkExportMemoryAllocateInfo e{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};e.pNext=&d;e.handleTypes=mh;VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};a.pNext=&e;a.allocationSize=req.size;a.memoryTypeIndex=type(req.memoryTypeBits);VkDeviceMemory m{};VKC(vkAllocateMemory(dev,&a,nullptr,&m));return m;}
 cudaExternalMemory_t importMem(VkDeviceMemory m,size_t size){VkMemoryGetWin32HandleInfoKHR h{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};h.memory=m;h.handleType=mh;HANDLE handle{};VKC(memHandle(dev,&h,&handle));cudaExternalMemoryHandleDesc d{};d.type=cudaExternalMemoryHandleTypeOpaqueWin32;d.handle.win32.handle=handle;d.size=size;d.flags=cudaExternalMemoryDedicated;cudaExternalMemory_t out{};auto r=cudaImportExternalMemory(&out,&d);CloseHandle(handle);CR(r);return out;}
 void semaphore(VkSemaphore& s,cudaExternalSemaphore_t& c){VkExportSemaphoreCreateInfo e{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};e.handleTypes=sh;VkSemaphoreCreateInfo a{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};a.pNext=&e;VKC(vkCreateSemaphore(dev,&a,nullptr,&s));VkSemaphoreGetWin32HandleInfoKHR h{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};h.semaphore=s;h.handleType=sh;HANDLE handle{};VKC(semHandle(dev,&h,&handle));cudaExternalSemaphoreHandleDesc d{};d.type=cudaExternalSemaphoreHandleTypeOpaqueWin32;d.handle.win32.handle=handle;auto r=cudaImportExternalSemaphore(&c,&d);CloseHandle(handle);CR(r);}
 void finishDeviceSetup(const std::string* modelOverride, vsg::ref_ptr<vsg::Node> prepared={}){
  VkPhysicalDeviceExternalImageFormatInfo ext{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};ext.handleType=mh;VkPhysicalDeviceImageFormatInfo2 fi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};fi.pNext=&ext;fi.format=VK_FORMAT_R8G8B8A8_UNORM;fi.type=VK_IMAGE_TYPE_2D;fi.tiling=VK_IMAGE_TILING_OPTIMAL;fi.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VkExternalImageFormatProperties ep{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};VkImageFormatProperties2 fp{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};fp.pNext=&ep;VKC(vkGetPhysicalDeviceImageFormatProperties2(phys,&fi,&fp));need(ep.externalMemoryProperties.externalMemoryFeatures&VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT,"Image not exportable");
  VkPhysicalDeviceExternalBufferInfo bi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;bi.handleType=mh;VkExternalBufferProperties bp{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};vkGetPhysicalDeviceExternalBufferProperties(phys,&bi,&bp);need(bp.externalMemoryProperties.externalMemoryFeatures&VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT,"Buffer not exportable");VkPhysicalDeviceExternalSemaphoreInfo si{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};si.handleType=sh;VkExternalSemaphoreProperties sp{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};vkGetPhysicalDeviceExternalSemaphoreProperties(phys,&si,&sp);need(sp.externalSemaphoreFeatures&VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT,"Semaphore not exportable");
  vkGetDeviceQueue(dev,family,0,&queue);memHandle=(PFN_vkGetMemoryWin32HandleKHR)vkGetDeviceProcAddr(dev,"vkGetMemoryWin32HandleKHR");semHandle=(PFN_vkGetSemaphoreWin32HandleKHR)vkGetDeviceProcAddr(dev,"vkGetSemaphoreWin32HandleKHR");need(memHandle&&semHandle,"Win32 export entrypoints missing");
  VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};pc.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;pc.queueFamilyIndex=family;VKC(vkCreateCommandPool(dev,&pc,nullptr,&pool));
  VkAttachmentDescription att{};att.format=VK_FORMAT_R8G8B8A8_UNORM;att.samples=VK_SAMPLE_COUNT_1_BIT;att.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
  att.storeOp=VK_ATTACHMENT_STORE_OP_STORE;att.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;att.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;att.initialLayout=att.finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;VkAttachmentReference ar{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=1;sub.pColorAttachments=&ar;VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};rp.attachmentCount=1;rp.pAttachments=&att;rp.subpassCount=1;rp.pSubpasses=&sub;VKC(vkCreateRenderPass(dev,&rp,nullptr,&pass));
  pitch=(size_t(frameWidth)+511)&~size_t(511);bytes=pitch*(frameHeight+frameHeight/2);slots.resize(SLOTS);for(auto& s:slots)create(s);
  uint32_t qn=0;vkGetPhysicalDeviceQueueFamilyProperties(phys,&qn,nullptr);std::vector<VkQueueFamilyProperties> qs(qn);vkGetPhysicalDeviceQueueFamilyProperties(phys,&qn,qs.data());
  timestampBits=qs[family].timestampValidBits;VkPhysicalDeviceProperties props{};vkGetPhysicalDeviceProperties(phys,&props);timestampPeriod=props.limits.timestampPeriod;
  if(!direct&&timestampBits){VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};qp.queryType=VK_QUERY_TYPE_TIMESTAMP;qp.queryCount=uint32_t(2*slots.size());VKC(vkCreateQueryPool(dev,&qp,nullptr,&copyQueries));}
  std::vector<VkImage> shared;if(direct)for(auto& s:slots)shared.push_back(s.image);if(pipeline&&timestampBits){VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};qp.queryType=VK_QUERY_TYPE_TIMESTAMP;qp.queryCount=uint32_t(2*slots.size());VKC(vkCreateQueryPool(dev,&qp,nullptr,&pipelineQueries));}scene.init(family,frameWidth,frameHeight,shared,!pipeline,pipeline,modelOverride,prepared);std::cout<<"[OK] Interop mode="<<(direct?"direct":"copy")<<" timestampValidBits="<<timestampBits<<(adoptedDevice?" adoptedDevice=1":"")<<"\n";
  std::cout<<"[OK] Vulkan/CUDA UUID matched; external images, buffers and semaphore slots="<<SLOTS<<" pitch="<<pitch<<" UV offset="<<pitch*frameHeight<<" bytes="<<bytes<<(adoptedDevice?" sharedVkDevice=1":"")<<"\n";
 }
 void init(const char* uuid,const std::string* modelOverride=nullptr){
  const char* mode=std::getenv("GEOCLOUD_INTEROP_MODE");if(mode){std::string m(mode);need(m=="direct"||m=="copy","GEOCLOUD_INTEROP_MODE must be direct or copy");direct=m=="direct";}
  const char* execution=std::getenv("GEOCLOUD_EXECUTION");pipeline=execution&&std::string(execution)=="pipeline";need(!pipeline||direct,"Pipeline requires Direct mode");
  scene.createInstance();instance=scene.instance->vk();
  uint32_t count=0;VKC(vkEnumeratePhysicalDevices(instance,&count,nullptr));std::vector<VkPhysicalDevice> pp(count);VKC(vkEnumeratePhysicalDevices(instance,&count,pp.data()));for(auto p:pp){VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};VkPhysicalDeviceProperties2 prop{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};prop.pNext=&id;vkGetPhysicalDeviceProperties2(p,&prop);if(!memcmp(id.deviceUUID,uuid,VK_UUID_SIZE)){phys=p;break;}}need(phys!=VK_NULL_HANDLE,"Vulkan/CUDA UUID mismatch");
  uint32_t qn=0;vkGetPhysicalDeviceQueueFamilyProperties(phys,&qn,nullptr);std::vector<VkQueueFamilyProperties> qs(qn);vkGetPhysicalDeviceQueueFamilyProperties(phys,&qn,qs.data());bool found=false;for(uint32_t i=0;i<qn;i++)if(qs[i].queueFlags&VK_QUEUE_GRAPHICS_BIT){family=i;found=true;break;}need(found,"No graphics queue");
  scene.createDevice(phys,family);dev=scene.device->vk();
  finishDeviceSetup(modelOverride);
 }
 // 接管 GpuRenderEngine 的 Instance/Device；各会话通过 prepared root 共享 GPU 场景内容。
 void initAdopted(SceneRenderer& owner,const char* uuid,const std::string* modelOverride,vsg::ref_ptr<vsg::Node> prepared){
  const char* mode=std::getenv("GEOCLOUD_INTEROP_MODE");if(mode){std::string m(mode);need(m=="direct"||m=="copy","GEOCLOUD_INTEROP_MODE must be direct or copy");direct=m=="direct";}
  const char* execution=std::getenv("GEOCLOUD_EXECUTION");pipeline=execution&&std::string(execution)=="pipeline";need(!pipeline||direct,"Pipeline requires Direct mode");
  need(owner.instance&&owner.physical&&owner.device,"initAdopted requires live engine device");
  adoptedDevice=true;
  scene.instance=owner.instance;scene.physical=owner.physical;scene.device=owner.device;
  instance=scene.instance->vk();phys=scene.physical->vk();dev=scene.device->vk();
  VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};VkPhysicalDeviceProperties2 prop{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};prop.pNext=&id;vkGetPhysicalDeviceProperties2(phys,&prop);need(!memcmp(id.deviceUUID,uuid,VK_UUID_SIZE),"Adopted Vulkan/CUDA UUID mismatch");
  uint32_t qn=0;vkGetPhysicalDeviceQueueFamilyProperties(phys,&qn,nullptr);std::vector<VkQueueFamilyProperties> qs(qn);vkGetPhysicalDeviceQueueFamilyProperties(phys,&qn,qs.data());bool found=false;for(uint32_t i=0;i<qn;i++)if(qs[i].queueFlags&VK_QUEUE_GRAPHICS_BIT){family=i;found=true;break;}need(found,"No graphics queue");
  finishDeviceSetup(modelOverride,prepared);
 }
 void create(Slot& s){VkExternalMemoryImageCreateInfo ei{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};ei.handleTypes=mh;VkImageCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};i.pNext=&ei;i.imageType=VK_IMAGE_TYPE_2D;i.format=VK_FORMAT_R8G8B8A8_UNORM;i.extent={uint32_t(frameWidth),uint32_t(frameHeight),1};i.mipLevels=i.arrayLayers=1;i.samples=VK_SAMPLE_COUNT_1_BIT;i.tiling=VK_IMAGE_TILING_OPTIMAL;i.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
 i.sharingMode=VK_SHARING_MODE_EXCLUSIVE;i.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;VKC(vkCreateImage(dev,&i,nullptr,&s.image));VkMemoryRequirements mr{};vkGetImageMemoryRequirements(dev,s.image,&mr);s.imem=alloc(mr,s.image,VK_NULL_HANDLE);VKC(vkBindImageMemory(dev,s.image,s.imem,0));s.ci=importMem(s.imem,mr.size);cudaExternalMemoryMipmappedArrayDesc md{};md.formatDesc=cudaCreateChannelDesc<uchar4>();md.extent=make_cudaExtent(frameWidth,frameHeight,0);md.numLevels=1;md.flags=cudaArraySurfaceLoadStore|cudaArrayColorAttachment;CR(cudaExternalMemoryGetMappedMipmappedArray(&s.mip,s.ci,&md));cudaArray_t a{};CR(cudaGetMipmappedArrayLevel(&a,s.mip,0));cudaResourceDesc rd{};rd.resType=cudaResourceTypeArray;rd.res.array.array=a;CR(cudaCreateSurfaceObject(&s.surface,&rd));
 VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};eb.handleTypes=mh;VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};b.pNext=&eb;b.size=bytes;b.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;b.sharingMode=VK_SHARING_MODE_EXCLUSIVE;VKC(vkCreateBuffer(dev,&b,nullptr,&s.buffer));vkGetBufferMemoryRequirements(dev,s.buffer,&mr);s.bmem=alloc(mr,VK_NULL_HANDLE,s.buffer);VKC(vkBindBufferMemory(dev,s.buffer,s.bmem,0));s.cb=importMem(s.bmem,mr.size);cudaExternalMemoryBufferDesc bd{};bd.size=bytes;CR(cudaExternalMemoryGetMappedBuffer(reinterpret_cast<void**>(&s.ptr),s.cb,&bd));
 VkImageViewCreateInfo iv{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};iv.image=s.image;iv.viewType=VK_IMAGE_VIEW_TYPE_2D;iv.format=i.format;iv.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};VKC(vkCreateImageView(dev,&iv,nullptr,&s.view));VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fb.renderPass=pass;fb.attachmentCount=1;fb.pAttachments=&s.view;fb.width=frameWidth;fb.height=frameHeight;fb.layers=1;VKC(vkCreateFramebuffer(dev,&fb,nullptr,&s.fb));semaphore(s.ready,s.cr);semaphore(s.done,s.cd);VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ca.commandPool=pool;ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ca.commandBufferCount=1;VKC(vkAllocateCommandBuffers(dev,&ca,&s.cmd));
 if(direct)VKC(vkAllocateCommandBuffers(dev,&ca,&s.pre));
 VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};VKC(vkCreateFence(dev,&fc,nullptr,&s.fence));if(pipeline){CR(cudaStreamCreateWithFlags(&s.stream,cudaStreamNonBlocking));CR(cudaEventCreate(&s.start));CR(cudaEventCreate(&s.stop));CR(cudaEventCreateWithFlags(&s.readyEvent,cudaEventDisableTiming));}}
 void barrier(Slot& s,bool release,VkCommandBuffer cmd=VK_NULL_HANDLE){if(!cmd)cmd=s.cmd;VkImageMemoryBarrier im{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};im.image=s.image;im.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};im.srcQueueFamilyIndex=release?family:(s.used?VK_QUEUE_FAMILY_EXTERNAL:VK_QUEUE_FAMILY_IGNORED);im.dstQueueFamilyIndex=release?VK_QUEUE_FAMILY_EXTERNAL:(s.used?family:VK_QUEUE_FAMILY_IGNORED);im.oldLayout=release?VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:(s.used?VK_IMAGE_LAYOUT_GENERAL:VK_IMAGE_LAYOUT_UNDEFINED);im.newLayout=release?VK_IMAGE_LAYOUT_GENERAL:VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;im.srcAccessMask=release?(VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT):0;im.dstAccessMask=release?0:(VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};b.buffer=s.buffer;b.offset=0;b.size=VK_WHOLE_SIZE;b.srcQueueFamilyIndex=im.srcQueueFamilyIndex;b.dstQueueFamilyIndex=im.dstQueueFamilyIndex;b.srcAccessMask=0;b.dstAccessMask=0;vkCmdPipelineBarrier(cmd,release?(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT):VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,release?VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT:VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,0,0,nullptr,(release||s.used)?1:0,&b,1,&im);}
 void render(Slot& s,int frame,bool skipQueueLock=false){
 if(s.used){VKC(vkWaitForFences(dev,1,&s.fence,VK_TRUE,10000000000ull));VKC(vkResetFences(dev,1,&s.fence));}
 std::unique_lock<std::mutex> qlock; if(sharedQueueMutex&&!skipQueueLock) qlock=std::unique_lock<std::mutex>(*sharedQueueMutex);
 const size_t idx=size_t(&s-slots.data());
 if(direct){
  VKC(vkResetCommandBuffer(s.pre,0));VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};VKC(vkBeginCommandBuffer(s.pre,&begin));barrier(s,false,s.pre);if(pipelineQueries){vkCmdResetQueryPool(s.pre,pipelineQueries,uint32_t(idx*2),2);vkCmdWriteTimestamp(s.pre,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,pipelineQueries,uint32_t(idx*2));}VKC(vkEndCommandBuffer(s.pre));
  VkPipelineStageFlags stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;VkSubmitInfo pre{VK_STRUCTURE_TYPE_SUBMIT_INFO};if(s.used){pre.waitSemaphoreCount=1;pre.pWaitSemaphores=&s.done;pre.pWaitDstStageMask=&stage;}pre.commandBufferCount=1;pre.pCommandBuffers=&s.pre;VKC(vkQueueSubmit(queue,1,&pre,VK_NULL_HANDLE));
 }
 if(direct)need(scene.directHandles.at(idx)==s.image,"Direct attachment handle mismatch");
 scene.render(frame,idx,pipeline);
 VKC(vkResetCommandBuffer(s.cmd,0));VkCommandBufferBeginInfo cb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};VKC(vkBeginCommandBuffer(s.cmd,&cb));
 if(pipelineQueries)vkCmdWriteTimestamp(s.cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,pipelineQueries,uint32_t(idx*2+1));
 if(!direct)barrier(s,false);else {VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};mb.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;mb.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;vkCmdPipelineBarrier(s.cmd,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,0,1,&mb,0,nullptr,0,nullptr);}
 if(!direct){if(copyQueries)vkCmdResetQueryPool(s.cmd,copyQueries,uint32_t(idx*2),2);
 VkImageMemoryBarrier copyBarrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};copyBarrier.image=s.image;copyBarrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};copyBarrier.srcQueueFamilyIndex=copyBarrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;copyBarrier.oldLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;copyBarrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;copyBarrier.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;copyBarrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
 vkCmdPipelineBarrier(s.cmd,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&copyBarrier);
 VkImageCopy region{};region.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.dstSubresource=region.srcSubresource;region.extent={uint32_t(frameWidth),uint32_t(frameHeight),1};
 if(copyQueries)vkCmdWriteTimestamp(s.cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,copyQueries,uint32_t(idx*2));++copyCount;
 vkCmdCopyImage(s.cmd,scene.image(),VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,s.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region);
 if(copyQueries)vkCmdWriteTimestamp(s.cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,copyQueries,uint32_t(idx*2+1));
 copyBarrier.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;copyBarrier.newLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;copyBarrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;copyBarrier.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
 vkCmdPipelineBarrier(s.cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,0,0,nullptr,0,nullptr,1,&copyBarrier);
 }
 VkClearValue black{};VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};rp.renderPass=pass;rp.framebuffer=s.fb;rp.renderArea.extent={uint32_t(frameWidth),uint32_t(frameHeight)};rp.clearValueCount=1;rp.pClearValues=&black;vkCmdBeginRenderPass(s.cmd,&rp,VK_SUBPASS_CONTENTS_INLINE);
 auto rect=[&](int x,int y,int x2,int y2){auto c=color((x+x2)/2,(y+y2)/2,frame,frameWidth,frameHeight);VkClearAttachment a{};a.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;a.colorAttachment=0;a.clearValue.color.float32[0]=c.r/255.f;a.clearValue.color.float32[1]=c.g/255.f;a.clearValue.color.float32[2]=c.b/255.f;a.clearValue.color.float32[3]=1;VkClearRect r{};r.rect.offset={x,y};r.rect.extent={uint32_t(x2-x),uint32_t(y2-y)};r.layerCount=1;vkCmdClearAttachments(s.cmd,1,&a,1,&r);};
 if(std::getenv("GEOCLOUD_FRAME_MARKER"))for(int x=0;x<16;x++)rect(x*frameWidth/16,0,(x+1)*frameWidth/16,frameHeight/8);
 vkCmdEndRenderPass(s.cmd);barrier(s,true);VKC(vkEndCommandBuffer(s.cmd));VkPipelineStageFlags stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};if(s.used&&!direct){sub.waitSemaphoreCount=1;sub.pWaitSemaphores=&s.done;sub.pWaitDstStageMask=&stage;}sub.commandBufferCount=1;sub.pCommandBuffers=&s.cmd;sub.signalSemaphoreCount=1;sub.pSignalSemaphores=&s.ready;VKC(vkQueueSubmit(queue,1,&sub,s.fence));s.used=true;}
 double copyGpuMs(Slot& s){if(!copyQueries)return 0;uint64_t q[2]{};VKC(vkGetQueryPoolResults(dev,copyQueries,uint32_t((&s-slots.data())*2),2,sizeof(q),q,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));uint64_t mask=timestampBits==64?~uint64_t(0):((uint64_t(1)<<timestampBits)-1);return double((q[1]-q[0])&mask)*timestampPeriod/1e6;}
 double pipelineGpuMs(Slot& s){if(!pipelineQueries)return 0;uint64_t q[2]{};auto status=vkGetQueryPoolResults(dev,pipelineQueries,uint32_t((&s-slots.data())*2),2,sizeof(q),q,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT);if(status==VK_NOT_READY)return -1;VKC(status);uint64_t mask=timestampBits==64?~uint64_t(0):((uint64_t(1)<<timestampBits)-1);return double((q[1]-q[0])&mask)*timestampPeriod/1e6;}
 void wait(Slot& s){cudaExternalSemaphoreWaitParams p{};CR(cudaWaitExternalSemaphoresAsync(&s.cr,&p,1,s.stream));}
 void finish(Slot& s){cudaExternalSemaphoreSignalParams p{};CR(cudaSignalExternalSemaphoresAsync(&s.cd,&p,1,s.stream));if(!pipeline)CR(cudaStreamSynchronize(s.stream));}
 ~Interop(){
  // 接管会话不得阻塞共享设备，以免影响其他在线会话。
  if(dev&&!adoptedDevice)vkDeviceWaitIdle(dev);
  for(auto& s:slots){if(s.fence&&s.used)vkWaitForFences(dev,1,&s.fence,VK_TRUE,10000000000ull);if(s.stream)cudaStreamSynchronize(s.stream);}
  scene.shutdown();
  for(auto& s:slots){if(s.start)cudaEventDestroy(s.start);if(s.stop)cudaEventDestroy(s.stop);if(s.readyEvent)cudaEventDestroy(s.readyEvent);if(s.stream)cudaStreamDestroy(s.stream);if(s.surface)cudaDestroySurfaceObject(s.surface);if(s.mip)cudaFreeMipmappedArray(s.mip);if(s.ptr)cudaFree(s.ptr);if(s.ci)cudaDestroyExternalMemory(s.ci);if(s.cb)cudaDestroyExternalMemory(s.cb);if(s.cr)cudaDestroyExternalSemaphore(s.cr);if(s.cd)cudaDestroyExternalSemaphore(s.cd);if(s.fb)vkDestroyFramebuffer(dev,s.fb,nullptr);if(s.view)vkDestroyImageView(dev,s.view,nullptr);if(s.image)vkDestroyImage(dev,s.image,nullptr);if(s.buffer)vkDestroyBuffer(dev,s.buffer,nullptr);if(s.imem)vkFreeMemory(dev,s.imem,nullptr);if(s.bmem)vkFreeMemory(dev,s.bmem,nullptr);if(s.ready)vkDestroySemaphore(dev,s.ready,nullptr);if(s.done)vkDestroySemaphore(dev,s.done,nullptr);if(s.fence)vkDestroyFence(dev,s.fence,nullptr);}
  if(copyQueries)vkDestroyQueryPool(dev,copyQueries,nullptr);if(pipelineQueries)vkDestroyQueryPool(dev,pipelineQueries,nullptr);
  if(pool)vkDestroyCommandPool(dev,pool,nullptr);if(pass)vkDestroyRenderPass(dev,pass,nullptr);
 }
};
