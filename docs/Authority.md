# Pie AICut Plugins — 权威文档索引 (`Authority.md`)

> 本文件是 **`pie-ai-cut-plugins`** 仓库的**单一权威导航入口（Single Source of Truth Index）**。  
> 人类开发者与 AI Agent 在扩展插件清单、修改采集器 IPC/录制包格式、或调整 CI 发版同步前，均应从本文定位权威规范与 Schema 真源。

---

## 1. 仓库边界（职责与非职责）

| 维度 | 说明 |
|---|---|
| **本仓库拥有（Owns）** | 跨仓库版本化插件与录制协议（`protocol/`）、官方重型原生插件源码与构建（当前首个为 `plugins/pie-recorder`）、静态回退索引 `registry/plugins.index.json`、CI 校验与 `scripts/sync-release-to-hub.py` Hub Draft 同步脚本 |
| **本仓库绝不拥有（Does NOT Own）** | Pie AICut 主桌面端 UI/下载管理/渲染引擎（见 `mappie-studio`）、插件市场目录服务与审核发布后台（见 `deskfamiliar-platform`） |
| **开源协议与解耦原则** | `GPL-3.0-or-later`；所有插件均为可选按需下载包，绝不打入 Pie AICut 主安装包；录制产出物直写用户项目工作目录 |

---

## 2. 本仓库权威文档层级

遇到文档描述与实现有出入时，以**“JSON Schema / TS 类型真源” > “协议规范” > “架构指南”**为裁决顺序：

| 主题 | 权威文档 | 机器/代码真源 | 适用读者 |
|---|---|---|---|
| **仓库定位与本地构建指南** | [README.md](../README.md) | `.github/workflows/*.yml`、`plugins/pie-recorder/CMakePresets.json` | 插件开发者、CI 维护者 |
| **跨仓库协议总览** | [protocol/README.md](../protocol/README.md) | `protocol/*.schema.json`、`protocol/types.ts` | 主端与插件双端开发者 |
| **插件清单 Schema（分发/校验/权限）** | [plugin-manifest.v1.schema.json](../protocol/plugin-manifest.v1.schema.json) | `plugins/pie-recorder/plugin.json`、`registry/plugins.index.json` | Hub、主端、插件打包脚本 |
| **录制包与事件流 Schema** | [recording-bundle.v1.schema.json](../protocol/recording-bundle.v1.schema.json) / [recording-event.v1.schema.json](../protocol/recording-event.v1.schema.json) | `protocol/types.ts` | 录制伴侣、Pie AICut 导入器、AI Agent |
| **主端 ↔ Recorder 本机 IPC 协议** | [recorder-ipc.v1.md](../protocol/recorder-ipc.v1.md) | `plugins/pie-recorder/src/ipc_server.cpp`、`src/main.cpp` | 伴侣进程与 Rust 运行时开发者 |
| **Recorder 架构设计** | [01-recorder-architecture.md](01-recorder-architecture.md) | `plugins/pie-recorder/src/**` | C++/ObjC++ 开发者 |
| **libobs 双路输出与最小 SDK 构建** | [02-libobs-dual-output-and-build.md](02-libobs-dual-output-and-build.md) | `plugins/pie-recorder/scripts/fetch-obs-sdk.ps1`、`CMakeLists.txt` | 构建与发版工程师 |
| **停录交接与 AI 自动初剪闭环** | [03-agent-handoff-and-auto-edit.md](03-agent-handoff-and-auto-edit.md) | `protocol/recorder-ipc.v1.md` | Agent 集成与剪辑管线开发者 |

---

## 3. 跨仓库三端拓扑（DeskFamiliar / Pie AICut 生态）

| 仓库 | GitHub | 权威索引 | 与本仓库的契约交互 |
|---|---|---|---|
| **`pie-ai-cut-plugins`**（本仓库） | [dsyze/pie-aicut-plugins](https://github.com/dsyze/pie-aicut-plugins) | `docs/Authority.md`（本文件） | 维护 `protocol/` 契约与插件制品，CI 产出 SHA-256 校验后的压缩包并推送 Draft 至 Hub |
| **`deskfamiliar-platform`** | [DeskFamiliar/deskfamiliar-platform](https://github.com/DeskFamiliar/deskfamiliar-platform) | `docs/Authority.md` | 接收 `scripts/sync-release-to-hub.py` 推送的 Release Draft（`POST /v1/ci/apps/{appId}/plugins/{pluginId}/releases`），经管理员补充镜像与审核后公开发布 |
| **`mappie-studio`**（Pie AICut 主端） | [dsyze/pie-aicut](https://github.com/dsyze/pie-aicut) | `docs/Authority.md` | 实现 `plugin-manifest.v1` 安装校验、`recorder-ipc.v1` 伴侣进程管控与 `recording-bundle.v1` 自动草稿构建 |

---

## 4. 文档与契约同步纪律

| 变更类型 | 必须同步更新的文件 |
|---|---|
| 变更插件清单字段（非破坏性扩展） | `protocol/plugin-manifest.v1.schema.json` + `protocol/types.ts` + `scripts/sync-release-to-hub.py` |
| 变更录制包 `bundle.json` / `events.jsonl` 字段 | 对应 `protocol/*.v1.schema.json` + `protocol/types.ts` + 同步通知 `mappie-studio` 更新 `recording-bundle.ts`（破坏性变更必须升 `v2`） |
| 变更本机 HTTP/SSE IPC 端点或鉴权规则 | [recorder-ipc.v1.md](../protocol/recorder-ipc.v1.md) + 同步 `mappie-studio` 的 `plugins.rs` |
| 变更 CI 打包或 Hub Draft 同步逻辑 | `.github/workflows/*.yml` + [README.md](../README.md) + 本文 `docs/Authority.md` |

---

## 5. 发布前验证命令

```powershell
# 1. 运行 Hub Draft 同步脚本内置自测（SHA-256 计算与载荷组装）
cd E:\pie-ai-cut-plugins
python scripts/sync-release-to-hub.py --self-test

# 2. 校验仓库内全部 JSON 清单与 Schema 语法
python -c "import glob, json; [json.load(open(p, encoding='utf-8')) for p in glob.glob('registry/*.json') + glob.glob('protocol/*.json') + glob.glob('plugins/*/*.json')]; print('All JSON files valid.')"
```
