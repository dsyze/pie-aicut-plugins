# Pie AICut Plugin Protocols (`protocol/`)

本目录存放 **`pie-ai-cut-plugins`** 与 **`Pie AICut`（主仓库 `mappie-studio`）** 之间的跨仓库版本化契约。任何破坏性变更必须升级版本号（如 `v1` → `v2`），确保主客户端与按需下载的插件可以独立发版。

## 文件清单

| 文件 | 用途 |
|---|---|
| `recording-bundle.v1.schema.json` | 录制包根目录 `bundle.json` 的 JSON Schema（轨道、时钟锚点、显示器边界与 DPI、光标剥离状态） |
| `recording-event.v1.schema.json` | 流式 `events.jsonl` 每行事件的 JSON Schema（鼠标移动/点击/滚轮、光标形态、快捷键、窗口切换、手动标记） |
| `plugin-manifest.v1.schema.json` | 可选二进制插件清单 `plugin.json` 的 JSON Schema（按平台分发、SHA-256 校验、所需系统权限） |
| `recorder-ipc.v1.md` | Pie AICut 主程序与 Headless `pie-recorder` 伴侣进程之间的本机 HTTP + SSE 通信与停录交接协议 |
| `types.ts` | 与上述 Schema 严格对齐的共享 TypeScript 类型定义 |

## 与 Pie AICut 主契约的对齐点

1. **坐标系一致**：所有屏幕空间坐标（`x`, `y` 及 `window.rect`）均归一化到 `[0..1]`，直接对应 Pie AICut 的 `callout-spotlight.target`、`cursor-click.points` 与 `videoClips[].rect`。
2. **时间基准一致**：事件同时记录 `tNs`（纳秒整数）与 `tSec`（秒浮点数），均以 `bundle.clock.originMonotonicNs`（即屏幕首帧 PTS）为 0 点，直接对应 Pie AICut 的 `TimeAnchor`（`{ sec }`）与 `trimInSec`。
3. **零拷贝归属**：录制包始终落盘于用户指定的项目工作目录，绝不写入 `~/.pie-aicut/plugins/`。
