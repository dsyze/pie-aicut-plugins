# 02 · `libobs` 双路独立输出与跨平台极简编译打包方案

本文档聚焦形态 B 最核心的两个工程难点：
1. **如何用 `libobs` 干净、零像素浪费地同时输出 `screen` 与 `camera` 两路独立视频流（含亚帧级同步）**；
2. **如何在 Windows / macOS 上只打包最小 Headless `libobs` 子集，避开 Qt / Chromium 巨石依赖并顺利通过签名公证**。

---

## 1. `libobs` 双路独立视频输出管线（`obs_view_add2` 方案）

很多人对 OBS 的误解是“只能有一个主画布，要分轨就得开 `3840×1080` 超宽画布再裁”。实际上从 OBS 28+（目前 OBS 30/31 已非常稳定）起，`libobs` 原生提供了 **多视图独立视频输出 API（`obs_view_add2`）**。

### 1.1 核心管线拓扑

```text
                       ┌──> Main obs_view_t (主画布: 如 2560x1440 @ 60fps)
                       │      ├─ Source: monitor_capture / screen_capture (capture_cursor=false)
                       │      ├─ video_t = obs_get_video()
                       │      ├─ Video Encoder A (NVENC / VideoToolbox / x264)
                       │      ├─ Audio Encoder 0 (obs_get_audio(), mixer_idx=0 -> Mic)
                       │      ├─ Audio Encoder 1 (obs_get_audio(), mixer_idx=1 -> System)
                       │      └─ Output A (ffmpeg_muxer) ──> screen.mkv
obs_graphics_thread ───┤
(单 D3D11/Metal 上下文  │
 统一单调时钟驱动)      └──> Secondary obs_view_t (独立摄像头视图: 如 1920x1080 @ 30fps)
                              ├─ Source: dshow_input / macos-avcapture
                              ├─ cam_video = obs_view_add2(cam_view, &cam_ovi)
                              ├─ Video Encoder B (独立绑定 obs_encoder_set_video(encB, cam_video))
                              └─ Output B (ffmpeg_muxer) ──> camera.mkv
```

### 1.2 为什么 `obs_view_add2` 是最优解？

| 对比维度 | 超宽画布拼接法 (`3840×1080`) | 双进程各开采集 | **`obs_view_add2` 单进程双视图（推荐）** |
|---|---|---|---|
| 分辨率/帧率独立性 | 差（必须同帧率、同高度） | 高 | **高**（屏录 4K60 + 摄像头 1080p30 各自最优） |
| 编码像素开销 | 高（浪费大量黑边/重复刷新） | 较高（双 GPU 上下文） | **最低**（共享单 GPU 上下文，零冗余像素） |
| 音画与双视频同步 | 天然同步 | 容易漂移 | **天然同源单调时钟**，且可精确记录起录偏移 |
| 后期裁剪成本 | 需要额外重编码裁剪 | 无 | **无**（直接得到独立 `screen.mp4` + `camera.mp4`） |

### 1.3 关键代码接线顺序（C/C++）

```cpp
// 1. 屏幕源（强制隐藏系统光标）
obs_data_t *screen_cfg = obs_data_create();
obs_data_set_bool(screen_cfg, "capture_cursor", req.screen.captureCursor); // 默认 false
#if defined(_WIN32)
// Windows 10 2004+ 优先 WGC (method=2)，支持更稳的光标隐藏与高刷屏
obs_data_set_int(screen_cfg, "method", 2);
obs_source_t *screen_src = obs_source_create("monitor_capture", "screen", screen_cfg, nullptr);
#elif defined(__APPLE__)
// macOS 13+ ScreenCaptureKit 源
obs_data_set_bool(screen_cfg, "show_cursor", req.screen.captureCursor);
obs_source_t *screen_src = obs_source_create("screen_capture", "screen", screen_cfg, nullptr);
#endif
obs_set_output_source(0, screen_src);

// 2. 独立音轨路由（Bitmask 分轨）
obs_source_set_audio_mixers(mic_src, 1 << 0); // 仅进 Track 0
obs_source_set_audio_mixers(sys_src, 1 << 1); // 仅进 Track 1
obs_set_output_source(1, mic_src);
obs_set_output_source(2, sys_src);

// 3. 独立摄像头视图（不挂到主场景，零干扰）
obs_view_t *cam_view = obs_view_create();
obs_view_set_source(cam_view, 0, cam_src);
video_t *cam_video = obs_view_add2(cam_view, &cam_ovi);

obs_encoder_t *cam_venc = obs_video_encoder_create(selected_encoder_id, "cam_venc", cam_enc_cfg, nullptr);
obs_encoder_set_video(cam_venc, cam_video);

obs_output_t *cam_out = obs_output_create("ffmpeg_muxer", "cam_out", cam_out_cfg, nullptr);
obs_output_set_video_encoder(cam_out, cam_venc);
```

### 1.4 亚帧级首帧对齐（解决双路编码器启停差 1–2 帧的问题）

即便在代码里连续调用 `obs_output_start(screen_out)` 和 `obs_output_start(cam_out)`，硬件编码器初始化耗时不同，可能导致 `camera.mkv` 的第 1 个 IDR 关键帧比 `screen.mkv` 晚 `16ms ~ 50ms`。

**极致解法（零肉眼口型偏差）**：
1. 在 `screen_out` 与 `cam_out` 挂上信号回调或首个编码包回调（通过 `obs_output_get_signal_handler` 监听 `"start"`，或在自定义/包装输出记录首帧 `packet.pts` 对应的 `os_gettime_ns()`）；
2. 以 `screen` 首帧单调时间戳作为 `bundle.clock.originMonotonicNs`（`screen.startOffsetSec = 0`）；
3. 计算 `camera.startOffsetSec = (camFirstFrameNs - originMonotonicNs) / 1e9`、`mic.startOffsetSec`、`systemAudio.startOffsetSec` 写入 `bundle.json`；
4. Pie AICut 导入工程时按 `startOffsetSec` 自动微调各轨入点，彻底消除长达数小时录制后的双机位口型微偏。

### 1.5 编码器自动探测与降级策略

注意双路硬件编码的并发会话上限（消费级 NVIDIA GeForce 驱动历史上曾限制并发 NVENC 会话数，现行驱动通常允许 5–8 路，但老驱动可能为 3 路）：
- **Windows 优先级**：`jim_nvenc`（NVIDIA） → `obs_qsv11`（Intel） → `h264_texture_amf`（AMD） → `obs_x264`（CPU ultrafast/veryfast 兜底）。
- **双路并发保护**：若 `screen` 占用 1 路硬件编码器后 `camera` 启动硬件编码失败，**自动平滑降级 `camera` 到 `obs_x264`（1080p30 veryfast CPU 占用极低）**，绝不导致录制报错中断。
- **macOS 优先级**：`com.apple.videotoolbox.videoencoder.ave.avc`（Apple Silicon 硬件编码，支持多路并发且功耗极低） → `obs_x264`。

---

## 2. 极简 `libobs` 运行时裁剪清单（砍掉 80% 体积）

完整版 OBS Studio 解压后约 350–450MB，其中大头是 Qt6（~80MB）、CEF 浏览器源 `obs-browser`（~200MB）、Lua/Python 脚本引擎、推流服务列表与大量特效插件。

`pie-recorder` **严格采用白名单打包**，目标压缩包体积控制在 **40–55MB**：

### 2.1 Windows x64 白名单
- **核心运行时**（放 `bin/`）：
  - `pie-recorder.exe`
  - `obs.dll`, `libobs-d3d11.dll`, `libobs-winrt.dll`（WGC 必需）, `w32-pthreads.dll`, `zlib.dll`
  - 辅助可执行文件：`obs-ffmpeg-mux.exe`（`ffmpeg_muxer` 必需）及 `obs-nvenc-test.exe` / `obs-qsv-test.exe` / `obs-amf-test.exe`（硬件编码探测）
  - FFmpeg 动态库（`avcodec-*.dll`, `avformat-*.dll`, `avutil-*.dll`, `swscale-*.dll`, `swresample-*.dll`）
  - `data/libobs/*.effect`（必需！`libobs` GPU 色彩空间转换 NV12/RGBA 着色器，缺了会黑屏）
- **插件白名单**（OBS 33.x 官方包位于 `core/<plugin>/`，脚本统一规整到 `obs-plugins/64bit/` 与 `data/obs-plugins/`）：
  - `win-capture.dll` + `data/obs-plugins/win-capture/`（WGC / DXGI 屏幕与窗口采集）
  - `win-dshow.dll`（摄像头采集）
  - `win-wasapi.dll`（麦克风与系统/单应用音频采集）
  - `obs-ffmpeg.dll` + **`obs-ffmpeg-mux.exe`**（`ffmpeg_muxer` 写 MKV 必须依赖该独立 muxer 进程）
  - `obs-nvenc.dll` / `obs-qsv11.dll`（按需随版本包含的硬件编码模块）
  - `obs-x264.dll`（软件兜底编码器）
  - `obs-filters.dll`（可选：RNNoise 降噪 / 增益滤镜）
- **明确剔除**：`Qt6*.dll`、`obs-browser.dll`、`libcef.dll`、`obs-vst.dll`、`obs-websocket.dll`、`frontend-tools.dll`、`obs-transitions.dll`、`rtmp-services.dll`、`obs-outputs.dll`（不推流）。

### 2.2 macOS arm64 白名单
- **Bundle 结构**（**必须打包成 `.app` Bundle**，否则 macOS TCC 权限如屏幕录制、摄像头、输入监控无法绑定到稳定 Bundle Identifier）：
  ```text
  PieRecorder.app/
  └── Contents/
      ├── Info.plist              # CFBundleIdentifier: dev.pie-aicut.recorder
      │                           # NSCameraUsageDescription / NSMicrophoneUsageDescription
      ├── MacOS/
      │   └── pie-recorder
      ├── Frameworks/
      │   ├── libobs.framework
      │   ├── libobs-metal.dylib
      │   └── libavcodec/libavformat/libavutil/libswscale/libswresample.dylib
      ├── PlugIns/
      │   ├── mac-capture.plugin       # ScreenCaptureKit (macOS 13+，原生支持隐藏光标+系统音)
      │   ├── mac-avcapture.plugin     # 摄像头与麦克风
      │   ├── mac-videotoolbox.plugin  # Apple Silicon 硬件编码
      │   ├── obs-ffmpeg.plugin        # ffmpeg_muxer
      │   └── obs-x264.plugin
      └── Resources/
          └── data/libobs/             # *.effect 着色器
  ```
- **macOS 版本基线**：建议直接定在 **macOS 13.0+（Ventura 及以上）**，全面使用 Apple 官方 **ScreenCaptureKit**（天然支持零虚拟声卡直采系统音频 + 无光标录屏），彻底避开已废弃的旧 `CGDisplayStream` 与第三方虚拟声卡（BlackHole）安装痛点。

---

## 3. 编译方案：如何获取 `libobs` SDK（目标基线 OBS `33.0.3`）

### 方案 A（推荐，秒级构建）：从 OBS 官方 Release 提取最小 Headless SDK
无需在每台机器上花数十分钟从头编译整套 OBS Studio 与 `obs-deps`，直接用脚本从官方 Release（默认 **`33.0.3`**）抽取最小运行时并生成链接库：
- **Windows x64**：
  1. 下载官方 `OBS-Studio-33.0.3-Windows-x64.zip` 与 `OBS-Studio-33.0.3-Sources.tar.gz`；
  2. 白名单提取 `obs.dll` / `libobs-d3d11.dll` / FFmpeg DLL / 采集编码插件与 `data/obs-plugins/obs-ffmpeg/obs-ffmpeg-mux.exe`，彻底剔除 `Qt6*`、`libcef*`、`obs-browser*`、`obs-websocket*`、`frontend-tools*`；
  3. 解压源码中的 `libobs/**/*.h` 并生成 `obsconfig.h`；
  4. 通过 MSVC `dumpbin /exports obs.dll` → `obs.def` → `lib /def:obs.def /machine:x64 /out:obs.lib` 自动生成导入库（全程约 10 秒，已封装进 `scripts/fetch-obs-sdk.ps1` 与 GitHub Actions `build-obs-sdk.yml`）。
- **macOS arm64**：
  1. 下载官方 `OBS-Studio-33.0.3-macOS-Apple.dmg` 与 `OBS-Studio-33.0.3-Sources.tar.gz`；
  2. `hdiutil attach` 挂载后按白名单提取 `libobs.framework`、`libobs-metal.dylib`、FFmpeg dylibs、`mac-capture` / `mac-avcapture` / `mac-videotoolbox` / `obs-ffmpeg` / `obs-x264` `.plugin` 与 `Resources/data/libobs`；
  3. 解压 `libobs/**/*.h` 并生成 `obsconfig.h`，打包为 `obs-sdk-macos-arm64.tar.gz`。

### 方案 B（备选，源码自定义裁剪编译）：CI 从源码编译最小 `libobs`
若需深度定制 `libobs` 源码（注意 OBS 31+ 已将旧版 `ENABLE_UI` 更名为 **`ENABLE_FRONTEND`**），可在 GitHub Actions 中禁用 Qt 前端与无关模块：
```cmake
-DENABLE_FRONTEND=OFF
-DENABLE_BROWSER=OFF
-DENABLE_SCRIPTING=OFF
-DENABLE_WEBSOCKET=OFF
-DENABLE_VST=OFF
-DENABLE_VLC=OFF
-DENABLE_RTMPS=OFF
-DENABLE_AJA=OFF
-DENABLE_DECKLINK=OFF
-DENABLE_NEW_MPEGTS_OUTPUT=OFF
```
无论采用方案 A 还是方案 B，日常插件开发均只需：
1. 运行 `plugins/pie-recorder/scripts/fetch-obs-sdk.ps1` 准备 SDK 到 `plugins/pie-recorder/deps/obs-sdk-windows-x64`；
2. `cmake --preset windows-x64 && cmake --build --preset windows-x64-release`，数秒完成增量编译。

> **OBS 33.x 插件加载机制变化提醒**：OBS 33 已将旧版 `obs_load_all_modules()` 置为空函数（no-op），且 `obs_load_plugins(..., OBS_MODULE_TYPE_LEGACY_PLUGIN)` 会跳过内置核心模块（如 `win-capture`、`obs-ffmpeg`、`obs-x264`）。因此 `obs_engine.cpp` 直接遍历白名单模块目录，逐个调用 `obs_open_module(&mod, binPath, modDataDir)` + `obs_init_module(mod)`，最后调用 `obs_post_load_modules()` 完成注册；同时 `obs_add_data_path()` 末尾必须带 `/`（`data/libobs/`），否则 `default.effect` 等着色器加载会失败。

---

## 4. 打包、签名与公证（CI/CD 发布检查表）

### Windows x64
1. 将 `pie-recorder.exe` + 白名单 DLL + `data/libobs` + `LICENSE` 打包为 `pie-recorder-windows-x64-<ver>.zip`；
2. 如有 Authenticode 代码签名证书，对 `pie-recorder.exe` 签名以减少 SmartScreen 拦截；
3. 计算 zip 的 `sha256` 与 `sizeBytes`，写入 `plugins/pie-recorder/plugin.json` 并发布到 GitHub Releases。

### macOS arm64（关键避坑）
1. 所有 `.dylib`、`.plugin`、`.framework` 和主可执行文件必须使用同一 Developer ID Application 证书，**由内向外逐层 `codesign --options runtime --timestamp`**；
2. 主二进制附带最小 `entitlements.plist`（启用 `com.apple.security.device.audio-input`、`com.apple.security.device.camera`，禁用不必要的 JIT 权限）；
3. 压缩提交 `xcrun notarytool submit --wait` 公证，并对 `PieRecorder.app` 执行 `xcrun stapler staple`，避免用户按需下载解压后触发 Gatekeeper 拦截。
4. Pie AICut 下载解压后，启动前执行一次 `xattr -dr com.apple.quarantine` 检查/提示并引导用户在系统设置授予 4 项权限（Screen Recording / Camera / Microphone / Input Monitoring）。
