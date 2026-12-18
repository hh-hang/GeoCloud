#pragma once
#include "geo_camera.h"
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace geo {

// 实际呈现（编码/发送）的相机环，键为 presentedFrameId。
// 拾取必须查此环 — 绝不用实时墙钟相机。
class PresentedFrameCameraRing {
public:
  explicit PresentedFrameCameraRing(size_t capacity = 64)
    : cap_(capacity < 4 ? 4 : capacity), slots_(cap_) {}

  void present(const GeoCameraSnapshot& snap){
    std::lock_guard<std::mutex> lock(mu_);
    slots_[head_].snap = snap;
    slots_[head_].valid = true;
    head_ = (head_ + 1) % cap_;
    if (size_ < cap_) ++size_;
  }

  std::optional<GeoCameraSnapshot> lookup(std::uint64_t presentedFrameId) const {
    std::lock_guard<std::mutex> lock(mu_);
    for (size_t i = 0; i < size_; ++i) {
      const size_t idx = (head_ + cap_ - 1 - i) % cap_;
      if (slots_[idx].valid && slots_[idx].snap.presentedFrameId == presentedFrameId)
        return slots_[idx].snap;
    }
    return std::nullopt;
  }

  size_t size() const {
    std::lock_guard<std::mutex> lock(mu_);
    return size_;
  }

  void clear(){
    std::lock_guard<std::mutex> lock(mu_);
    size_ = 0; head_ = 0;
    for (auto& s : slots_) s.valid = false;
  }

private:
  struct Slot { GeoCameraSnapshot snap{}; bool valid = false; };
  size_t cap_ = 64;
  size_t head_ = 0;
  size_t size_ = 0;
  mutable std::mutex mu_;
  std::vector<Slot> slots_;
};

} // namespace geo
