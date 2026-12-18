#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <vulkan/vulkan.h>
#include <vsg/all.h>

// 同一 VkDevice 上各 RenderSession 共享的不可变场景内容。
// P0 验证：多会话持引用时 uploadCount 仍为 1，分配 ID 一致。
struct SharedSceneStats {
  std::string contentKey;
  std::string path;
  int uploadCount=0;
  int refCount=0;
  uint64_t deviceGeneration=0;
  std::vector<uint64_t> bufferAllocIds;
  std::vector<uint64_t> imageAllocIds;
};

struct SharedSceneHandle {
  std::string contentKey;
  vsg::ref_ptr<vsg::Node> root;
  SharedSceneStats statsSnapshot() const;
};

enum class RetireResult { Missing, InUse, Deferred, Evicted };

class SharedSceneResources {
public:
  explicit SharedSceneResources(uint64_t deviceGeneration);
  ~SharedSceneResources();
  void configureRetirement(VkDevice device, VkQueue queue, std::mutex* queueMutex);
  std::mutex& queueMutex(){ return queueMutex_; }

  // CPU 侧加载与缓存（尚未 GPU 上传）。每个 key 使 uploadCount 仅增一次。
  SharedSceneHandle loadOrGet(const std::string& datasetId, const std::string& path,
                              vsg::ref_ptr<const vsg::Options> options={});

  void acquire(const std::string& contentKey, const std::string& sessionId);
  void release(const std::string& contentKey, const std::string& sessionId);

  // 记录编译后观测到的 Vulkan buffer/image 句柄（GPU 分配标识）。
  void noteGpuAllocations(const std::string& contentKey,
                          const std::vector<uint64_t>& buffers,
                          const std::vector<uint64_t>& images);

  SharedSceneStats stats(const std::string& contentKey) const;
  bool has(const std::string& contentKey) const;
  size_t entryCount() const;
  RetireResult tryEvictIdle(const std::string& contentKey);

  static std::string makeContentKey(const std::string& datasetId, const std::string& path,
                                    uint64_t deviceGeneration);

private:
  struct Entry {
    std::string path;
    vsg::ref_ptr<vsg::Node> root;
    int uploadCount=0;
    int refCount=0;
    uint64_t useEpoch=0;
    std::vector<std::string> owners;
    std::vector<uint64_t> bufferAllocIds;
    std::vector<uint64_t> imageAllocIds;
    VkFence retireFence=VK_NULL_HANDLE;
    uint64_t retireEpoch=0;
  };

  uint64_t deviceGeneration_=0;
  VkDevice retireDevice_=VK_NULL_HANDLE;
  VkQueue retireQueue_=VK_NULL_HANDLE;
  std::mutex queueMutex_;
  std::mutex* externalQueueMutex_=nullptr;
  mutable std::mutex mu_;
  std::unordered_map<std::string, Entry> entries_;
};
