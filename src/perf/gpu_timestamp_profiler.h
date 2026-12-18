#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace perf {

using Json = nlohmann::json;

inline Json unavailableGpuTiming(const char* reason){
  return {
    {"status", "Unavailable"},
    {"reason", reason}
  };
}

inline Json availableGpuTiming(double renderGpuMs, const char* source, bool stale=false){
  Json j{
    {"status", "Available"},
    {"renderGpuMs", renderGpuMs},
    {"source", source ? source : "pipeline"}
  };
  if (stale) j["stale"] = true;
  return j;
}

} // namespace perf
