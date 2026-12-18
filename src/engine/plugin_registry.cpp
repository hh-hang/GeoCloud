#include "geocloud/plugin.hpp"

namespace geocloud {

PluginRegistry& PluginRegistry::instance() {
  static PluginRegistry reg;
  return reg;
}

Status PluginRegistry::addFactory(const std::string& name, PluginFactory factory) {
  if (name.empty() || !factory) return Fail(ErrorCode::InvalidArgument, "bad plugin factory");
  for (const auto& f : factories_) {
    if (f.first == name) return Fail(ErrorCode::InvalidArgument, "plugin already registered: " + name);
  }
  factories_.push_back({name, std::move(factory)});
  return Ok();
}

std::vector<std::string> PluginRegistry::list() const {
  std::vector<std::string> names;
  for (const auto& f : factories_) names.push_back(f.first);
  return names;
}

Status PluginRegistry::loadAll(PluginContext& ctx) {
  unloadAll();
  for (const auto& f : factories_) {
    auto plugin = f.second();
    if (!plugin) return Fail(ErrorCode::Internal, "factory returned null: " + f.first);
    auto st = plugin->initialize(ctx);
    if (!st) return st;
    if (auto* ds = dynamic_cast<IDatasetProvider*>(plugin.get())) {
      if (ctx.datasets) {
        auto rs = ds->registerDatasets(*ctx.datasets);
        if (!rs) return rs;
      }
    }
    loaded_.push_back(std::move(plugin));
  }
  return Ok();
}

Status PluginRegistry::unloadAll() {
  for (auto it = loaded_.rbegin(); it != loaded_.rend(); ++it) {
    (void)(*it)->shutdown();
  }
  loaded_.clear();
  return Ok();
}

} // namespace geocloud
