#pragma once
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace demand {

// 阶段 D-2/D-3：共享优先的当前需求，再可选预测预加载 URI。
class TileDemandHub {
public:
  TileDemandHub(){
    enabled_ = envFlag("GEOCLOUD_DEMAND_MERGE", false);
  }

  bool enabled() const { return enabled_; }

  void publish(const std::string& sessionId, const std::vector<std::string>& uris){
    if (!enabled_) return;
    std::lock_guard<std::mutex> g(mu_);
    auto& slot = demands_[sessionId];
    slot.clear();
    slot.insert(uris.begin(), uris.end());
  }

  // 共享优先，再私有当前（受 budget 限制）；再 predict（独立 predictBudget）。
  // 跳过已就绪 URI。合并关闭时，当前为 myDemand 前 N，再 predict。
  std::vector<std::string> planLoads(const std::string& sessionId,
                                     const std::vector<std::string>& myDemand,
                                     const std::unordered_set<std::string>& alreadyReady,
                                     int budget,
                                     const std::vector<std::string>& predict = {},
                                     int predictBudget = 0){
    std::vector<std::string> out;
    std::unordered_set<std::string> planned;

    auto appendUnique = [&](const std::string& u, int cap){
      if (static_cast<int>(out.size()) >= cap) return false;
      if (u.empty() || alreadyReady.count(u) || !planned.insert(u).second) return true;
      out.push_back(u);
      return static_cast<int>(out.size()) < cap;
    };

    if (budget > 0) {
      if (!enabled_) {
        for (const auto& u : myDemand) {
          if (!appendUnique(u, budget)) break;
        }
      } else {
        std::unordered_map<std::string, int> refcount;
        {
          std::lock_guard<std::mutex> g(mu_);
          demands_[sessionId].clear();
          demands_[sessionId].insert(myDemand.begin(), myDemand.end());
          for (const auto& kv : demands_) {
            for (const auto& u : kv.second) ++refcount[u];
          }
        }

        std::vector<std::string> shared, privat;
        std::unordered_set<std::string> seen;
        for (const auto& u : myDemand) {
          if (u.empty() || alreadyReady.count(u) || !seen.insert(u).second) continue;
          if (refcount[u] >= 2) shared.push_back(u);
          else privat.push_back(u);
        }

        for (const auto& u : shared) {
          if (!appendUnique(u, budget)) break;
        }
        if (static_cast<int>(out.size()) < budget) {
          for (const auto& u : privat) {
            if (!appendUnique(u, budget)) break;
          }
        }

        {
          std::lock_guard<std::mutex> g(mu_);
          ++planCount_;
          lastShared_ = shared.size();
          lastPrivate_ = privat.size();
          if (!shared.empty()) ++sharedHitPlans_;
        }
      }
    }

    size_t predictPlanned = 0;
    if (predictBudget > 0) {
      const int cap = static_cast<int>(out.size()) + predictBudget;
      for (const auto& u : predict) {
        const size_t before = out.size();
        const bool hasCapacity = appendUnique(u, cap);
        if (out.size() > before) ++predictPlanned;
        if (!hasCapacity) break;
      }
    }

    {
      std::lock_guard<std::mutex> g(mu_);
      lastPredict_ = predictPlanned;
      if (predictPlanned) ++predictPlans_;
    }
    return out;
  }

  size_t planCount() const { std::lock_guard<std::mutex> g(mu_); return planCount_; }
  size_t sharedHitPlans() const { std::lock_guard<std::mutex> g(mu_); return sharedHitPlans_; }
  size_t lastShared() const { std::lock_guard<std::mutex> g(mu_); return lastShared_; }
  size_t lastPrivate() const { std::lock_guard<std::mutex> g(mu_); return lastPrivate_; }
  size_t lastPredict() const { std::lock_guard<std::mutex> g(mu_); return lastPredict_; }
  size_t predictPlans() const { std::lock_guard<std::mutex> g(mu_); return predictPlans_; }

private:
  static bool envFlag(const char* name, bool fallback){
    const char* v = std::getenv(name);
    if (!v || !*v) return fallback;
    std::string s(v);
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s == "1" || s == "true" || s == "yes" || s == "on";
  }

  bool enabled_ = false;
  mutable std::mutex mu_;
  std::unordered_map<std::string, std::unordered_set<std::string>> demands_;
  size_t planCount_ = 0;
  size_t sharedHitPlans_ = 0;
  size_t lastShared_ = 0;
  size_t lastPrivate_ = 0;
  size_t lastPredict_ = 0;
  size_t predictPlans_ = 0;
};

} // namespace demand
