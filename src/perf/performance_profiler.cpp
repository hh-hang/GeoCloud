#include "performance_profiler.h"
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <ctime>

namespace perf {

PerformanceProfiler& PerformanceProfiler::instance(){
  static PerformanceProfiler profiler;
  return profiler;
}

void PerformanceProfiler::configureFromEnv(const std::filesystem::path& defaultDirectory){
  configured_ = true;
  const char* enabledEnv = std::getenv("GEOCLOUD_PERF_ENABLE");
  enabled_ = enabledEnv && std::string(enabledEnv) != "0";
  if (!enabled_) return;
  if (const char* dirEnv = std::getenv("GEOCLOUD_PERF_DIR"); dirEnv && *dirEnv) dir_ = dirEnv;
  else dir_ = defaultDirectory;
  std::filesystem::create_directories(dir_);
  jsonl_.emplace(dir_ / "perf.jsonl", std::ios::app);
}

bool PerformanceProfiler::enabled() const{
  std::lock_guard<std::mutex> lock(mu_);
  return enabled_;
}

std::filesystem::path PerformanceProfiler::outputDirectory() const{
  std::lock_guard<std::mutex> lock(mu_);
  return dir_;
}

void PerformanceProfiler::ensureConfiguredLocked(){
  if (!configured_){
    configured_ = true;
    const char* enabledEnv = std::getenv("GEOCLOUD_PERF_ENABLE");
    enabled_ = enabledEnv && std::string(enabledEnv) != "0";
    if (!enabled_) return;
    if (const char* dirEnv = std::getenv("GEOCLOUD_PERF_DIR"); dirEnv && *dirEnv) dir_ = dirEnv;
    else dir_ = "build/perf";
    std::filesystem::create_directories(dir_);
    jsonl_.emplace(dir_ / "perf.jsonl", std::ios::app);
  }
}

std::string PerformanceProfiler::scalarToString(const Json& value){
  if (value.is_string()) return value.get<std::string>();
  if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
  if (value.is_number_integer()) return std::to_string(value.get<long long>());
  if (value.is_number_unsigned()) return std::to_string(value.get<unsigned long long>());
  if (value.is_number_float()) return std::to_string(value.get<double>());
  if (value.is_null()) return "";
  return value.dump(-1, ' ', false, Json::error_handler_t::replace);
}

void PerformanceProfiler::writeCsvLocked(const std::string& category, const Json& payload){
  if (!payload.is_object()) return;
  auto& columns = csvColumns_[category];
  std::vector<std::string> newColumns;
  for (auto it = payload.begin(); it != payload.end(); ++it){
    if (!it.value().is_primitive()) continue;
    if (std::find(columns.begin(), columns.end(), it.key()) == columns.end()) newColumns.push_back(it.key());
  }
  if (!newColumns.empty()){
    columns.insert(columns.end(), newColumns.begin(), newColumns.end());
    std::ofstream rewrite(dir_ / (category + ".csv"), std::ios::trunc);
    bool first = true;
    for (const auto& c : columns){
      if (!first) rewrite << ',';
      rewrite << c;
      first = false;
    }
    rewrite << "\n";
  }
  std::ofstream out(dir_ / (category + ".csv"), std::ios::app);
  bool first = true;
  for (const auto& c : columns){
    if (!first) out << ',';
    if (payload.contains(c)) out << '"' << scalarToString(payload.at(c)) << '"';
    first = false;
  }
  out << "\n";
}

void PerformanceProfiler::record(const std::string& category, Json payload){
  std::lock_guard<std::mutex> lock(mu_);
  ensureConfiguredLocked();
  if (!enabled_) return;
  payload["category"] = category;
  if (!payload.contains("timestampMs")) payload["timestampMs"] = static_cast<long long>(std::time(nullptr)) * 1000ll;
  if (jsonl_ && *jsonl_) (*jsonl_) << payload.dump(-1, ' ', false, Json::error_handler_t::replace) << "\n";
  writeCsvLocked(category, payload);
}

} // namespace perf
