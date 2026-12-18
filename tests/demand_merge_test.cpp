#include "../src/demand/tile_demand_hub.h"
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void expect(bool ok, const char* label) {
  if (!ok) {
    std::cerr << "[FAIL] " << label << '\n';
    ++failures;
  }
}

} // namespace

int main() {
  _putenv_s("GEOCLOUD_DEMAND_MERGE", "0");
  demand::TileDemandHub off;
  expect(!off.enabled(), "merge disabled");
  const std::vector<std::string> current{"a", "b", "c"};
  const std::vector<std::string> predicted{"p1", "p2"};
  const std::vector<std::string> currentOnly{"a", "b"};
  expect(off.planLoads("A", current, {}, 2) == currentOnly, "current load order with merge disabled");
  expect(off.planLoads("A", current, {}, 2, predicted, 1) == std::vector<std::string>{"a", "b", "p1"},
         "prediction follows current loads with merge disabled");
  expect(off.planLoads("A", current, {}, 2, predicted, 0) == currentOnly, "zero prediction budget");

  _putenv_s("GEOCLOUD_DEMAND_MERGE", "1");
  demand::TileDemandHub hub;
  expect(hub.enabled(), "merge enabled");
  const std::vector<std::string> demandA{"sw1", "shared", "sw2"};
  const std::vector<std::string> demandB{"ne1", "shared", "ne2"};
  hub.publish("A", demandA);
  hub.publish("B", demandB);

  const auto planA = hub.planLoads("A", demandA, {}, 2);
  expect(planA.size() == 2 && planA[0] == "shared" && (planA[1] == "sw1" || planA[1] == "sw2"),
         "shared load comes before private loads");

  const auto planB = hub.planLoads("B", demandB, {"shared"}, 2);
  expect(planB == std::vector<std::string>{"ne1", "ne2"}, "skip an already-ready shared tile");
  expect(hub.sharedHitPlans() >= 1, "count shared load plans");

  const auto predictPlan = hub.planLoads("A", demandA, {}, 2, {"p1", "p2", "p3"}, 2);
  expect(predictPlan.size() == 4 && predictPlan[0] == "shared" &&
         (predictPlan[1] == "sw1" || predictPlan[1] == "sw2") &&
         predictPlan[2] == "p1" && predictPlan[3] == "p2", "separate current and prediction budgets");
  expect(hub.lastPredict() == 2, "count two predicted loads");

  const auto readyPlan = hub.planLoads("A", {"sw1", "shared"}, {"p1"}, 1, predicted, 2);
  expect(readyPlan == std::vector<std::string>{"shared", "p2"}, "skip an already-ready predicted tile");
  expect(hub.lastPredict() == 1, "count one predicted load");

  if (failures) return 1;
  std::cout << "[PHASED DEMAND MERGE] PASS shared-first planning and predictive preload\n";
  return 0;
}
