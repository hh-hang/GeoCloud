#include "amf_runtime.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <unordered_set>

namespace geocloud {

std::string amfResultToString(AMF_RESULT res) {
  switch (res) {
    case AMF_OK: return "AMF_OK";
    case AMF_FAIL: return "AMF_FAIL";
    case AMF_UNEXPECTED: return "AMF_UNEXPECTED";
    case AMF_ACCESS_DENIED: return "AMF_ACCESS_DENIED";
    case AMF_INVALID_ARG: return "AMF_INVALID_ARG";
    case AMF_OUT_OF_RANGE: return "AMF_OUT_OF_RANGE";
    case AMF_OUT_OF_MEMORY: return "AMF_OUT_OF_MEMORY";
    case AMF_INVALID_POINTER: return "AMF_INVALID_POINTER";
    case AMF_NO_INTERFACE: return "AMF_NO_INTERFACE";
    case AMF_NOT_IMPLEMENTED: return "AMF_NOT_IMPLEMENTED";
    case AMF_NOT_SUPPORTED: return "AMF_NOT_SUPPORTED";
    case AMF_NOT_FOUND: return "AMF_NOT_FOUND";
    case AMF_ALREADY_INITIALIZED: return "AMF_ALREADY_INITIALIZED";
    case AMF_NOT_INITIALIZED: return "AMF_NOT_INITIALIZED";
    case AMF_INVALID_FORMAT: return "AMF_INVALID_FORMAT";
    case AMF_WRONG_STATE: return "AMF_WRONG_STATE";
    case AMF_FILE_NOT_OPEN: return "AMF_FILE_NOT_OPEN";
    case AMF_NO_DEVICE: return "AMF_NO_DEVICE";
    case AMF_DIRECTX_FAILED: return "AMF_DIRECTX_FAILED";
    case AMF_OPENCL_FAILED: return "AMF_OPENCL_FAILED";
    case AMF_GLX_FAILED: return "AMF_GLX_FAILED";
    case AMF_XV_FAILED: return "AMF_XV_FAILED";
    case AMF_ALSA_FAILED: return "AMF_ALSA_FAILED";
    case AMF_EOF: return "AMF_EOF";
    case AMF_REPEAT: return "AMF_REPEAT";
    case AMF_INPUT_FULL: return "AMF_INPUT_FULL";
    case AMF_RESOLUTION_CHANGED: return "AMF_RESOLUTION_CHANGED";
    case AMF_RESOLUTION_UPDATED: return "AMF_RESOLUTION_UPDATED";
    case AMF_INVALID_DATA_TYPE: return "AMF_INVALID_DATA_TYPE";
    case AMF_INVALID_RESOLUTION: return "AMF_INVALID_RESOLUTION";
    case AMF_CODEC_NOT_SUPPORTED: return "AMF_CODEC_NOT_SUPPORTED";
    case AMF_SURFACE_FORMAT_NOT_SUPPORTED: return "AMF_SURFACE_FORMAT_NOT_SUPPORTED";
    case AMF_SURFACE_MUST_BE_SHARED: return "AMF_SURFACE_MUST_BE_SHARED";
    case AMF_DECODER_NOT_PRESENT: return "AMF_DECODER_NOT_PRESENT";
    case AMF_DECODER_SURFACE_ALLOCATION_FAILED: return "AMF_DECODER_SURFACE_ALLOCATION_FAILED";
    case AMF_DECODER_NO_FREE_SURFACES: return "AMF_DECODER_NO_FREE_SURFACES";
    case AMF_ENCODER_NOT_PRESENT: return "AMF_ENCODER_NOT_PRESENT";
    case AMF_VULKAN_FAILED: return "AMF_VULKAN_FAILED";
    default: return "AMF_RESULT(" + std::to_string(static_cast<int>(res)) + ")";
  }
}

AmfRuntime& AmfRuntime::instance() {
  static AmfRuntime runtime;
  return runtime;
}

AmfRuntime::~AmfRuntime() {
  // 进程退出时由 OS 回收 DLL，避免静态析构顺序晚于驱动卸载引发崩溃。
}

bool AmfRuntime::ensureLoaded(std::string* outError) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (attempted_) {
    if (!loaded_ && outError) *outError = lastError_;
    return loaded_;
  }
  attempted_ = true;

  HMODULE dll = LoadLibraryW(AMF_DLL_NAME);
  if (!dll) {
    lastError_ = "amfrt64.dll missing: install/update AMD Adrenalin driver";
    if (outError) *outError = lastError_;
    return false;
  }

  auto queryVersionFn = reinterpret_cast<AMFQueryVersion_Fn>(
      GetProcAddress(dll, AMF_QUERY_VERSION_FUNCTION_NAME));
  auto initFn = reinterpret_cast<AMFInit_Fn>(
      GetProcAddress(dll, AMF_INIT_FUNCTION_NAME));
  if (!initFn) {
    FreeLibrary(dll);
    lastError_ = "amfrt64.dll missing AMFInit export";
    if (outError) *outError = lastError_;
    return false;
  }

  amf_uint64 ver = AMF_FULL_VERSION;
  if (queryVersionFn && queryVersionFn(&ver) == AMF_OK && ver > 0) {
    runtimeVersion_ = ver;
  } else {
    runtimeVersion_ = AMF_FULL_VERSION;
  }
  const amf_uint64 initVersion = std::min<amf_uint64>(AMF_FULL_VERSION, runtimeVersion_);

  amf::AMFFactory* fac = nullptr;
  const AMF_RESULT res = initFn(initVersion, &fac);
  if (res != AMF_OK || !fac) {
    FreeLibrary(dll);
    lastError_ = "AMFInit failed: " + amfResultToString(res);
    if (outError) *outError = lastError_;
    return false;
  }

  module_ = dll;
  factory_ = fac;
  loaded_ = true;
  std::cout << "[OK] AMD AMF runtime loaded: v"
            << AMF_GET_MAJOR_VERSION(runtimeVersion_) << "."
            << AMF_GET_MINOR_VERSION(runtimeVersion_) << "."
            << AMF_GET_SUBMINOR_VERSION(runtimeVersion_) << "\n";
  return true;
}

bool AmfRuntime::isAvailable() {
  return ensureLoaded(nullptr);
}

amf::AMFFactory* AmfRuntime::factory() {
  std::string err;
  if (!ensureLoaded(&err)) {
    throw std::runtime_error(err);
  }
  return factory_;
}

std::vector<std::string> AmfRuntime::querySupportedVulkanDeviceExtensions(VkPhysicalDevice phys) {
  std::vector<std::string> result;
  if (!phys || !ensureLoaded(nullptr)) return result;

  uint32_t availCount = 0;
  if (vkEnumerateDeviceExtensionProperties(phys, nullptr, &availCount, nullptr) != VK_SUCCESS || availCount == 0) {
    return result;
  }
  std::vector<VkExtensionProperties> avail(availCount);
  if (vkEnumerateDeviceExtensionProperties(phys, nullptr, &availCount, avail.data()) != VK_SUCCESS) {
    return result;
  }
  std::unordered_set<std::string> supported;
  supported.reserve(availCount);
  for (const auto& prop : avail) {
    supported.insert(prop.extensionName);
  }

  amf::AMFContextPtr baseCtx;
  if (factory_->CreateContext(&baseCtx) != AMF_OK || !baseCtx) {
    return result;
  }
  amf::AMFContext1Ptr ctx1(baseCtx);
  if (ctx1) {
    amf_size extCount = 0;
    if (ctx1->GetVulkanDeviceExtensions(&extCount, nullptr) == AMF_OK && extCount > 0) {
      std::vector<const char*> names(extCount, nullptr);
      if (ctx1->GetVulkanDeviceExtensions(&extCount, names.data()) == AMF_OK) {
        std::unordered_set<std::string> seen;
        for (amf_size i = 0; i < extCount; ++i) {
          if (!names[i] || !*names[i]) continue;
          std::string name(names[i]);
          if (supported.count(name) && seen.insert(name).second) {
            result.push_back(std::move(name));
          }
        }
      }
    }
  }
  baseCtx->Terminate();
  return result;
}

void AmfVulkanContext::init(VkInstance instance, VkPhysicalDevice physical, VkDevice device) {
  terminate();
  if (!instance || !physical || !device) {
    throw std::runtime_error("AmfVulkanContext::init requires valid Vulkan handles");
  }
  auto* fac = AmfRuntime::instance().factory();
  amf::AMFTrace* trace = nullptr;
  if (fac->GetTrace(&trace) == AMF_OK && trace) {
    trace->EnableWriter(AMF_TRACE_WRITER_CONSOLE, true);
    trace->SetGlobalLevel(AMF_TRACE_WARNING);
    if (const char* lvl = std::getenv("GEOCLOUD_AMF_TRACE"); lvl && *lvl && *lvl != '0') {
      trace->SetGlobalLevel(AMF_TRACE_DEBUG);
    }
  }
  amf::AMFContextPtr baseCtx;
  AMF_RESULT res = fac->CreateContext(&baseCtx);
  if (res != AMF_OK || !baseCtx) {
    throw std::runtime_error("AMF CreateContext failed: " + amfResultToString(res));
  }
  amf::AMFContext1Ptr ctx1(baseCtx);
  if (!ctx1) {
    baseCtx->Terminate();
    throw std::runtime_error("AMFContext1 interface unavailable");
  }

  amfDevice = {};
  amfDevice.cbSizeof = sizeof(amf::AMFVulkanDevice);
  amfDevice.pNext = nullptr;
  amfDevice.hInstance = instance;
  amfDevice.hPhysicalDevice = physical;
  amfDevice.hDevice = device;

  res = ctx1->InitVulkan(&amfDevice);
  if (res != AMF_OK) {
    ctx1->Terminate();
    throw std::runtime_error("AMF InitVulkan failed: " + amfResultToString(res));
  }

  context = ctx1;
  vkInstance = instance;
  vkPhysical = physical;
  vkDevice = device;
}

void AmfVulkanContext::terminate() {
  if (context) {
    context->Terminate();
    context = nullptr;
  }
  vkInstance = VK_NULL_HANDLE;
  vkPhysical = VK_NULL_HANDLE;
  vkDevice = VK_NULL_HANDLE;
}

AmfVulkanContext::~AmfVulkanContext() {
  terminate();
}

} // namespace geocloud
