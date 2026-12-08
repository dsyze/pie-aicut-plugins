#include "input_hook.hpp"

#ifdef _WIN32

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <future>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace pie_recorder {

namespace {

std::string wideToUtf8(const wchar_t* wstr, int len = -1) {
  if (!wstr || (len == 0)) return {};
  const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, len, nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return {};
  std::string out(static_cast<size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wstr, len, out.data(), needed, nullptr, nullptr);
  if (len < 0 && !out.empty() && out.back() == '\0') out.pop_back();
  return out;
}

std::string detectWinCursorShape() {
  CURSORINFO ci{};
  ci.cbSize = sizeof(CURSORINFO);
  if (!GetCursorInfo(&ci) || (ci.flags & CURSOR_SHOWING) == 0) {
    return "hidden";
  }

  static const HCURSOR hArrow = LoadCursor(nullptr, IDC_ARROW);
  static const HCURSOR hHand = LoadCursor(nullptr, IDC_HAND);
  static const HCURSOR hIBeam = LoadCursor(nullptr, IDC_IBEAM);
  static const HCURSOR hCross = LoadCursor(nullptr, IDC_CROSS);
  static const HCURSOR hWait = LoadCursor(nullptr, IDC_WAIT);
  static const HCURSOR hAppStarting = LoadCursor(nullptr, IDC_APPSTARTING);
  static const HCURSOR hSizeWE = LoadCursor(nullptr, IDC_SIZEWE);
  static const HCURSOR hSizeNS = LoadCursor(nullptr, IDC_SIZENS);
  static const HCURSOR hSizeNESW = LoadCursor(nullptr, IDC_SIZENESW);
  static const HCURSOR hSizeNWSE = LoadCursor(nullptr, IDC_SIZENWSE);
  static const HCURSOR hNo = LoadCursor(nullptr, IDC_NO);

  if (ci.hCursor == hArrow) return "arrow";
  if (ci.hCursor == hHand) return "pointer";
  if (ci.hCursor == hIBeam) return "ibeam";
  if (ci.hCursor == hCross) return "crosshair";
  if (ci.hCursor == hWait) return "wait";
  if (ci.hCursor == hAppStarting) return "progress";
  if (ci.hCursor == hSizeWE) return "resize_ew";
  if (ci.hCursor == hSizeNS) return "resize_ns";
  if (ci.hCursor == hSizeNESW) return "resize_nesw";
  if (ci.hCursor == hSizeNWSE) return "resize_nwse";
  if (ci.hCursor == hNo) return "not_allowed";
  return "custom";
}

bool isModifierVk(DWORD vk) {
  switch (vk) {
    case VK_SHIFT:
    case VK_LSHIFT:
    case VK_RSHIFT:
    case VK_CONTROL:
    case VK_LCONTROL:
    case VK_RCONTROL:
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
    case VK_LWIN:
    case VK_RWIN:
      return true;
    default:
      return false;
  }
}

bool isNavigationOrFunctionKey(DWORD vk) {
  if (vk >= VK_F1 && vk <= VK_F24) return true;
  switch (vk) {
    case VK_RETURN:
    case VK_ESCAPE:
    case VK_TAB:
    case VK_BACK:
    case VK_DELETE:
    case VK_INSERT:
    case VK_HOME:
    case VK_END:
    case VK_PRIOR:
    case VK_NEXT:
    case VK_LEFT:
    case VK_RIGHT:
    case VK_UP:
    case VK_DOWN:
    case VK_SNAPSHOT:
      return true;
    default:
      return false;
  }
}

std::string formatVkName(DWORD vk) {
  if (vk >= 'A' && vk <= 'Z') {
    return std::string(1, static_cast<char>(vk));
  }
  if (vk >= '0' && vk <= '9') {
    return std::string(1, static_cast<char>(vk));
  }
  if (vk >= VK_F1 && vk <= VK_F24) {
    return "F" + std::to_string(vk - VK_F1 + 1);
  }
  switch (vk) {
    case VK_RETURN: return "Enter";
    case VK_ESCAPE: return "Escape";
    case VK_TAB: return "Tab";
    case VK_SPACE: return "Space";
    case VK_BACK: return "Backspace";
    case VK_DELETE: return "Delete";
    case VK_INSERT: return "Insert";
    case VK_HOME: return "Home";
    case VK_END: return "End";
    case VK_PRIOR: return "PageUp";
    case VK_NEXT: return "PageDown";
    case VK_LEFT: return "Left";
    case VK_RIGHT: return "Right";
    case VK_UP: return "Up";
    case VK_DOWN: return "Down";
    case VK_SNAPSHOT: return "PrintScreen";
    case VK_OEM_PLUS: return "=";
    case VK_OEM_MINUS: return "-";
    case VK_OEM_COMMA: return ",";
    case VK_OEM_PERIOD: return ".";
    case VK_OEM_1: return ";";
    case VK_OEM_2: return "/";
    case VK_OEM_3: return "`";
    case VK_OEM_4: return "[";
    case VK_OEM_5: return "\\";
    case VK_OEM_6: return "]";
    case VK_OEM_7: return "'";
    default: {
      UINT ch = MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR);
      if (ch >= 33 && ch <= 126) {
        return std::string(1, static_cast<char>(ch));
      }
      return {};
    }
  }
}

class WinInputHook;
WinInputHook* g_activeHook = nullptr;
std::mutex g_hookRegistryMu;

class WinInputHook final : public InputHook {
 public:
  ~WinInputHook() override { stop(); }

  bool start(const CaptureBoundsPx& bounds,
             const TelemetryOptions& options,
             const ClockSync& clock,
             TelemetryLineCallback onEvent) override {
    stop();

    bounds_ = bounds;
    options_ = options;
    clock_ = &clock;
    onEvent_ = std::move(onEvent);

    const uint32_t hz = options_.mouseMoveHz > 0 ? options_.mouseMoveHz : 120;
    minMoveIntervalNs_ = 1000000000ULL / hz;
    lastMoveNs_ = 0;
    lastMovePt_ = {-99999, -99999};
    lastClickTimeMs_ = 0;
    lastClickBtn_.clear();
    lastClickPt_ = {0, 0};
    lastClickCount_ = 0;
    lastShape_.clear();
    lastHwnd_ = nullptr;
    lastRect_ = {0, 0, 0, 0};
    pressedKeys_.clear();

    running_.store(true);
    std::promise<DWORD> tidPromise;
    auto tidFuture = tidPromise.get_future();

    hookThread_ = std::thread([this, p = std::move(tidPromise)]() mutable {
      {
        std::lock_guard<std::mutex> lk(g_hookRegistryMu);
        g_activeHook = this;
      }

      HINSTANCE hInst = GetModuleHandleW(nullptr);
      mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, &WinInputHook::mouseProc, hInst, 0);
      keyHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &WinInputHook::keyboardProc, hInst, 0);

      // Periodic 30Hz timer on the hook thread for cursor shape & active window checks.
      UINT_PTR timerId = SetTimer(nullptr, 0, 33, nullptr);
      p.set_value(GetCurrentThreadId());

      MSG msg;
      while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_TIMER) {
          onTimerTick();
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }

      if (timerId != 0) KillTimer(nullptr, timerId);
      if (mouseHook_) {
        UnhookWindowsHookEx(mouseHook_);
        mouseHook_ = nullptr;
      }
      if (keyHook_) {
        UnhookWindowsHookEx(keyHook_);
        keyHook_ = nullptr;
      }

      {
        std::lock_guard<std::mutex> lk(g_hookRegistryMu);
        if (g_activeHook == this) g_activeHook = nullptr;
      }
    });

    hookThreadId_ = tidFuture.get();
    return true;
  }

  void stop() override {
    if (!running_.exchange(false)) return;
    if (hookThreadId_ != 0) {
      PostThreadMessageW(hookThreadId_, WM_QUIT, 0, 0);
    }
    if (hookThread_.joinable()) {
      hookThread_.join();
    }
    hookThreadId_ = 0;
  }

 private:
  static LRESULT CALLBACK mouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_activeHook != nullptr) {
      g_activeHook->handleMouse(wParam, reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam));
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
  }

  static LRESULT CALLBACK keyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_activeHook != nullptr) {
      g_activeHook->handleKeyboard(wParam, reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam));
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
  }

  double normX(LONG px) const {
    return static_cast<double>(px - bounds_.x) / static_cast<double>(std::max<int32_t>(1, bounds_.width));
  }

  double normY(LONG py) const {
    return static_cast<double>(py - bounds_.y) / static_cast<double>(std::max<int32_t>(1, bounds_.height));
  }

  static double round6(double v) {
    return std::round(v * 1000000.0) / 1000000.0;
  }

  void emitJson(nlohmann::json& j, uint64_t tNs) {
    if (!onEvent_) return;
    j["tNs"] = tNs;
    j["tSec"] = round6(static_cast<double>(tNs) / 1e9);
    onEvent_(j.dump());
  }

  void handleMouse(WPARAM wParam, const MSLLHOOKSTRUCT* ms) {
    if (!ms || !clock_ || clock_->isPaused()) return;
    const uint64_t now = ClockSync::nowNs();
    const uint64_t tNs = clock_->toMediaNs(now);

    const double x = normX(ms->pt.x);
    const double y = normY(ms->pt.y);
    const bool inBounds = (x >= 0.0 && x <= 1.0 && y >= 0.0 && y <= 1.0);

    if (wParam == WM_MOUSEMOVE) {
      if (ms->pt.x == lastMovePt_.x && ms->pt.y == lastMovePt_.y) return;
      if (now - lastMoveNs_ < minMoveIntervalNs_) return;
      lastMoveNs_ = now;
      lastMovePt_ = ms->pt;

      nlohmann::json j = {
          {"type", "mouse_move"},
          {"x", round6(x)},
          {"y", round6(y)},
          {"inBounds", inBounds},
      };
      emitJson(j, tNs);
      return;
    }

    if (wParam == WM_MOUSEWHEEL || wParam == WM_MOUSEHWHEEL) {
      const short rawDelta = static_cast<short>(HIWORD(ms->mouseData));
      const double steps = static_cast<double>(rawDelta) / static_cast<double>(WHEEL_DELTA);
      nlohmann::json j = {
          {"type", "mouse_wheel"},
          {"x", round6(x)},
          {"y", round6(y)},
          {"deltaX", wParam == WM_MOUSEHWHEEL ? round6(steps) : 0.0},
          {"deltaY", wParam == WM_MOUSEWHEEL ? round6(steps) : 0.0},
      };
      emitJson(j, tNs);
      return;
    }

    std::string btn;
    bool isDown = false;
    switch (wParam) {
      case WM_LBUTTONDOWN: btn = "left"; isDown = true; break;
      case WM_LBUTTONUP:   btn = "left"; isDown = false; break;
      case WM_RBUTTONDOWN: btn = "right"; isDown = true; break;
      case WM_RBUTTONUP:   btn = "right"; isDown = false; break;
      case WM_MBUTTONDOWN: btn = "middle"; isDown = true; break;
      case WM_MBUTTONUP:   btn = "middle"; isDown = false; break;
      case WM_XBUTTONDOWN:
        btn = (HIWORD(ms->mouseData) == XBUTTON1) ? "x1" : "x2";
        isDown = true;
        break;
      case WM_XBUTTONUP:
        btn = (HIWORD(ms->mouseData) == XBUTTON1) ? "x1" : "x2";
        isDown = false;
        break;
      default:
        return;
    }

    int clickCount = 1;
    if (isDown) {
      const DWORD nowMs = GetTickCount();
      const UINT dblMs = GetDoubleClickTime();
      const int maxDx = GetSystemMetrics(SM_CXDOUBLECLK);
      const int maxDy = GetSystemMetrics(SM_CYDOUBLECLK);
      if (btn == lastClickBtn_ && (nowMs - lastClickTimeMs_) <= dblMs &&
          std::abs(ms->pt.x - lastClickPt_.x) <= maxDx &&
          std::abs(ms->pt.y - lastClickPt_.y) <= maxDy) {
        clickCount = lastClickCount_ + 1;
      }
      lastClickTimeMs_ = nowMs;
      lastClickBtn_ = btn;
      lastClickPt_ = ms->pt;
      lastClickCount_ = clickCount;
    } else {
      clickCount = std::max(1, lastClickCount_);
    }

    nlohmann::json j = {
        {"type", isDown ? "mouse_down" : "mouse_up"},
        {"x", round6(x)},
        {"y", round6(y)},
        {"inBounds", inBounds},
        {"button", btn},
        {"clickCount", clickCount},
    };
    emitJson(j, tNs);
  }

  void handleKeyboard(WPARAM wParam, const KBDLLHOOKSTRUCT* kb) {
    if (!kb || !clock_ || clock_->isPaused()) return;
    if (!options_.captureHotkeys && !options_.captureRawKeystrokes) return;

    const DWORD vk = kb->vkCode;
    const bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    const bool isKeyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);

    if (isKeyUp) {
      pressedKeys_.erase(vk);
      return;
    }
    if (!isKeyDown || isModifierVk(vk)) return;

    // Ignore auto-repeat while held down so keystroke badges stay clean.
    if (pressedKeys_.find(vk) != pressedKeys_.end()) return;
    pressedKeys_.insert(vk);

    const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool win = ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) ||
                     ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);

    const bool hasPrimaryModifier = ctrl || alt || win;
    const bool isNavOrFn = isNavigationOrFunctionKey(vk);

    // Privacy guard: ignore plain typing unless rawKeystrokes is explicitly requested.
    if (!options_.captureRawKeystrokes && !hasPrimaryModifier && !isNavOrFn) {
      return;
    }

    const std::string keyName = formatVkName(vk);
    if (keyName.empty()) return;

    std::vector<std::string> mods;
    if (ctrl) mods.emplace_back("Ctrl");
    if (alt) mods.emplace_back("Alt");
    if (shift) mods.emplace_back("Shift");
    if (win) mods.emplace_back("Win");

    std::string combo;
    for (const auto& m : mods) {
      combo += m + " + ";
    }
    combo += keyName;

    const uint64_t tNs = clock_->toMediaNs(ClockSync::nowNs());
    nlohmann::json j = {
        {"type", "hotkey"},
        {"modifiers", mods},
        {"key", keyName},
        {"displayCombo", combo},
    };
    emitJson(j, tNs);
  }

  void onTimerTick() {
    if (!clock_ || clock_->isPaused()) return;
    const uint64_t tNs = clock_->toMediaNs(ClockSync::nowNs());

    if (options_.captureCursorShape) {
      const std::string shape = detectWinCursorShape();
      if (shape != lastShape_) {
        lastShape_ = shape;
        nlohmann::json j = {
            {"type", "cursor_shape"},
            {"shape", shape},
        };
        emitJson(j, tNs);
      }
    }

    if (options_.captureActiveWindow) {
      HWND fg = GetForegroundWindow();
      if (fg) {
        RECT rc{};
        if (FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
          GetWindowRect(fg, &rc);
        }
        const bool rectChanged =
            std::abs(rc.left - lastRect_.left) > 2 || std::abs(rc.top - lastRect_.top) > 2 ||
            std::abs(rc.right - lastRect_.right) > 2 || std::abs(rc.bottom - lastRect_.bottom) > 2;

        if (fg != lastHwnd_ || rectChanged) {
          lastHwnd_ = fg;
          lastRect_ = rc;

          wchar_t titleBuf[512]{};
          const int titleLen = GetWindowTextW(fg, titleBuf, 511);
          const std::string title = wideToUtf8(titleBuf, titleLen);

          std::string appName;
          DWORD pid = 0;
          GetWindowThreadProcessId(fg, &pid);
          if (pid != 0) {
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (proc) {
              wchar_t exeBuf[MAX_PATH]{};
              DWORD exeLen = MAX_PATH;
              if (QueryFullProcessImageNameW(proc, 0, exeBuf, &exeLen)) {
                appName = std::filesystem::path(wideToUtf8(exeBuf, static_cast<int>(exeLen)))
                              .filename()
                              .string();
              }
              CloseHandle(proc);
            }
          }

          const double rx = normX(rc.left);
          const double ry = normY(rc.top);
          const double rw =
              static_cast<double>(std::max<LONG>(1, rc.right - rc.left)) /
              static_cast<double>(std::max<int32_t>(1, bounds_.width));
          const double rh =
              static_cast<double>(std::max<LONG>(1, rc.bottom - rc.top)) /
              static_cast<double>(std::max<int32_t>(1, bounds_.height));

          nlohmann::json j = {
              {"type", "window_focus"},
              {"window",
               {
                   {"appName", appName},
                   {"title", title},
                   {"rect", {round6(rx), round6(ry), round6(rw), round6(rh)}},
               }},
          };
          emitJson(j, tNs);
        }
      }
    }
  }

  CaptureBoundsPx bounds_;
  TelemetryOptions options_;
  const ClockSync* clock_ = nullptr;
  TelemetryLineCallback onEvent_;

  std::atomic<bool> running_{false};
  std::thread hookThread_;
  DWORD hookThreadId_ = 0;
  HHOOK mouseHook_ = nullptr;
  HHOOK keyHook_ = nullptr;

  uint64_t minMoveIntervalNs_ = 8333333ULL;
  uint64_t lastMoveNs_ = 0;
  POINT lastMovePt_{-99999, -99999};

  DWORD lastClickTimeMs_ = 0;
  std::string lastClickBtn_;
  POINT lastClickPt_{0, 0};
  int lastClickCount_ = 0;

  std::string lastShape_;
  HWND lastHwnd_ = nullptr;
  RECT lastRect_{0, 0, 0, 0};
  std::unordered_set<DWORD> pressedKeys_;
};

}  // namespace

std::unique_ptr<InputHook> InputHook::createPlatformHook() {
  return std::make_unique<WinInputHook>();
}

}  // namespace pie_recorder

#endif  // _WIN32
