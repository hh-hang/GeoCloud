#include "gpu_render_engine.h"
#include <vsg/all.h>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <memory>
#include <vector>

struct AllocIdCollector : vsg::Visitor {
  std::set<uint64_t> buffers;
  std::set<uint64_t> images;
  uint32_t deviceID=0;
  void apply(vsg::Object& o) override { o.traverse(*this); }
  void apply(vsg::BufferInfo& bi) override {
    if(bi.buffer){
      if(auto handle=bi.buffer->vk(deviceID)) buffers.insert(reinterpret_cast<uint64_t>(handle));
    }
  }
  void apply(vsg::Image& im) override {
    if(auto handle=im.vk(deviceID)) images.insert(reinterpret_cast<uint64_t>(handle));
  }
  void apply(vsg::ImageInfo& ii) override {
    if(ii.imageView && ii.imageView->image){
      if(auto handle=ii.imageView->image->vk(deviceID)) images.insert(reinterpret_cast<uint64_t>(handle));
    }
  }
  void apply(vsg::VertexIndexDraw& vid) override {
    for(auto& a: vid.arrays) if(a) a->accept(*this);
    if(vid.indices) vid.indices->accept(*this);
  }
  void apply(vsg::BindVertexBuffers& bvb) override {
    for(auto& a: bvb.arrays) if(a) a->accept(*this);
  }
  void apply(vsg::BindIndexBuffer& bib) override {
    if(bib.indices) bib.indices->accept(*this);
  }
  void apply(vsg::DescriptorBuffer& db) override {
    for(auto& bi: db.bufferInfoList) if(bi) bi->accept(*this);
  }
  void apply(vsg::DescriptorImage& di) override {
    for(auto& ii: di.imageInfoList) if(ii) ii->accept(*this);
  }
  void apply(vsg::BindDescriptorSet& bds) override { bds.traverse(*this); }
  void apply(vsg::BindDescriptorSets& bds) override { bds.traverse(*this); }
  void apply(vsg::StateGroup& sg) override { sg.traverse(*this); }
  void apply(vsg::Group& g) override { g.traverse(*this); }
};

struct SessionView {
  SceneRenderer sr;
};

static std::unique_ptr<SessionView> makeOffscreenView(SceneRenderer& engineDevice,
                                                      vsg::ref_ptr<vsg::Node> sharedRoot,
                                                      const std::string& modelPath,
                                                      int w, int h,
                                                      double yaw, double elevation,
                                                      const std::string& label){
  auto view=std::make_unique<SessionView>();
  view->sr.instance=engineDevice.instance;
  view->sr.physical=engineDevice.physical;
  view->sr.device=engineDevice.device;
  uint32_t family=0;
  {
    uint32_t n=0; vkGetPhysicalDeviceQueueFamilyProperties(view->sr.physical->vk(),&n,nullptr);
    std::vector<VkQueueFamilyProperties> q(n);
    vkGetPhysicalDeviceQueueFamilyProperties(view->sr.physical->vk(),&n,q.data());
    for(uint32_t i=0;i<n;++i) if(q[i].queueFlags&VK_QUEUE_GRAPHICS_BIT){ family=i; break; }
  }
  // prepared sharedRoot 避免同一 GLB 二次磁盘/GPU 上传。
  view->sr.init(family, w, h, {}, false, false, &modelPath, sharedRoot);
  view->sr.yaw=yaw; view->sr.elevation=elevation; view->sr.updateCamera();
  std::cout<<"[P0 SMOKE] view="<<label<<" eye=("<<view->sr.look->eye.x<<","<<view->sr.look->eye.y<<","<<view->sr.look->eye.z<<")\n";
  view->sr.render(0);
  return view;
}

int runP0DualShareSmoke(const std::string& modelPath){
  std::cout<<"===== geocloud dual-share smoke =====\n";
  GpuRenderEngine engine;
  engine.start(modelPath);

  auto hA=engine.attachSharedGlb("session-A");
  auto hB=engine.attachSharedGlb("session-B");
  if(hA.contentKey!=hB.contentKey) throw std::runtime_error("content keys differ");
  if(hA.root.get()!=hB.root.get()) throw std::runtime_error("shared root pointers differ");

  auto viewA=makeOffscreenView(engine.deviceHolder, hA.root, modelPath, 1280, 720, 0.7, 0.45, "A");
  auto viewB=makeOffscreenView(engine.deviceHolder, hB.root, modelPath, 1280, 720, 2.2, 0.35, "B");

  AllocIdCollector cA; cA.deviceID=engine.deviceHolder.device->deviceID;
  hA.root->accept(cA);
  AllocIdCollector cB; cB.deviceID=engine.deviceHolder.device->deviceID;
  hB.root->accept(cB);

  std::vector<uint64_t> bufA(cA.buffers.begin(), cA.buffers.end());
  std::vector<uint64_t> imeA(cA.images.begin(), cA.images.end());
  engine.scenes->noteGpuAllocations(hA.contentKey, bufA, imeA);

  auto st=engine.scenes->stats(hA.contentKey);
  std::cout<<"[P0 CHECK] pid="<<engine.info.pid<<" deviceGeneration="<<engine.info.deviceGeneration<<"\n";
  std::cout<<"[P0 CHECK] uploadCount="<<st.uploadCount<<" refCount="<<st.refCount
           <<" bufferIdt="<<st.bufferAllocIds.size()<<" imaeeIdt="<<st.imageAllocIds.size()<<"\n";
  std::cout<<"[P0 CHECK] deviceA="<<viewA->sr.device->vk()<<" deviceB="<<viewB->sr.device->vk()
           <<" sameDevice="<<(viewA->sr.device->vk()==viewB->sr.device->vk()?"PASS":"FAIL")<<"\n";

  bool sameDevice=viewA->sr.device->vk()==viewB->sr.device->vk();
  bool idsMatch=(cA.buffers==cB.buffers)&&(cA.images==cB.images);
  bool uploadOnce=st.uploadCount==1;
  bool refsOk=st.refCount==2;
  bool nonempty=!cA.buffers.empty() || !cA.images.empty();
  bool eyesDiffer=(viewA->sr.look->eye.x!=viewB->sr.look->eye.x)||
                  (viewA->sr.look->eye.y!=viewB->sr.look->eye.y)||
                  (viewA->sr.look->eye.z!=viewB->sr.look->eye.z);

  std::cout<<"[P0 RESULT] sameDevice="<<(sameDevice?"PASS":"FAIL")
           <<" sharedAllocIds="<<(idsMatch&&nonempty?"PASS":"FAIL")
           <<" allocNonEmpty="<<(nonempty?"PASS":"FAIL")
           <<" uploadOnce="<<(uploadOnce?"PASS":"FAIL")
           <<" refCount2="<<(refsOk?"PASS":"FAIL")
           <<" independentCamerat="<<(eyesDiffer?"PASS":"FAIL")<<"\n";

  engine.detachSession("session-A");
  auto after=engine.scenes->stats(hA.contentKey);
  std::cout<<"[P0 CHECK] after detach A refCount="<<after.refCount<<" uploadCount="<<after.uploadCount<<"\n";
  if(after.refCount!=1 || after.uploadCount!=1){
    std::cout<<"[P0 RESULT] isolationRetain=FAIL\n";
    return 3;
  }
  engine.detachSession("session-B");

  if(!sameDevice||!idsMatch||!nonempty||!uploadOnce||!refsOk||!eyesDiffer) return 2;
  std::cout<<"[P0 SMOKE] PASS - one VkDevice; shared GPU alloc IDt; uploadCount=1; dual cameras\n";
  return 0;
}
