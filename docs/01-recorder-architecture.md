# 01 · `pie-recorder` 架构设计（Headless 四轨同步采集引擎）

## 1. 为什么采用「Headless 伴侣进程 + 按需下载」？

Pie AICut 主客户端的核心定位是 **轻量级 WebGPU 导演审片台 + Agent-Native 剪辑引擎**（安装包目标 ~25MB）。为了既做到 Screen Studio 级的采集体验，又不把主包拖成 300MB 的重型软件，`pie-recorder` 遵循以下四条硬边界：

1. **进程隔离、按需下载**：主客户端不内嵌 `libobs`；用户首次点击【录制】时从静态索引按 SHA-256 校验下载安装到 `~/.pie-aicut/plugins/pie-recorder/`。
2. **零 Qt UI 负担**：`pie-recorder` 不携带 OBS 的 Qt 前端，仅作为本机后台采集内核，通过 `127.0.0.1` HTTP + SSE 接受 Pie AICut 控制（协议见 `protocol/recorder-ipc.v1.md`）。
3. **四轨源头分离**：从录制第 1 帧起就分离屏幕、摄像头、麦克风、系统音与交互事件流，不做任何不可逆的画面烘烤。
4. **素材直落用户目录**：录制产物直接写入用户项目工作目录（如 `D:/videos/ep01/recordings/rec-.../`），停录后 Pie AICut 按路径直读，零媒体拷贝。

---

## 2. 逻辑架构图

```text
┌──────────────────────────────────────────────────────────┐
│                  Pie AICut Desktop (Tauri)               │
│   极简录制浮条 / 设备选择 / 实时电平条 / 审片台 + MCP    │
└───────────────┬────────────────────────────▲─────────────┘
                │ HTTP + Bearer Token        │ SSE (100ms 状态流)
                ▼                            │ & 停录自动交接
┌──────────────────────────────────────────────────────────┐
│                 pie-recorder (Headless C++)              │
│                                                          │
│  ┌──────────────────────┐     ┌───────────────────────┐  │
│  │  libobs Core Engine  │     │  Platform Input Hook  │  │
│  │                      │     │  Win: RawInput/LLHook │  │
│  │  Main obs_view_t     │     │  Mac: CGEventTap      │  │
│  │   └─ Screen (无光标) │     └───────────┬───────────┘  │
│  │   └─ Audio Mix 0:Mic │                 │              │
│  │   └─ Audio Mix 1:Sys │                 ▼              │
│  │        │             │       ┌───────────────────┐    │
│  │        ▼ screen.mkv  │       │ Unified ClockSync │    │
│  │                      │       │ (os_gettime_ns()) │    │
│  │  Cam obs_view_add2() │       └─────────┬─────────┘    │
│  │   └─ Camera 独立源   │                 │              │
│  │        │             │                 ▼              │
│  │        ▼ camera.mkv  │       Async EventWriter        │
│  └────────┬─────────────┘                 │              │
│           │ 停录零重编码 Remux (<0.5s)    ▼              │
│           ▼                         events.jsonl         │
│   screen.mp4 + camera.mp4                                │
│   mic.m4a + system.m4a + bundle.json                     │
└──────────────────────────────────────────────────────────┘
```

---

## 3. 五大“做到极致”的核心机制

### 3.1 剥离系统原生光标（`capture_cursor = false`）
- 屏幕采集源默认关闭系统光标绘制（`display.cursorBakedIn = false`）。
- 后期 Pie AICut 读取 `events.jsonl` 里的 `(tSec, x, y, shape)`，用 WebGPU 矢量渲染高分光标、点击波纹、加速拖尾与光标放大，**无需对原片做图像擦除（Inpainting）**，在 4K 推镜放大 2.5 倍时光标依然刀锋般锐利。
- 若遇到某些特殊全屏独占应用无法剥离光标，可在 `bundle.json` 中标记 `cursorBakedIn: true`，Pie AICut 自动切换为“只推镜聚焦、不重复叠加光标”。

### 3.2 统一单调时钟（Zero A/V & Cursor Drift）
- `libobs` 内部所有音视频帧时间戳均源于 `os_gettime_ns()`（Windows 上为 `QueryPerformanceCounter`，macOS 上为 `mach_absolute_time`）。
- `InputHook` 严禁使用 `std::chrono::system_clock`（受 NTP 校时跳变影响），必须统一调用 `ClockSync::nowNs()`（直接绑定 `os_gettime_ns()`），并以屏幕输出首帧 PTS 为 `clock.originMonotonicNs`。
- 即使连续录制 2 小时、中间暂停/恢复多次，鼠标点击、键盘提示与视频画面仍保持毫秒级帧对齐。

### 3.3 防崩损双阶段落盘（MKV → MP4/M4A 零重编码）
- 录制进行中一律写入 **Matroska (`.mkv`)** 容器；哪怕突然断电、显卡驱动重置或进程被杀，已落盘的 MKV 数据依然完整可恢复。
- 按下停止键后，调用 `libavformat` 执行纯数据包拷贝（不重新编码，耗时通常 `< 0.5s`）：
  - `screen.mkv` 拆封为：`screen.mp4`（纯视频）+ `mic.m4a`（音轨 0）+ `system.m4a`（音轨 1）
  - `camera.mkv` 封装为：`camera.mp4`
- 拆封完成后原子替换写出 `bundle.json`（先写 `.tmp` 再 `rename`）。

### 3.4 隐私优先的键盘遥测策略
- `events.jsonl` 默认 **`rawKeystrokes: false`**：只记录含修饰键的快捷键组合（如 `Ctrl + Shift + P`、`⌘ + S`）与导航/确认键（`Enter`、`Escape`、`Tab`、`F1–F12`），**绝不记录普通密码或聊天明文打字**。
- 仅在用户显式勾选“录制逐字击键（打字教学模式）”时开启原始按键记录，并在录制浮条明显提示。

### 3.5 多屏与高 DPI 坐标精准归一化
- Windows 启用 Per-Monitor V2 DPI Awareness（`SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)`），确保 `GetCursorPos` 与 `boundsPx` 同属物理像素坐标系；
- macOS 结合 `NSScreen.backingScaleFactor` 将 Quartz 点坐标映射回捕获矩形的 `[0..1]` 归一化坐标，确保 Retina 2x 屏与外接 1x 屏混用时鼠标不偏移。
