#include "input_hook.hpp"

#ifdef __APPLE__

#import <ApplicationServices/ApplicationServices.h>
#import <Cocoa/Cocoa.h>

#include <atomic>

namespace pie_recorder {

namespace {

/**
 * macOS global input & cursor telemetry hook stub.
 * Full implementation notes:
 *   - Uses CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
 *     kCGEventTapOptionListenOnly, ...) for passive mouse/click/scroll/hotkey capture.
 *   - Requires Input Monitoring permission (CGPreflightListenEventAccess / CGRequestListenEventAccess).
 *   - Maps logical Cocoa/Quartz point coordinates to captured display.boundsPx using
 *     NSScreen.backingScaleFactor so Retina 2x displays normalize cleanly to [0..1].
 *   - Inspects [NSCursor currentSystemCursor] (or CGSCopyCurrentCursor) for cursor_shape events.
 */
class MacInputHook final : public InputHook {
 public:
  ~MacInputHook() override { stop(); }

  bool start(const CaptureBoundsPx& bounds,
             const TelemetryOptions& options,
             const ClockSync& clock,
             TelemetryLineCallback onEvent) override {
    bounds_ = bounds;
    options_ = options;
    clock_ = &clock;
    onEvent_ = std::move(onEvent);
    running_.store(true);
    return true;
  }

  void stop() override { running_.store(false); }

 private:
  CaptureBoundsPx bounds_;
  TelemetryOptions options_;
  const ClockSync* clock_ = nullptr;
  TelemetryLineCallback onEvent_;
  std::atomic<bool> running_{false};
};

}  // namespace

std::unique_ptr<InputHook> InputHook::createPlatformHook() {
  return std::make_unique<MacInputHook>();
}

}  // namespace pie_recorder

#endif  // __APPLE__
