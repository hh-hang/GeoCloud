#pragma once
#include "engine.hpp"
#include "error.hpp"
#include <string>

namespace geocloud {

// 对外会话句柄包装（阶段 B）。编码/WebRTC 仍在 geocloud_server 服务路径。
class Session {
public:
  Session() = default;
  Session(Engine* engine, SessionHandle handle) : engine_(engine), handle_(std::move(handle)) {}

  const std::string& id() const { return handle_.id; }
  bool valid() const { return engine_ && !handle_.id.empty(); }

  Status destroy() {
    if (!engine_) return Fail(ErrorCode::InvalidState, "null engine");
    auto st = engine_->destroySession(handle_.id);
    handle_ = {};
    return st;
  }

private:
  Engine* engine_ = nullptr;
  SessionHandle handle_{};
};

} // namespace geocloud
