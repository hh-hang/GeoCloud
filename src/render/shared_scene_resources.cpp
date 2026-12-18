#include "shared_scene_resources.h"
#include "../tileset/draco_glb.h"
#include <vsgXchange/all.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <algorithm>

namespace {
std::string fileFingerprint(const std::string& path){
  std::ifstream in(path, std::ios::binary);
  if(!in) throw std::runtime_error("SharedSceneResources: cannot open "+path);
  in.seekg(0, std::ios::end);
  const auto size=static_cast<std::uint64_t>(in.tellg());
  in.seekg(0, std::ios::beg);
  constexpr std::size_t kChunk=1<<20;
  std::vector<char> buf(static_cast<std::size_t>(std::min<std::uint64_t>(size, kChunk)));
  if(!buf.empty()) in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
  std::uint64_t h=14695981039346656037ull;
  h^=size; h*=1099511628211ull;
  for(unsigned char c: buf){ h^=c; h*=1099511628211ull; }
  std::ostringstream os; os<<std::hex<<h<<"_"<<size;
  return os.str();
}
}

SharedSceneResources::SharedSceneResources(uint64_t deviceGeneration):deviceGeneration_(deviceGeneration){}

SharedSceneResources::~SharedSceneResources(){
  if(!retireDevice_) return;
  for(auto& kv:entries_){
    if(kv.second.retireFence!=VK_NULL_HANDLE)
      vkDestroyFence(retireDevice_, kv.second.retireFence, nullptr);
  }
}

void SharedSceneResources::configureRetirement(VkDevice device, VkQueue queue, std::mutex* queueMutex){
  std::lock_guard lock(mu_);
  retireDevice_=device;
  retireQueue_=queue;
  externalQueueMutex_=queueMutex;
}

std::string SharedSceneResources::makeContentKey(const std::string& datasetId, const std::string& path,
                                                 uint64_t deviceGeneration){
  return datasetId+"|"+fileFingerprint(path)+"|dev"+std::to_string(deviceGeneration);
}

SharedSceneHandle SharedSceneResources::loadOrGet(const std::string& datasetId, const std::string& path,
                                                  vsg::ref_ptr<const vsg::Options> options){
  const auto key=makeContentKey(datasetId, path, deviceGeneration_);
  std::lock_guard lock(mu_);
  auto it=entries_.find(key);
  if(it!=entries_.end()){
    std::cout<<"[RESOURCE CACHE HIT] key="<<key<<" uploadCount="<<it->second.uploadCount
             <<" refCount="<<it->second.refCount<<"\n";
    return SharedSceneHandle{key, it->second.root};
  }
  auto opts=options?vsg::Options::create(*options):vsg::Options::create();
  if(!options) opts->add(vsgXchange::all::create());
  // 空壳占位文件提前跳过。
  {
    auto name=std::filesystem::path(path).filename().string();
    if(name=="empty.glb"||name=="empty.gltf")
      throw std::runtime_error("SharedSceneResources: skip placeholder "+path);
  }
  std::string loadPath=path;
  try{
    if(tileset::glbMentionsDraco(path)){
      loadPath=tileset::expandDracoGlbCached(path);
      std::cout<<"[P1 DRACO] using expanded GLB for key path="<<loadPath<<"\n";
    }
  }catch(const std::exception& e){
    std::cout<<"[P1 DRACO] expand failed, trying raw: "<<e.what()<<"\n";
    loadPath=path;
  }
  auto node=vsg::read_cast<vsg::Node>(vsg::Path(loadPath), opts);
  if(!node) throw std::runtime_error("SharedSceneResources: failed to load "+path+" (via "+loadPath+")");
  Entry e; e.path=path; e.root=node; e.uploadCount=1; e.refCount=0;
  entries_.emplace(key, std::move(e));
  std::cout<<"[DATASET REGISTERED] datasetId="<<datasetId<<" path="<<path<<" key="<<key<<" uploadCount=1\n";
  std::cout<<"[RESOURCE DEDUPLICATED] key="<<key<<" firstUpload=1 (subsequent sessions must CACHE HIT)\n";
  return SharedSceneHandle{key, node};
}

void SharedSceneResources::acquire(const std::string& contentKey, const std::string& sessionId){
  std::lock_guard lock(mu_);
  auto it=entries_.find(contentKey);
  if(it==entries_.end()) throw std::runtime_error("acquire unknown key "+contentKey);
  auto& owners=it->second.owners;
  if(std::find(owners.begin(), owners.end(), sessionId)==owners.end()){
    if(it->second.refCount==0) ++it->second.useEpoch;
    owners.push_back(sessionId);
    it->second.refCount=static_cast<int>(owners.size());
  }
  std::cout<<"[SESSION ATTACHED] session="<<sessionId<<" key="<<contentKey
           <<" refCount="<<it->second.refCount<<" uploadCount="<<it->second.uploadCount<<"\n";
}

void SharedSceneResources::release(const std::string& contentKey, const std::string& sessionId){
  std::lock_guard lock(mu_);
  auto it=entries_.find(contentKey);
  if(it==entries_.end()) return;
  auto& owners=it->second.owners;
  owners.erase(std::remove(owners.begin(), owners.end(), sessionId), owners.end());
  it->second.refCount=static_cast<int>(owners.size());
  std::cout<<"[SESSION DETACHED] session="<<sessionId<<" key="<<contentKey
           <<" refCount="<<it->second.refCount<<" uploadCount="<<it->second.uploadCount
           <<" retained="<<(it->second.refCount>0?"yes":"idle-keep")<<"\n";
}

void SharedSceneResources::noteGpuAllocations(const std::string& contentKey,
                                              const std::vector<uint64_t>& buffers,
                                              const std::vector<uint64_t>& images){
  std::lock_guard lock(mu_);
  auto it=entries_.find(contentKey);
  if(it==entries_.end()) return;
  if(it->second.bufferAllocIds.empty()) it->second.bufferAllocIds=buffers;
  if(it->second.imageAllocIds.empty()) it->second.imageAllocIds=images;
  std::cout<<"[GPU RESOURCE STATS] key="<<contentKey
           <<" buffers="<<it->second.bufferAllocIds.size()
           <<" images="<<it->second.imageAllocIds.size()
           <<" uploadCount="<<it->second.uploadCount
           <<" refCount="<<it->second.refCount<<"\n";
  for(size_t i=0;i<std::min<size_t>(it->second.bufferAllocIds.size(),8);++i)
    std::cout<<"  bufferAllocId["<<i<<"]=0x"<<std::hex<<it->second.bufferAllocIds[i]<<std::dec<<"\n";
  for(size_t i=0;i<std::min<size_t>(it->second.imageAllocIds.size(),8);++i)
    std::cout<<"  imageAllocId["<<i<<"]=0x"<<std::hex<<it->second.imageAllocIds[i]<<std::dec<<"\n";
}

SharedSceneStats SharedSceneResources::stats(const std::string& contentKey) const{
  std::lock_guard lock(mu_);
  SharedSceneStats s; s.contentKey=contentKey; s.deviceGeneration=deviceGeneration_;
  auto it=entries_.find(contentKey);
  if(it==entries_.end()) return s;
  s.path=it->second.path; s.uploadCount=it->second.uploadCount; s.refCount=it->second.refCount;
  s.bufferAllocIds=it->second.bufferAllocIds; s.imageAllocIds=it->second.imageAllocIds;
  return s;
}

bool SharedSceneResources::has(const std::string& contentKey) const{
  std::lock_guard lock(mu_);
  return entries_.count(contentKey)!=0;
}

size_t SharedSceneResources::entryCount() const{
  std::lock_guard lock(mu_);
  return entries_.size();
}

RetireResult SharedSceneResources::tryEvictIdle(const std::string& contentKey){
  std::unique_lock lock(mu_);
  auto it=entries_.find(contentKey);
  if(it==entries_.end()) return RetireResult::Missing;
  if(it->second.refCount>0){
    std::cout<<"[P1 RETIRE] key="<<contentKey<<" refCount="<<it->second.refCount<<" evict=no in-use\n";
    return RetireResult::InUse;
  }
  auto& e=it->second;
  const auto currentEpoch=e.useEpoch;
  if(!retireDevice_||!retireQueue_){
    std::cout<<"[P1 RETIRE] key="<<contentKey<<" fence=none evict=yes idle-drop\n";
    entries_.erase(it);
    return RetireResult::Evicted;
  }
  if(e.retireFence!=VK_NULL_HANDLE){
    const auto status=vkGetFenceStatus(retireDevice_, e.retireFence);
    if(status==VK_SUCCESS){
      vkDestroyFence(retireDevice_, e.retireFence, nullptr);
      e.retireFence=VK_NULL_HANDLE;
      if(e.retireEpoch==currentEpoch){
        std::cout<<"[P1 RETIRE] key="<<contentKey<<" fence=signaled evict=yes\n";
        entries_.erase(it);
        return RetireResult::Evicted;
      }
      e.retireEpoch=0;
    }else if(status!=VK_NOT_READY){
      throw std::runtime_error("vkGetFenceStatus retire fence failed");
    }else{
      std::cout<<"[P1 RETIRE] key="<<contentKey<<" fence=pending evict=defer epoch="<<e.retireEpoch<<"\n";
      return RetireResult::Deferred;
    }
  }
  VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence=VK_NULL_HANDLE;
  const auto createFenceStatus=vkCreateFence(retireDevice_, &fc, nullptr, &fence);
  if(createFenceStatus!=VK_SUCCESS)
    throw std::runtime_error("vkCreateFence retire fence failed");
  VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  std::unique_lock<std::mutex> qlock(externalQueueMutex_?*externalQueueMutex_:queueMutex_);
  lock.unlock();
  const auto submit=vkQueueSubmit(retireQueue_, 1, &sub, fence);
  qlock.unlock();
  if(submit!=VK_SUCCESS){
    vkDestroyFence(retireDevice_, fence, nullptr);
    throw std::runtime_error("vkQueueSubmit retire fence failed");
  }
  lock.lock();
  it=entries_.find(contentKey);
  if(it==entries_.end()){
    vkWaitForFences(retireDevice_, 1, &fence, VK_TRUE, 10000000000ull);
    vkDestroyFence(retireDevice_, fence, nullptr);
    return RetireResult::Evicted;
  }
  if(it->second.refCount>0){
    it->second.retireFence=fence;
    it->second.retireEpoch=currentEpoch;
    std::cout<<"[P1 RETIRE] key="<<contentKey<<" fence=submitted evict=defer revived=yes epoch="<<currentEpoch<<"\n";
    return RetireResult::Deferred;
  }
  it->second.retireFence=fence;
  it->second.retireEpoch=currentEpoch;
  std::cout<<"[P1 RETIRE] key="<<contentKey<<" fence=submitted evict=defer epoch="<<currentEpoch<<"\n";
  return RetireResult::Deferred;
}

SharedSceneStats SharedSceneHandle::statsSnapshot() const{
  SharedSceneStats s; s.contentKey=contentKey; return s;
}
