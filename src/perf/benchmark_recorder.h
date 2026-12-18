#pragma once
#include "performance_profiler.h"
#include <cstdlib>
#include <utility>

namespace perf {

inline void recordBenchmarkEvent(const std::string& category, Json payload){
  payload["scenario"] = std::getenv("GEOCLOUD_PERF_SCENARIO") ? std::getenv("GEOCLOUD_PERF_SCENARIO") : "unspecified";
  PerformanceProfiler::instance().record(category, std::move(payload));
}

} // namespace perf
