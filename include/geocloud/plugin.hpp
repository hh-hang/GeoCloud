#pragma once
#include "dataset_registry.hpp"
#include "error.hpp"
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace geocloud {

// 插件不得创建 VkDevice / CUDA 上下文，仅使用 Engine 拥有的 GPU。
struct PluginContext {
  DatasetRegistry* datasets = nullptr;
  // 有意不暴露 VkDevice / CudaContext 句柄。
};

class IPlugin {
public:
  virtual ~IPlugin() = default;
  virtual const char* name() const = 0;
  virtual const char* kind() const = 0; // DatasetProvider|TerrainProvider|…
  virtual Status initialize(PluginContext& ctx) = 0;
  virtual Status shutdown() = 0;
};

class IDatasetProvider : public IPlugin {
public:
  const char* kind() const override { return "DatasetProvider"; }
  virtual Status registerDatasets(DatasetRegistry& registry) = 0;
};

using PluginFactory = std::function<std::unique_ptr<IPlugin>()>;

class PluginRegistry {
public:
  static PluginRegistry& instance();

  Status addFactory(const std::string& name, PluginFactory factory);
  std::vector<std::string> list() const;
  Status loadAll(PluginContext& ctx);
  Status unloadAll();
  size_t loadedCount() const { return loaded_.size(); }

  // 显式拒绝，避免插件走创建设备路径。
  static Status rejectIndependentVkDevice() {
    return Fail(ErrorCode::InvalidState, "plugins must not create VkDevice; use Engine GPU");
  }

private:
  std::vector<std::pair<std::string, PluginFactory>> factories_;
  std::vector<std::unique_ptr<IPlugin>> loaded_;
};

// 编译期注册辅助结构。
struct PluginAutoRegister {
  PluginAutoRegister(const char* name, PluginFactory factory) {
    (void)PluginRegistry::instance().addFactory(name, std::move(factory));
  }
};

#define GEOCLOUD_REGISTER_PLUGIN(Name, FactoryExpr) \
  static ::geocloud::PluginAutoRegister geoCloudPluginReg_##Name(#Name, FactoryExpr)

} // namespace geocloud
