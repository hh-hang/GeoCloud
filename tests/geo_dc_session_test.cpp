#include "geo/geo_dc_session.h"
#include <vsg/ui/UIEvent.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

static int gFails = 0;
static void expect(bool ok, const char* name){
  if (!ok) { std::printf("[FAIL] %s\n", name); ++gFails; }
  else std::printf("[PASS] %s\n", name);
}

int main(){
  using namespace geo;

  GeoDcSession sess;
  sess.setOriginFromLonLatHeight({112.94, 28.23, 0.0});
  expect(sess.originValid && sess.ecefLookAt, "d1-origin");
  expect(std::fabs(sess.cam.target.lonDeg - 112.94) < 1e-9, "d1-bootstrap-flyto");

  sess.enqueue(Json::parse(
    R"({"type":"geo-camera","operation":"flyTo","lon":112.94,"lat":28.23,"heightM":0,"rangeM":1000})"));
  sess.enqueue(Json::parse(
    R"({"type":"geo-camera","operation":"orbit","dYaw":0.15,"dPitch":0})"));
  expect(sess.drainCameraCommands() == 2, "d1-drain-cam-2");
  expect(sess.geoCameraCommands == 2, "d1-cam-counter");
  expect(std::fabs(sess.cam.rangeM - 1000.0) < 1e-9, "d1-flyto-range");

  sess.presentFrame(sess.cameraFrame(77, 1280, 720));
  expect(sess.lastPresentedFrameId == 77, "d1-present-id");
  auto notice = sess.presentedFrameNotice();
  expect(notice["type"] == "presented-frame" && notice["presentedFrameId"] == 77, "d1-notice-json");
  expect(notice.contains("camera") && notice["camera"]["rangeM"] == 1000.0, "d1-notice-camera");

  sess.enqueue(Json::parse(
    R"({"type":"geo-pick","requestId":42,"presentedFrameId":77,"normalizedScreenX":0.5,"normalizedScreenY":0.5})"));
  sess.enqueue(Json::parse(
    R"({"type":"geo-pick","presentedFrameId":999,"normalizedScreenX":0.5,"normalizedScreenY":0.5})"));
  auto replies = sess.drainPickRequests();
  expect(replies.size() == 2, "d1-pick-replies-2");
  expect(replies[0].value("ok", false) == true && replies[0]["type"] == "geo-pick-result", "d1-pick-ok");
  expect(replies[0].value("requestId", 0) == 42, "d1-pick-request-id");
  expect(std::fabs(replies[0].value("lon", 0.0) - 112.94) < 0.5, "d1-pick-lon");
  expect(replies[1].value("ok", true) == false, "d1-pick-reject-unknown");
  expect(sess.geoPickOk == 1 && sess.geoPickFail == 1, "d1-pick-counters");

  sess.enqueue(Json::parse(R"({"type":"geo-pick","presentedFrameId":"bad"})"));
  auto bad = sess.drainPickRequests();
  expect(bad.size() == 1 && bad[0].value("ok", true) == false, "d1-pick-malformed");

  sess.enqueue(Json::parse(R"({"type":"camera","dx":1})"));
  expect(sess.drainCameraCommands() == 0, "d1-ignores-legacy-camera-type");

  sess.presentFrame(sess.cameraFrame(88, 1280, 720));
  const auto framed = sess.cameraFrame(88, 1280, 720);
  sess.enqueue(Json{
    {"type", "geo-camera"}, {"operation", "worldToWindow"}, {"requestId", 3},
    {"presentedFrameId", 88},
    {"ecef", Json::array({framed.centerEcef.x, framed.centerEcef.y, framed.centerEcef.z})},
  });
  expect(sess.drainCameraCommands() == 1, "window-command");
  auto window = sess.takeCameraReplies();
  expect(window.size() == 1 && window[0].value("ok", false) == true, "window-ok");
  expect(window[0].value("presentedFrameId", 0) == 88 && window[0].value("presented", false) == true, "window-frame");
  expect(std::fabs(window[0].value("x", 0.0) - 640.0) < 1.0 && std::fabs(window[0].value("y", 0.0) - 360.0) < 1.0, "window-center");

  sess.enqueue(Json{
    {"type", "geo-camera"}, {"operation", "worldToWindow"}, {"requestId", 4},
    {"presentedFrameId", 999},
    {"ecef", Json::array({framed.centerEcef.x, framed.centerEcef.y, framed.centerEcef.z})},
  });
  sess.enqueue(Json{
    {"type", "geo-camera"}, {"operation", "worldToWindow"}, {"requestId", 5},
    {"presentedFrameId", 88},
    {"ecef", Json::array({framed.eyeEcef.x, framed.eyeEcef.y, framed.eyeEcef.z})},
  });
  expect(sess.drainCameraCommands() == 2, "window-reject-commands");
  auto rejected = sess.takeCameraReplies();
  expect(rejected.size() == 2 && rejected[0].value("error", "") == "unknown-presentedFrameId", "window-unknown-frame");
  expect(rejected[1].value("error", "") == "behind-camera", "window-behind-camera");

  sess.enqueue(Json{
    {"type", "geo-camera"}, {"operation", "flyTo"}, {"requestId", 8},
    {"lon", 112.94}, {"lat", 28.23}, {"heightM", 0}, {"rangeM", 900},
  });
  expect(sess.drainCameraCommands() == 1, "instant-fly-command");
  auto instant = sess.takeCameraReplies();
  expect(instant.size() == 1 && instant[0].value("phase", "") == "complete" && instant[0].value("cancelled", true) == false, "instant-fly-complete");
  expect(std::fabs(sess.cam.rangeM - 900.0) < 1e-6, "instant-fly-range");

  GeoDcSession moving;
  moving.globeControls = true;
  moving.globe.bindScene({}, {});
  moving.globe.resize(800, 600, 45.0);
  moving.globe.place(10.0, 20.0, 8000.0, 0.2, 0.4);
  moving.enqueue(Json{
    {"type", "geo-camera"}, {"operation", "flyTo"}, {"requestId", 11},
    {"lon", 30.0}, {"lat", 10.0}, {"heightM", 0.0}, {"rangeM", 4000.0}, {"duration", 0.4},
  });
  expect(moving.drainCameraCommands() == 1 && moving.takeCameraReplies().empty(), "flight-defers");
  const auto started = vsg::clock::now();
  moving.globe.tick(started + std::chrono::milliseconds(80));
  expect(moving.takeFlightReplies().empty(), "flight-still-running");
  moving.globe.tick(started + std::chrono::seconds(1));
  auto finished = moving.takeFlightReplies();
  expect(finished.size() == 1 && finished[0].value("phase", "") == "complete" && finished[0].value("requestId", 0) == 11, "flight-completes");

  moving.enqueue(Json{
    {"type", "geo-camera"}, {"operation", "flyTo"}, {"requestId", 12},
    {"lon", 12.0}, {"lat", 8.0}, {"rangeM", 5000.0}, {"duration", 5.0},
  });
  expect(moving.drainCameraCommands() == 1, "flight-restart");
  moving.enqueue(Json{
    {"type", "geo-camera"}, {"operation", "controller"}, {"action", "zoom"}, {"phase", "wheel"},
    {"nx", 0.5}, {"ny", 0.5}, {"delta", 0.05},
  });
  expect(moving.drainCameraCommands() == 1, "flight-wheel");
  auto cancelled = moving.takeFlightReplies();
  expect(cancelled.size() == 1 && cancelled[0].value("phase", "") == "cancelled" && cancelled[0].value("requestId", 0) == 12, "flight-cancelled");

  if (gFails) {
    std::printf("[GEOCLOUD D1 DC] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD D1 DC] PASS\n");
  return 0;
}
