#pragma once
#include <string>

namespace geocloud {

enum class ErrorCode {
  Ok = 0,
  InvalidState = 1,
  InvalidArgument = 2,
  NotInitialized = 3,
  AlreadyStarted = 4,
  NotStarted = 5,
  SessionNotFound = 6,
  Internal = 100
};

struct Status {
  ErrorCode code = ErrorCode::Ok;
  std::string message;
  explicit operator bool() const { return code == ErrorCode::Ok; }
};

inline Status Ok() { return Status{ErrorCode::Ok, {}}; }
inline Status Fail(ErrorCode c, std::string msg) { return Status{c, std::move(msg)}; }

} // namespace geocloud
