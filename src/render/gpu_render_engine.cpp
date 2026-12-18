#include "gpu_render_engine.h"
#ifdef GEOCLOUD_HAS_CUDA
#include <cuda.h>
#endif
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {

constexpr uint32_t kVendorNvidia = 0x10DE;
constexpr uint32_t kVendorAmd = 0x1002;

GpuVendor vendorFromId(uint32_t vendorId) {
  if (vendorId == kVendorNvidia) return GpuVendor::Nvidia;
  if (vendorId == kVendorAmd) return GpuVendor::Amd;
  return GpuVendor::Other;
}

VideoBackendKind requestedVideoBackendFromEnv() {
  const char* raw = std::getenv("GEOCLOUD_VIDEO_BACKEND");
  if (!raw || !*raw) return VideoBackendKind::Auto;
  std::string s(raw);
  for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  if (s == "auto") return VideoBackendKind::Auto;
  if (s == "nvenc" || s == "cuda" || s == "nvidia") return VideoBackendKind::Nvenc;
  if (s == "amf" || s == "amd") return VideoBackendKind::Amf;
  throw std::runtime_error("Invalid GEOCLOUD_VIDEO_BACKEND: " + s + " (expected auto, nvenc, or amf)");
}

vsg::ref_ptr<vsg::PhysicalDevice> pickVulkanPhysicalDevice(
    const vsg::Instance::PhysicalDevices& devices,
    int gpuOrdinal,
    VideoBackendKind requestedBackend,
    std::array<uint8_t, 16>& outUuid,
    VkPhysicalDeviceProperties& outProps) {
  auto queryInfo = [](VkPhysicalDevice vkDev, VkPhysicalDeviceProperties& props, std::array<uint8_t, 16>& uuid) {
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props2.pNext = &id;
    vkGetPhysicalDeviceProperties2(vkDev, &props2);
    props = props2.properties;
    std::memcpy(uuid.data(), id.deviceUUID, VK_UUID_SIZE);
  };

#ifdef GEOCLOUD_HAS_CUDA
  if (requestedBackend != VideoBackendKind::Amf) {
    CUdevice cudaDevice{};
    CUuuid cudaUuid{};
    const bool cudaOk = (cuInit(0) == CUDA_SUCCESS &&
                         cuDeviceGet(&cudaDevice, gpuOrdinal) == CUDA_SUCCESS &&
                         cuDeviceGetUuid(&cudaUuid, cudaDevice) == CUDA_SUCCESS);
    if (cudaOk) {
      for (const auto& device : devices) {
        VkPhysicalDeviceProperties props{};
        std::array<uint8_t, 16> uuid{};
        queryInfo(device->vk(), props, uuid);
        if (std::memcmp(uuid.data(), cudaUuid.bytes, VK_UUID_SIZE) == 0) {
          outUuid = uuid;
          outProps = props;
          return device;
        }
      }
      if (requestedBackend == VideoBackendKind::Nvenc) {
        throw std::runtime_error("No Vulkan device matches CUDA device " + std::to_string(gpuOrdinal));
      }
    } else if (requestedBackend == VideoBackendKind::Nvenc) {
      throw std::runtime_error("Cannot select CUDA device " + std::to_string(gpuOrdinal) +
                               " (GEOCLOUD_VIDEO_BACKEND=nvenc)");
    }
  }
#else
  if (requestedBackend == VideoBackendKind::Nvenc) {
    throw std::runtime_error("This build does not include NVIDIA CUDA/NVENC support (rebuild with NVENC SDK)");
  }
#endif

  struct Candidate {
    vsg::ref_ptr<vsg::PhysicalDevice> dev;
    VkPhysicalDeviceProperties props{};
    std::array<uint8_t, 16> uuid{};
    int priority = 0;
  };
  std::vector<Candidate> candidates;
  candidates.reserve(devices.size());
  for (const auto& device : devices) {
    Candidate c;
    c.dev = device;
    queryInfo(device->vk(), c.props, c.uuid);
    const bool isDiscrete = c.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    const bool isIntegrated = c.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    const bool isAmd = c.props.vendorID == kVendorAmd;
    const bool isNvidia = c.props.vendorID == kVendorNvidia;
    if (requestedBackend == VideoBackendKind::Amf && !isAmd) {
      continue;
    }
    int score = 0;
    if (isDiscrete) score += 100;
    else if (isIntegrated) score += 50;
    if (isAmd) score += 20;
    else if (isNvidia) score += 10;
    c.priority = score;
    candidates.push_back(std::move(c));
  }
  if (candidates.empty()) {
    if (requestedBackend == VideoBackendKind::Amf) {
      throw std::runtime_error("No AMD Vulkan GPU found (GEOCLOUD_VIDEO_BACKEND=amf)");
    }
    throw std::runtime_error("GpuRenderEngine: no suitable Vulkan physical device found");
  }
  std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
    return a.priority > b.priority;
  });
  const size_t idx = (gpuOrdinal >= 0 && static_cast<size_t>(gpuOrdinal) < candidates.size())
                         ? static_cast<size_t>(gpuOrdinal)
                         : 0;
  outUuid = candidates[idx].uuid;
  outProps = candidates[idx].props;
  return candidates[idx].dev;
}

} // namespace

GpuRenderEngine::~GpuRenderEngine() {
  sharedGlb = {};
  scenes.reset();
  if (amfContext) {
    amfContext->terminate();
    amfContext.reset();
  }
  deviceHolder.shutdown();
}

void GpuRenderEngine::start(const std::string& modelPath, int gpuOrdinal) {
  info.modelPath = modelPath;
  info.gpuOrdinal = gpuOrdinal;
#ifdef _WIN32
  info.pid = GetCurrentProcessId();
#endif
  info.deviceGeneration = 1;
  const VideoBackendKind requestedBackend = requestedVideoBackendFromEnv();

  deviceHolder.createInstance();
  auto devices = deviceHolder.instance->getPhysicalDevices();
  if (devices.empty()) throw std::runtime_error("GpuRenderEngine: no physical devices");

  VkPhysicalDeviceProperties props{};
  std::array<uint8_t, 16> uuid{};
  auto pick = pickVulkanPhysicalDevice(devices, gpuOrdinal, requestedBackend, uuid, props);

  info.gpuName = props.deviceName;
  info.vendorId = props.vendorID;
  info.vendor = vendorFromId(props.vendorID);
  info.deviceUuid = uuid;

  if (requestedBackend == VideoBackendKind::Nvenc) {
    info.videoBackend = VideoBackendKind::Nvenc;
  } else if (requestedBackend == VideoBackendKind::Amf) {
    info.videoBackend = VideoBackendKind::Amf;
  } else {
#if defined(GEOCLOUD_HAS_CUDA) && defined(GEOCLOUD_HAS_AMF)
    info.videoBackend = (info.vendor == GpuVendor::Nvidia) ? VideoBackendKind::Nvenc : VideoBackendKind::Amf;
#elif defined(GEOCLOUD_HAS_CUDA)
    info.videoBackend = VideoBackendKind::Nvenc;
#else
    info.videoBackend = VideoBackendKind::Amf;
#endif
  }

#ifndef GEOCLOUD_HAS_AMF
  if (info.videoBackend == VideoBackendKind::Amf) {
    throw std::runtime_error("AMD AMF backend is not compiled in this build (run scripts/install_deps.ps1 to fetch .local-deps/amf)");
  }
#endif

  deviceHolder.physical = pick;
  uint32_t qn = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(pick->vk(), &qn, nullptr);
  std::vector<VkQueueFamilyProperties> qs(qn);
  vkGetPhysicalDeviceQueueFamilyProperties(pick->vk(), &qn, qs.data());
  uint32_t family = 0;
  bool found = false;
  for (uint32_t i = 0; i < qn; ++i) {
    if (qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
      family = i;
      found = true;
      break;
    }
  }
  if (!found) throw std::runtime_error("GpuRenderEngine: no graphics queue");

  std::vector<std::string> extraExts;
  const bool useAmf = (info.videoBackend == VideoBackendKind::Amf);
#ifdef GEOCLOUD_HAS_AMF
  if (useAmf) {
    extraExts = geocloud::AmfRuntime::instance().querySupportedVulkanDeviceExtensions(pick->vk());
  }
#endif
  deviceHolder.createDevice(pick->vk(), family, extraExts, useAmf);

#ifdef GEOCLOUD_HAS_AMF
  if (useAmf) {
    amfContext = std::make_shared<geocloud::AmfVulkanContext>();
    amfContext->init(deviceHolder.instance->vk(), pick->vk(), deviceHolder.device->vk());
  }
#endif

  scenes = std::make_unique<SharedSceneResources>(info.deviceGeneration);
  VkQueue queue = VK_NULL_HANDLE;
  vkGetDeviceQueue(deviceHolder.device->vk(), family, 0, &queue);
  scenes->configureRetirement(deviceHolder.device->vk(), queue, &scenes->queueMutex());
  if (!modelPath.empty()) sharedGlb = scenes->loadOrGet("default-glb", modelPath);
  std::cout << "[GPU ENGINE READY] pid=" << info.pid
            << " deviceGeneration=" << info.deviceGeneration
            << " gpu=\"" << info.gpuName << "\""
            << " backend=" << videoBackendName(info.videoBackend)
            << " model=" << modelPath
            << " key=" << sharedGlb.contentKey << "\n";
}

void GpuRenderEngine::loadModel(const std::string& modelPath) {
  if (!scenes) throw std::runtime_error("engine not started");
  if (modelPath.empty()) throw std::runtime_error("modelPath empty");
  info.modelPath = modelPath;
  sharedGlb = scenes->loadOrGet("default-glb", modelPath);
  std::cout << "[GPU ENGINE LOAD] model=" << modelPath << " key=" << sharedGlb.contentKey << "\n";
}

SharedSceneHandle GpuRenderEngine::attachSharedGlb(const std::string& sessionId) {
  if (!scenes) throw std::runtime_error("engine not started");
  if (!scenes->has(sharedGlb.contentKey))
    sharedGlb = scenes->loadOrGet("default-glb", info.modelPath);
  else
    std::cout << "[RESOURCE CACHE HIT] attach session=" << sessionId << " key=" << sharedGlb.contentKey << "\n";
  scenes->acquire(sharedGlb.contentKey, sessionId);
  return sharedGlb;
}

void GpuRenderEngine::detachSession(const std::string& sessionId) {
  if (scenes && !sharedGlb.contentKey.empty())
    scenes->release(sharedGlb.contentKey, sessionId);
}
