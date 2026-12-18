#include "../src/demand/live_tile_refresh.h"
#include <cassert>
#include <cstdlib>
#include <iostream>

int main(){
  _putenv_s("GEOCLOUD_LIVE_TILES", "0");
  _putenv_s("GEOCLOUD_TILE_REFRESH_MS", "50");
  service98::LiveTileRefreshController off;
  assert(!off.enabled());
  auto t0 = service98::LiveTileRefreshController::Clock::now();
  assert(!off.shouldRefresh(t0, true, 0, 0, 0, 1, 0, 0));

  _putenv_s("GEOCLOUD_LIVE_TILES", "1");
  _putenv_s("GEOCLOUD_TILE_REFRESH_MS", "50");
  _putenv_s("GEOCLOUD_TILE_MOVE_EPS", "1");
  service98::LiveTileRefreshController on;
  assert(on.enabled());
  assert(on.refreshMs() == 50);

  // Idle encode-only frame: no refresh.
  assert(!on.shouldRefresh(t0, false, 0, 0, 0, 1, 0, 0));

  // First render tick with live camera: refresh.
  assert(on.shouldRefresh(t0, true, 0, 0, 0, 1, 0, 0));
  assert(on.refreshCount() == 1);

  // Same pose within period: skip.
  assert(!on.shouldRefresh(t0 + std::chrono::milliseconds(10), true, 0, 0, 0, 1, 0, 0));

  // Past period but still within epsilon: skip.
  assert(!on.shouldRefresh(t0 + std::chrono::milliseconds(60), true, 0.1, 0, 0, 1, 0, 0));

  // Past period and moved: refresh.
  assert(on.shouldRefresh(t0 + std::chrono::milliseconds(60), true, 5, 0, 0, 1, 0, 0));
  assert(on.refreshCount() == 2);

  std::cout << "[PHASED LIVE TILES] PASS kill-switch/period/epsilon\n";
  return 0;
}
