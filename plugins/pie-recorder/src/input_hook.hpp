#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "clock_sync.hpp"

namespace pie_recorder {

struct CaptureBoundsPx {
  int32_t x = 0;
  int32_t y = 0;
  int32_t width = 1920;
  int32_t height = 1080;
  double scaleFactor = 1.0;
};

struct TelemetryOptions {
  uint32_t mouseMoveHz = 120;
  bool captureCursorShape = true;
  bool captureHotkeys = true;
  bool captureRawKeystrokes = false;
  bool captureActiveWindow = true;
};

using TelemetryLineCallback = std::function<void(std::string jsonLine)>;

/**
 * OS-specific global input & cursor telemetry hook.
 * - Windows: Raw Input + SetWindowsHookEx(WH_MOUSE_LL/WH_KEYBOARD_LL) + GetCursorInfo
 * - macOS:   CGEventTap + NSCursor + NSWorkspace active window bounds
 */
class InputHook {
 public:
  virtual ~InputHook() = default;

  virtual bool start(const CaptureBoundsPx& bounds,
                     const TelemetryOptions& options,
                     const ClockSync& clock,
                     TelemetryLineCallback onEvent) = 0;
  virtual void stop() = 0;

  static std::unique_ptr<InputHook> createPlatformHook();
};

}  // namespace pie_recorder
