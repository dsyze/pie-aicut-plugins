#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>

#if PIE_HAVE_LIBOBS
#include <util/platform.h>
#endif

namespace pie_recorder {

struct PauseInterval {
  double startSec = 0.0;
  double endSec = 0.0;
};

/**
 * Unified monotonic clock aligned to libobs os_gettime_ns() and anchored to
 * the exact first screen video frame PTS (originMonotonicNs).
 */
class ClockSync {
 public:
  static uint64_t nowNs() {
#if PIE_HAVE_LIBOBS
    return os_gettime_ns();
#else
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
#endif
  }

  void anchorOrigin(uint64_t originNs) {
    std::lock_guard<std::mutex> lock(mu_);
    originNs_ = originNs;
    paused_ = false;
    pauseStartNs_ = 0;
    accumulatedPauseNs_ = 0;
    pauseIntervals_.clear();
  }

  uint64_t originNs() const {
    std::lock_guard<std::mutex> lock(mu_);
    return originNs_;
  }

  double pause(uint64_t atNs = nowNs()) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!paused_) {
      paused_ = true;
      pauseStartNs_ = atNs;
    }
    return toMediaSecLocked(atNs);
  }

  double resume(uint64_t atNs = nowNs()) {
    std::lock_guard<std::mutex> lock(mu_);
    if (paused_) {
      const double startSec = toMediaSecLocked(pauseStartNs_);
      const uint64_t delta = (atNs > pauseStartNs_) ? (atNs - pauseStartNs_) : 0;
      accumulatedPauseNs_ += delta;
      paused_ = false;
      const double endSec = toMediaSecLocked(atNs);
      pauseIntervals_.push_back({startSec, endSec});
    }
    return toMediaSecLocked(atNs);
  }

  bool isPaused() const {
    std::lock_guard<std::mutex> lock(mu_);
    return paused_;
  }

  uint64_t toMediaNs(uint64_t monotonicNs) const {
    std::lock_guard<std::mutex> lock(mu_);
    return toMediaNsLocked(monotonicNs);
  }

  double toMediaSec(uint64_t monotonicNs) const {
    std::lock_guard<std::mutex> lock(mu_);
    return toMediaSecLocked(monotonicNs);
  }

  std::vector<PauseInterval> pauseIntervals() const {
    std::lock_guard<std::mutex> lock(mu_);
    return pauseIntervals_;
  }

 private:
  uint64_t toMediaNsLocked(uint64_t monotonicNs) const {
    const uint64_t effectiveNs = paused_ ? pauseStartNs_ : monotonicNs;
    if (effectiveNs <= originNs_ + accumulatedPauseNs_) return 0;
    return effectiveNs - originNs_ - accumulatedPauseNs_;
  }

  double toMediaSecLocked(uint64_t monotonicNs) const {
    return static_cast<double>(toMediaNsLocked(monotonicNs)) / 1e9;
  }

  mutable std::mutex mu_;
  uint64_t originNs_ = 0;
  bool paused_ = false;
  uint64_t pauseStartNs_ = 0;
  uint64_t accumulatedPauseNs_ = 0;
  std::vector<PauseInterval> pauseIntervals_;
};

}  // namespace pie_recorder
