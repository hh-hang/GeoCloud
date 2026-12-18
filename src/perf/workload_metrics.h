#pragma once
#include "../cache/tile_content_cache.h"
#include <nlohmann/json.hpp>
#include <string>

namespace perf {

using Json = nlohmann::json;

Json tileCacheMetrics(const std::string& scope, const cache::TileCacheStats& stats);

} // namespace perf
