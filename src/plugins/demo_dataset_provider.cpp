#include "geocloud/plugin.hpp"

// 强制链接锚点，避免 MSVC 从静态库中丢弃本编译单元。
int geocloudForceLinkDemoDatasetProvider() { return 1; }

namespace geocloud {
namespace {

class DemoDatasetProvider final : public IDatasetProvider {
public:
  const char* name() const override { return "DemoDatasetProvider"; }
  Status initialize(PluginContext&) override { return Ok(); }
  Status shutdown() override { return Ok(); }
  Status registerDatasets(DatasetRegistry& registry) override {
    registry.registerDataset({"plugin-demo-points", "vector"});
    registry.registerDataset({"plugin-demo-overlay", "imagery"});
    return Ok();
  }
};

GEOCLOUD_REGISTER_PLUGIN(DemoDatasetProvider, []() {
  return std::unique_ptr<IPlugin>(std::make_unique<DemoDatasetProvider>());
});

} // namespace
} // namespace geocloud
