#include "../src/demand/frame_demand_controller.h"
#include <cassert>
#include <cstdlib>
#include <iostream>

int main(){
  _putenv_s("GEOCLOUD_RENDER_MODE", "hybrid");
  _putenv_s("GEOCLOUD_IDLE_TIMEOUT_MS", "50");
  _putenv_s("GEOCLOUD_IDLE_RENDER_FPS", "1");
  service98::FrameDemandController demand;
  assert(demand.mode() == service98::RenderMode::Hybrid);
  using Clock = service98::FrameDemandController::Clock;
  auto t0 = Clock::now();
  assert(demand.shouldRender(t0, false) == true); // no reusable frame yet
  assert(demand.hasReusableFrame());
  // Immediately after render, still within idle timeout because noteRendered cleared dirty but lastInteraction was set at construct/mark.
  // Wait past idle timeout.
  auto later = t0 + std::chrono::milliseconds(80);
  // Force interaction age by waiting; mark nothing.
  bool skip = !demand.shouldRender(later, true);
  // May still render due to idleRenderFps floor of 1fps if lastRender was recent (<1s). With idleRenderFps=1 and lastRender=t0, later=t0+80ms should SKIP.
  assert(skip);
  assert(demand.skipCount() >= 1);
  assert(demand.reuseCount() >= 1);
  demand.noteCameraMotion(true);
  assert(demand.shouldRender(later + std::chrono::milliseconds(1), true) == true);
  assert(demand.wakeupCount() >= 1);

  _putenv_s("GEOCLOUD_IDLE_ENCODE_FPS", "1");
  service98::FrameDemandController encodeDemand;
  auto e0 = Clock::now();
  assert(encodeDemand.shouldEncode(e0, true, false) == true);
  assert(encodeDemand.shouldEncode(e0 + std::chrono::milliseconds(80), false, false) == false);
  assert(encodeDemand.encodeSkipCount() >= 1);
  assert(encodeDemand.shouldEncode(e0 + std::chrono::milliseconds(80), false, true) == true);

  // Idle PLI: encode immediately, do not treat as camera interaction / render wakeup.
  auto tPli = later + std::chrono::milliseconds(200);
  assert(!demand.shouldRender(tPli, true));
  const auto wakes = demand.wakeupCount();
  demand.noteKeyframeRequest();
  assert(!demand.shouldRender(tPli + std::chrono::milliseconds(1), true));
  assert(demand.wakeupCount() == wakes);
  assert(demand.shouldEncode(tPli + std::chrono::milliseconds(1), false, true) == true);
  assert(!demand.shouldRender(tPli + std::chrono::milliseconds(2), true));
  demand.noteCameraMotion(true);
  assert(demand.shouldRender(tPli + std::chrono::milliseconds(3), true) == true);
  assert(demand.wakeupCount() > wakes);
  std::cout << "[PHASEB DEMAND] PASS hybrid skip/wakeup/encode-skip/pli-idle\n";
  return 0;
}
