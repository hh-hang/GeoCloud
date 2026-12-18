#include "workload_metrics.h"

namespace perf {

Json tileCacheMetrics(const std::string& scope, const cache::TileCacheStats& stats){
  return {
    {"scope", scope},
    {"residents", stats.residents},
    {"hits", stats.hits},
    {"misses", stats.misses},
    {"evictions", stats.evictions},
    {"holds", stats.holds},
    {"sharedEntries", stats.sharedEntries},
    {"softLimit", stats.softLimit}
  };
}

} // namespace perf
