/**
 * Shared TypeScript contracts for Pie AICut <-> Optional Plugins (v1)
 * Keep in sync with:
 *   - recording-bundle.v1.schema.json
 *   - recording-event.v1.schema.json
 *   - plugin-manifest.v1.schema.json
 */

export type PlatformId = "windows" | "macos" | "linux";
export type ArchId = "x64" | "arm64";
export type PlatformTarget = "windows-x64" | "macos-arm64" | "macos-x64" | "linux-x64";

export interface RectPx {
  x: number;
  y: number;
  width: number;
  height: number;
}

export interface VideoTrackMeta {
  file: string;
  rawFile?: string;
  width: number;
  height: number;
  fps: number;
  codec: string;
  encoderId?: string;
  pixelFormat?: string;
  colorSpace?: string;
  /** Offset relative to bundle.clock.originMonotonicNs (seconds). */
  startOffsetSec: number;
  durationSec?: number;
  hasEmbeddedAudio?: boolean;
  mirrored?: boolean;
}

export interface AudioTrackMeta {
  file: string;
  deviceName?: string;
  sampleRate: number;
  channels: number;
  codec: string;
  bitrateKbps?: number;
  /** Offset relative to bundle.clock.originMonotonicNs (seconds). */
  startOffsetSec: number;
  durationSec?: number;
}

export interface RecordingBundleV1 {
  schemaVersion: 1;
  bundleId: string;
  title?: string;
  createdAt: string;
  durationSec?: number;
  status?: "recording" | "finalizing" | "ready" | "recovered" | "failed";
  recorder: {
    pluginId: "pie-recorder";
    version: string;
    obsVersion: string;
    platform: PlatformId;
    arch: ArchId;
  };
  clock: {
    originMonotonicNs: number;
    timebase: "obs_monotonic_ns";
    pauseIntervals?: Array<{ startSec: number; endSec: number }>;
  };
  display: {
    captureMode: "display" | "window" | "region";
    displayId?: string;
    windowTitle?: string;
    appName?: string;
    boundsPx: RectPx;
    scaleFactor: number;
    cursorBakedIn: boolean;
  };
  tracks: {
    screen: VideoTrackMeta;
    camera?: VideoTrackMeta | null;
    mic?: AudioTrackMeta | null;
    systemAudio?: AudioTrackMeta | null;
  };
  events: {
    file: string;
    format: "jsonl";
    schemaVersion: 1;
    sampleRateHz?: number;
    eventCount?: number;
    captures?: {
      mouseMove?: boolean;
      mouseClick?: boolean;
      mouseWheel?: boolean;
      cursorShape?: boolean;
      hotkeys?: boolean;
      rawKeystrokes?: boolean;
      activeWindow?: boolean;
    };
  };
  suggestedPreset?: {
    template?: string;
    aspect?: "16:9" | "9:16";
    defaultCameraLayout?: "pip-right" | "pip-left" | "split-right" | "split-left" | "none";
  };
}

export type CursorShape =
  | "arrow"
  | "pointer"
  | "ibeam"
  | "crosshair"
  | "wait"
  | "progress"
  | "grab"
  | "grabbing"
  | "resize_ew"
  | "resize_ns"
  | "resize_nesw"
  | "resize_nwse"
  | "not_allowed"
  | "hidden"
  | "custom";

export type MouseButton = "left" | "right" | "middle" | "x1" | "x2";
export type KeyModifier = "Ctrl" | "Cmd" | "Alt" | "Option" | "Shift" | "Win";

interface BaseRecordingEvent {
  tSec: number;
  tNs: number;
}

export interface MouseMoveEvent extends BaseRecordingEvent {
  type: "mouse_move";
  x: number;
  y: number;
  inBounds?: boolean;
}

export interface MouseClickEvent extends BaseRecordingEvent {
  type: "mouse_down" | "mouse_up";
  x: number;
  y: number;
  inBounds?: boolean;
  button: MouseButton;
  clickCount?: number;
}

export interface MouseWheelEvent extends BaseRecordingEvent {
  type: "mouse_wheel";
  x?: number;
  y?: number;
  deltaX?: number;
  deltaY?: number;
}

export interface CursorShapeEvent extends BaseRecordingEvent {
  type: "cursor_shape";
  shape: CursorShape;
}

export interface HotkeyEvent extends BaseRecordingEvent {
  type: "hotkey";
  modifiers?: KeyModifier[];
  key: string;
  displayCombo: string;
}

export interface WindowFocusEvent extends BaseRecordingEvent {
  type: "window_focus";
  window: {
    appName?: string;
    title?: string;
    rect?: [number, number, number, number];
  };
}

export interface MarkerEvent extends BaseRecordingEvent {
  type: "marker";
  label?: string;
}

export type RecordingEventV1 =
  | MouseMoveEvent
  | MouseClickEvent
  | MouseWheelEvent
  | CursorShapeEvent
  | HotkeyEvent
  | WindowFocusEvent
  | MarkerEvent;

export interface PluginPlatformArtifact {
  entrypoint: string;
  archiveFormat?: "zip" | "tar.gz";
  archiveUrl: string;
  mirrorUrl?: string;
  fallbackUrls?: string[];
  sha256: string;
  signature?: string;
  sizeBytes: number;
  minOsVersion?: string;
  requiredPermissions?: Array<
    "screen_recording" | "camera" | "microphone" | "accessibility" | "input_monitoring"
  >;
}

export interface PluginManifestV1 {
  schemaVersion: 1;
  id: string;
  name: string;
  description?: string;
  version: string;
  kind: "recorder" | "asr" | "vision" | "codec" | "integration";
  trustLevel?: "official" | "verified" | "community";
  author?: string;
  homepage?: string;
  iconUrl?: string;
  license: string;
  minPieAicutVersion: string;
  maxPieAicutVersion?: string;
  changelogZh?: string;
  changelogEn?: string;
  capabilities: string[];
  protocol: {
    transport: "http-jsonrpc+sse" | "stdio-jsonrpc";
    apiVersion: string;
    defaultPort?: number;
  };
  platforms: Partial<Record<PlatformTarget, PluginPlatformArtifact>>;
}
