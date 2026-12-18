#pragma once

#include <vulkan/vulkan.h>

#ifdef GEOCLOUD_HAS_AMF
#include <core/Context.h>
#include <core/Factory.h>
#include <core/VulkanAMF.h>
#endif

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace geocloud {

#ifdef GEOCLOUD_HAS_AMF

// 进程内单例：动态加载系统自带 amfrt64.dll 并持有 AMFFactory。
class AmfRuntime {
public:
  static AmfRuntime& instance();

  // 尝试加载并初始化 AMF；失败时返回 false 并填充 outError。
  bool ensureLoaded(std::string* outError = nullptr);
  bool isAvailable();
  amf::AMFFactory* factory();
  amf_uint64 runtimeVersion() const { return runtimeVersion_; }

  // 在创建 VkDevice 前查询 AMF 所需并被 phys 支持的 Vulkan 设备扩展列表。
  std::vector<std::string> querySupportedVulkanDeviceExtensions(VkPhysicalDevice phys);

private:
  AmfRuntime() = default;
  ~AmfRuntime();
  AmfRuntime(const AmfRuntime&) = delete;
  AmfRuntime& operator=(const AmfRuntime&) = delete;

  std::mutex mutex_;
  bool attempted_ = false;
  bool loaded_ = false;
  void* module_ = nullptr;
  amf::AMFFactory* factory_ = nullptr;
  amf_uint64 runtimeVersion_ = 0;
  std::string lastError_;
};

// 绑定到指定 VkDevice 的共享 AMFContext1，允许同一 GPU 上双路编码会话安全共享上下文。
struct AmfVulkanContext {
  amf::AMFVulkanDevice amfDevice{};
  amf::AMFContext1Ptr context;
  std::mutex submitMutex;
  VkInstance vkInstance = VK_NULL_HANDLE;
  VkPhysicalDevice vkPhysical = VK_NULL_HANDLE;
  VkDevice vkDevice = VK_NULL_HANDLE;

  void init(VkInstance instance, VkPhysicalDevice physical, VkDevice device);
  void terminate();
  ~AmfVulkanContext();
};

std::string amfResultToString(AMF_RESULT res);

#else

// 未编译 AMF 后端时的轻量占位类型，保持 GpuRenderEngine / VideoBackendConfig 头文件无条件编译。
struct AmfVulkanContext {
  void terminate() {}
};

#endif

} // namespace geocloud
