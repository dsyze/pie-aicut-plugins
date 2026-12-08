# Recorder IPC & Handoff Protocol (v1)

`pie-recorder` 是一个 **无 Qt 界面的 Headless 采集伴侣进程**，由 Pie AICut 按需拉起（或独立 CLI 启动），仅监听 `127.0.0.1`，并通过随机一次性 Bearer Token 鉴权，防止本机其他网页或无关进程误触发录屏。

---

## 1. 进程启动约定与运行发现

Pie AICut 桌面端（Tauri Rust 侧）从 `~/.pie-aicut/plugins/pie-recorder/` 拉起二进制：

```text
pie-recorder.exe ^
  --host 127.0.0.1 ^
  --port 17431 ^
  --token <32-byte-random-hex> ^
  --parent-pid <pie-aicut-pid> ^
  --bridge-file "%USERPROFILE%\.pie-aicut\bridge.json"
```

- **孤儿进程保护**：传入 `--parent-pid` 后，`pie-recorder` 监控父进程存活；若 Pie AICut 异常退出且当前**未在录制**，`pie-recorder` 自动退出；若**正在录制**，则安全完成当前录制的落盘与 remux 后再退出，不丢素材。
- **运行状态发现文件**（可选，便于 CLI/Agent 调试）：`~/.pie-aicut/plugins/pie-recorder/runtime.json`

```json
{
  "pluginId": "pie-recorder",
  "version": "0.1.0",
  "pid": 18240,
  "url": "http://127.0.0.1:17431",
  "state": "idle",
  "startedAt": "2026-12-08T14:40:00+08:00"
}
```

---

## 2. 控制接口（REST + JSON，端口 `127.0.0.1:<port>`）

除 `GET /api/health` 外，所有请求携带请求头：`Authorization: Bearer <token>`。

| 方法与路由 | 说明 | 关键参数 / 返回值 |
|---|---|---|
| `GET /api/health` | 存活检查与能力探测 | `{ ok, version, obsVersion, state, encoders: ["jim_nvenc","obs_x264"], permissions }` |
| `GET /api/devices` | 枚举采集设备 | `{ displays[], windows[], cameras[], microphones[], systemAudioDevices[] }` |
| `GET /api/permissions` | 检查系统权限（重点 macOS） | `{ screenRecording, camera, microphone, inputMonitoring, accessibility }` |
| `POST /api/permissions/request` | 触发系统授权弹窗 | `{ permission: "screen_recording" \| "camera" \| ... }` |
| `POST /api/preview/start` | 开启轻量预检（不写盘） | `{ displayId?, windowId?, cameraId?, micId?, systemAudioId? }` |
| `GET /api/preview/frame?source=screen\|camera&width=640` | 获取单帧 JPEG 预览（用于录制前构图确认） | `image/jpeg`（限频 5–10 FPS，低开销） |
| `POST /api/preview/stop` | 停止预检并释放摄像头占用 | `{ ok: true }` |
| `POST /api/recording/start` | 启动四轨同步录制 | 见下方请求体；返回 `{ ok, bundleId, bundleDir, originMonotonicNs }` |
| `POST /api/recording/pause` | 暂停录制（同步冻结时钟偏移） | `{ ok, pausedAtSec }` |
| `POST /api/recording/resume` | 恢复录制 | `{ ok, resumedAtSec }` |
| `POST /api/recording/marker` | 手动打章节/NG 标记（写进 `events.jsonl`） | `{ label?: string }` → `{ ok, tSec }` |
| `POST /api/recording/stop` | 停止录制、执行零重编码 remux、落盘 `bundle.json` | `{ ok, bundleId, bundlePath, durationSec, tracks, handoff }` |
| `GET /api/events/stream` | **SSE 实时状态流** | 每 100ms 推送：`state`、`elapsedSec`、`micPeakDb`、`sysPeakDb`、`droppedFrames`、`diskFreeBytes`、`eventCount` |
| `POST /api/shutdown` | 优雅关闭伴侣进程 | `{ ok: true }` |

### `POST /api/recording/start` 请求体示例

```json
{
  "outputRoot": "D:/videos/ep01/recordings",
  "bundleId": "rec-20261208-144500",
  "title": "Pie AICut 插件系统演示",
  "screen": {
    "mode": "display",
    "displayId": "DISPLAY1",
    "fps": 60,
    "captureCursor": false,
    "codec": "h264",
    "encoder": "auto",
    "crfOrCqp": 18
  },
  "camera": {
    "enabled": true,
    "deviceId": "usb-cam-0",
    "width": 1920,
    "height": 1080,
    "fps": 30,
    "mirrored": true
  },
  "audio": {
    "micDeviceId": "default",
    "systemAudioDeviceId": "default",
    "sampleRate": 48000,
    "codec": "aac",
    "bitrateKbps": 192
  },
  "telemetry": {
    "mouseMoveHz": 120,
    "cursorShape": true,
    "hotkeys": true,
    "rawKeystrokes": false,
    "activeWindow": true
  },
  "handoff": {
    "notifyPieAicut": true,
    "autoCreateDraft": true,
    "template": "template-course-tutorial"
  }
}
```

---

## 3. 停录自动交接（Handoff to Pie AICut）

遵循 Pie AICut「**零媒体拷贝、素材留在用户工作目录**」原则：

1. 录制期间，所有中间文件直接写在 `outputRoot/<bundleId>/` 下（`screen.mkv`、`camera.mkv`、`events.jsonl`）。
2. 用户按下停止后：
   - `pie-recorder` 先停录并 flush `events.jsonl`；
   - 以零重编码 stream-copy 将 `screen.mkv` 拆封为 `screen.mp4` + `mic.m4a` + `system.m4a`，将 `camera.mkv` 封装为 `camera.mp4`（耗时通常 `< 0.5s`）；
   - 原子写入最终 `bundle.json`（先写 `bundle.json.tmp` 再 rename）。
3. 若 `handoff.notifyPieAicut === true`，`pie-recorder` 读取 `~/.pie-aicut/bridge.json` 获取 Pie AICut 当前端口（默认 `http://127.0.0.1:17420`），发出通知或由 Pie AICut 监听 SSE `recording_ready` 事件直接打开该 `bundle.json` 目录，触发工程初始化与 AI Agent 一键粗剪。
