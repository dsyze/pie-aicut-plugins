# Pie AICut Plugins (`pie-ai-cut-plugins`)

> **Pie AICut 官方可选重型插件仓库（GPL-3.0-or-later）**  
> GitHub: [dsyze/pie-aicut-plugins](https://github.com/dsyze/pie-aicut-plugins)  
> 保持 Pie AICut 主桌面客户端轻量（Tauri + WebGPU），将依赖原生 C/C++、`libobs` 或大体积运行时的专业扩展拆分为**按需下载、本地 SHA-256 校验、独立进程解耦**的可选插件包。

---

## 仓库定位与设计原则

1. **绝不膨胀主包**：所有插件均不打包进 Pie AICut 标准安装包，用户在客户端「插件管理」按需拉取到 `~/.pie-aicut/plugins/<plugin-id>/`。
2. **Hub 托管审核 + 零服务器静态回退**：CI 发布时通过 `scripts/sync-release-to-hub.py` 计算真实 SHA-256 并将版本草稿推送至 DeskFamiliar Hub（`https://api.deskfamiliar.com`）审核与镜像加速；同时保留 `registry/plugins.index.json` + GitHub Releases 静态回退索引与离线压缩包导入，由主客户端 Rust 侧强制校验 SHA-256 后解压。
3. **契约先行、跨仓库解耦**：`protocol/` 定义稳定版本化的文件与本机 IPC 契约，保证 `pie-ai-cut-plugins` 与主仓库 `mappie-studio` 可以完全独立演进与发版。
4. **素材归属用户工作目录**：录制产出的 `screen.mp4`、`camera.mp4`、`mic.m4a`、`system.m4a`、`events.jsonl` 与 `bundle.json` 始终直接落盘到用户指定的项目目录，绝不拷贝囤积。

---

## 目录结构

```text
pie-ai-cut-plugins/
├── LICENSE                                  # GPL-3.0-or-later（与 Pie AICut 及 libobs 兼容）
├── README.md
├── registry/
│   └── plugins.index.json                   # 静态插件分发索引（零服务器）
├── protocol/                                # 跨仓库稳定契约（Schema + TS 类型 + IPC 规范）
│   ├── recording-bundle.v1.schema.json
│   ├── recording-event.v1.schema.json
│   ├── plugin-manifest.v1.schema.json
│   ├── recorder-ipc.v1.md
│   └── types.ts
├── docs/                                    # 权威索引、架构、libobs 双路构建与 AI 自动初剪指南
│   ├── Authority.md                         # 本仓库单一权威文档索引（必读入口）
│   ├── 01-recorder-architecture.md
│   ├── 02-libobs-dual-output-and-build.md
│   └── 03-agent-handoff-and-auto-edit.md
├── scripts/
│   └── sync-release-to-hub.py               # 计算制品 SHA-256、生成 resolved 清单并推送 Draft 至 Hub
└── plugins/
    └── pie-recorder/                        # 形态 B：基于 libobs 的 Headless 四轨同步录制引擎
        ├── plugin.json
        ├── CMakeLists.txt
        ├── CMakePresets.json
        ├── cmake/FindLibObs.cmake
        ├── src/
        └── scripts/
```

---

## 首个核心插件：`pie-recorder`

基于 `libobs`（无 Qt 界面、精简插件子集）打造的课程与口播专用采集伴侣：
- **双路独立视频输出**：通过 `libobs` 主视图 + `obs_view_add2` 同步采集 `screen.mp4`（可剥离系统原生光标 `capture_cursor = false`）与独立 `camera.mp4`，支持不同分辨率与帧率。
- **独立双音轨**：麦克风与系统音分轨输出 `mic.m4a` + `system.m4a`，方便 Pie AICut `media_detect_silences` / `media_transcribe` 精准去口误。
- **帧级对齐交互流**：共用 `libobs` 单调时钟流式写入 `events.jsonl`（120Hz 鼠标轨迹、点击、滚轮、光标形态、快捷键组合、活动窗口边界与 DPI）。
- **防崩损落盘**：录制期间写 MKV，停录后亚秒级零重编码拆封为 MP4/M4A，并自动交接给 Pie AICut（`127.0.0.1:17420`）。

详细设计与编译打包步骤请见：
- **[权威文档总索引（Authority.md）](docs/Authority.md)** — 文档层级、Schema 真源与三仓库拓扑
- [01 · Recorder 架构设计](docs/01-recorder-architecture.md)
- [02 · `libobs` 双路输出与 Win/macOS 极简编译打包方案](docs/02-libobs-dual-output-and-build.md)
- [03 · 停录交接与 Pie AICut Agent 自动初剪闭环](docs/03-agent-handoff-and-auto-edit.md)

---

## Windows 本地快速构建（`pie-recorder`）

前置工具：Visual Studio 2022/2026（含 MSVC + CMake + Ninja），以及 `ffmpeg` / `ffprobe` 在 `PATH` 中。

```powershell
# 1. 拉取并组装最小 libobs 33.0.3 SDK（仅含录屏/摄像头/音频/硬件编码白名单）
powershell -ExecutionPolicy Bypass -File plugins/pie-recorder/scripts/fetch-obs-sdk.ps1

# 2. 在 VS Developer 命令提示符（x64 Native Tools）下配置并编译
cmake --preset windows-x64
cmake --build --preset windows-x64-release

# 3. 打包可分发插件包并打印 SHA-256
powershell -ExecutionPolicy Bypass -File plugins/pie-recorder/scripts/package-plugin.ps1
```

如仅需验证 IPC 协议与事件钩子（无需下载 `libobs`），可使用 stub 预设：
```powershell
cmake --preset windows-x64-stub
cmake --build --preset windows-x64-stub-release
```

---

## CI/CD 自动化工作流（`.github/workflows/`）

| 工作流 | 触发方式 | 作用 |
|---|---|---|
| `ci-validate.yml` | `push` / `pull_request` | 校验全部 JSON Schema 与清单、运行 `sync-release-to-hub.py --self-test`，并在 Windows/macOS 上以 Stub 模式编过 C++/ObjC++ |
| `build-obs-sdk.yml` | 手动 `workflow_dispatch` | 从官方 OBS `33.0.3` Release 自动抽取 Win/macOS 最小 Headless SDK 并发布到 Release `obs-sdk-v<ver>` |
| `release-pie-recorder.yml` | Tag `pie-recorder-v*` 或手动触发 | 拉取 `obs-sdk`，全量编译打包 Win/macOS 插件制品、生成 `SHA256SUMS.txt` 与 resolved 清单，并自动推送 Draft 至 DeskFamiliar Hub |
