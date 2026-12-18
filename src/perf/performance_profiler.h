#pragma once
#include <fstream>
#include <filesystem>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <unordered_map>
#include <vector>
#include <nlohmann/json.hpp>

namespace perf {

using Json = nlohmann::json;

class PerformanceProfiler {
public:
  static PerformanceProfiler& instance();

  void configureFromEnv(const std::filesystem::path& defaultDirectory);
  bool enabled() const;
  std::filesystem::path outputDirectory() const;
  void record(const std::string& category, Json payload);

private:
  PerformanceProfiler() = default;
  static std::string scalarToString(const Json& value);
  void ensureConfiguredLocked();
  void writeCsvLocked(const std::string& category, const Json& payload);

  mutable std::mutex mu_;
  bool configured_ = false;
  bool enabled_ = false;
  std::filesystem::path dir_;
  std::optional<std::ofstream> jsonl_;
  std::unordered_map<std::string, std::vector<std::string>> csvColumns_;
};

} // namespace perf
