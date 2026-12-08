# 03 · 停录交接与 Pie AICut Agent 自动初剪闭环

`pie-recorder` 的真正差异化并不止于“能分轨录”，而在于**停录瞬间把结构化四轨素材交给 Pie AICut 与 AI Agent，10–20 秒自动产出一份可审片、可局部微调的粗剪工程**。

---

## 1. 停录后的数据交接链路

```text
用户点击【停止录制】
  │
  ├─ 1. pie-recorder 停录、flush events.jsonl
  ├─ 2. 零重编码拆封 -> screen.mp4 + camera.mp4 + mic.m4a + system.m4a
  ├─ 3. 原子写出 <workDir>/rec-xxxx/bundle.json
  └─ 4. SSE 推送 recording_ready（或通知 Pie AICut 127.0.0.1:17420）
            │
            ▼
Pie AICut 打开/新建 project.mappie.json（素材留在原目录，零拷贝）
            │
            ▼
AI Agent 读取 bundle.json + events.jsonl + 调用既有 MCP 工具完成初剪
```

---

## 2. AI Agent 如何消费 `bundle.json` + `events.jsonl`（全复用现有 Pie AICut 能力）

| 后期动作 | 输入来源 | 映射到的 Pie AICut 能力 / 补丁操作 |
|---|---|---|
| **1. 口播去 NG 与气口精剪** | `tracks.mic`（纯净人声 `mic.m4a`，无系统音干扰） | 调 `media_detect_silences` + `media_transcribe`，生成保留片段区间 `[inSec, outSec]`，**对 `screen`、`camera`、`mic`、`systemAudio` 与 `events.jsonl` 同步套用同一套切点** |
| **2. 4K 矢量丝滑光标重绘** | `events.jsonl`（`mouse_move` / `mouse_down` / `cursor_shape`）+ `display.cursorBakedIn=false` | 经 One-Euro Filter + 贝塞尔平滑生成矢量光标轨道；点击时自动叠扩散波纹并挂 `sfx` 点击音效（映射 `cursor-click` 或专用矢量光标层） |
| **3. 智能推镜聚焦（Auto-Zoom）** | `events.jsonl` 中的 `mouse_down` 聚类 + 光标停顿区 + `window_focus` | 自动在密集点击/关键操作窗口插入 `effect-focus-zoom`（聚焦坐标 `[x, y]`、放大倍率 1.4x–2.0x、平滑缓入缓出）；无操作时自动拉回全景 `1.0x` |
| **4. 快捷键帽自动弹出** | `events.jsonl` 中的 `hotkey`（已格式化 `displayCombo`） | 直接生成 `upsert_motion_card(template="keystroke-badge")`，屏幕空间固定显示，不随推镜变形 |
| **5. 摄像头画中画智能避让** | `tracks.camera` + `events.jsonl` 光标轨迹热区 | 以 `upsert_video_clip(mask="rounded"\|"circle", layout="pip-right")` 叠加独立摄像头；当光标进入右下角避让区（如 `x > 0.72 && y > 0.65`）时，自动平滑过渡摄像头到 `pip-left` 或临时缩小透明 |
| **6. 录中手动打点转章节/修剪提示** | `events.jsonl` 中的 `marker` 事件 | 自动转为场次切分点或 Pie AICut 审片台待处理备注（`ReviewNote`） |

---

## 3. 对 `mappie-studio`（主仓库）所需的最小对接改动

为了让主程序与本插件仓库平滑衔接，主仓库后续只需增加 3 个小模块（完全不引入 `libobs` 依赖）：

1. **插件管理器（Rust / Tauri 侧）**：
   - 读取 `registry/plugins.index.json` → 下载对应平台的 `pie-recorder` 压缩包 → SHA-256 校验 → 解压到 `~/.pie-aicut/plugins/pie-recorder/`；
   - 按 `protocol/recorder-ipc.v1.md` 拉起/保活/关闭 `pie-recorder` 子进程。
2. **极简录制悬浮条 UI**：
   - 选屏幕/摄像头/麦克风 + 勾选“剥离系统光标” + 开始/暂停/打标记/停止按钮 + 实时音量电平条（消费 SSE 流）。
3. **录制包导入器 + 矢量光标渲染层**：
   - 识别目录内的 `bundle.json`，自动按 `startOffsetSec` 对齐多轨并生成代理预览（`media_ensure_proxy`）；
   - 新增一个轻量 MCP 工具（如 `recording_import_bundle(bundlePath)`），把 `events.jsonl` 摘要为高语义交互事件列表（点击簇、快捷键、建议推镜区间）喂给 AI Agent。
