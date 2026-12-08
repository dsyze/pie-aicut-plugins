#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "clock_sync.hpp"
#include "event_writer.hpp"
#include "input_hook.hpp"

namespace pie_recorder {

struct DisplayInfo {
  std::string id;        // e.g. "DISPLAY1"
  std::string nativeId;  // Win32 DeviceID / macOS CGDirectDisplayID
  std::string name;
  int32_t x = 0;
  int32_t y = 0;
  int32_t width = 1920;
  int32_t height = 1080;
  double scaleFactor = 1.0;
  bool isPrimary = false;
};

struct DeviceInfo {
  std::string id;
  std::string name;
  bool isDefault = false;
};

struct DeviceCatalog {
  std::vector<DisplayInfo> displays;
  std::vector<DeviceInfo> cameras;
  std::vector<DeviceInfo> microphones;
  std::vector<DeviceInfo> systemAudioDevices;
};

struct ScreenConfig {
  std::string mode = "display";  // "display" | "window" | "region"
  std::string displayId;
  uint32_t fps = 60;
  bool captureCursor = false;    // Strip OS cursor by default so Pie AICut draws vector cursor
  std::string codec = "h264";
  std::string encoder = "auto";  // auto -> nvenc / videotoolbox / qsv / amf / x264
  int32_t crfOrCqp = 18;
};

struct CameraConfig {
  bool enabled = false;
  std::string deviceId;
  uint32_t width = 1920;
  uint32_t height = 1080;
  uint32_t fps = 30;
  bool mirrored = true;
};

struct AudioConfig {
  std::string micDeviceId = "default";
  std::string systemAudioDeviceId = "default";
  uint32_t sampleRate = 48000;
  std::string codec = "aac";
  uint32_t bitrateKbps = 192;
};

struct HandoffConfig {
  bool notifyPieAicut = true;
  bool autoCreateDraft = true;
  std::string templateId = "template-course-tutorial";
};

struct RecordingRequest {
  std::filesystem::path outputRoot;
  std::string bundleId;
  std::string title;
  ScreenConfig screen;
  CameraConfig camera;
  AudioConfig audio;
  TelemetryOptions telemetry;
  HandoffConfig handoff;
};

struct RecordingResult {
  bool ok = false;
  std::string error;
  std::string bundleId;
  std::filesystem::path bundleDir;
  std::filesystem::path bundleJsonPath;
  double durationSec = 0.0;
  bool hasCamera = false;
  bool hasMic = false;
  bool hasSystemAudio = false;
  uint64_t eventCount = 0;
};

struct StatusSnapshot {
  std::string state = "idle";  // "idle" | "recording" | "paused" | "finalizing"
  std::string bundleId;
  std::filesystem::path bundleDir;
  double elapsedSec = 0.0;
  float micPeakDb = -60.0f;
  float sysPeakDb = -60.0f;
  uint32_t droppedFrames = 0;
  uint64_t diskFreeBytes = 0;
  uint64_t eventCount = 0;
};

/**
 * Headless libobs recording engine supporting:
 *   1. Main obs_view_t -> screen.mkv (video + Track 0 mic + Track 1 system audio)
 *   2. Secondary obs_view_t via obs_view_add2() -> camera.mkv (independent resolution/fps)
 *   3. Post-stop zero-reencode stream-copy remux -> screen.mp4 + camera.mp4 + mic.m4a + system.m4a
 */
class ObsEngine {
 public:
  ObsEngine() = default;
  ~ObsEngine();

  bool initialize(const std::filesystem::path& runtimeRoot);
  void shutdown();

  std::string obsVersionString() const;
  std::vector<std::string> availableVideoEncoders() const;
  DeviceCatalog enumerateDevices() const;

  bool startRecording(const RecordingRequest& req, std::string& errOut);
  bool pauseRecording(double& pausedAtSecOut);
  bool resumeRecording(double& resumedAtSecOut);
  bool addMarker(const std::string& label, double& tSecOut);
  RecordingResult stopRecording();

  StatusSnapshot getStatusSnapshot() const;

  bool isInitialized() const { return initialized_; }
  bool isRecording() const { return recording_.load(); }

 private:
  bool remuxAndSplitTracks(const std::filesystem::path& bundleDir,
                           bool hasCamera,
                           bool hasMic,
                           bool hasSys,
                           int micStreamIdx,
                           int sysStreamIdx,
                           std::string& errOut);
  bool writeBundleJson(const RecordingRequest& req,
                       const DisplayInfo& display,
                       double durationSec,
                       bool hasCamera,
                       bool hasMic,
                       bool hasSys,
                       double cameraOffsetSec,
                       uint64_t eventCount,
                       std::string& errOut) const;
  std::string selectVideoEncoder(const std::string& preference) const;
  void cleanupActiveObsObjects();

  bool initialized_ = false;
  std::atomic<bool> recording_{false};
  std::atomic<bool> finalizing_{false};
  mutable std::mutex opMu_;

  ClockSync clock_;
  EventWriter eventWriter_;
  std::unique_ptr<InputHook> inputHook_;

  RecordingRequest activeReq_;
  DisplayInfo activeDisplay_;
  std::filesystem::path activeBundleDir_;
  std::string activeCreatedAtIso_;
  std::string activeScreenEncoderId_;
  std::string activeCamEncoderId_;
  uint32_t activeScreenW_ = 1920;
  uint32_t activeScreenH_ = 1080;
  uint32_t activeCamW_ = 1920;
  uint32_t activeCamH_ = 1080;
  bool activeHasCamera_ = false;
  bool activeHasMic_ = false;
  bool activeHasSys_ = false;
  int micAudioIdx_ = -1;
  int sysAudioIdx_ = -1;

  std::atomic<uint64_t> screenStartNs_{0};
  std::atomic<uint64_t> camStartNs_{0};
  std::atomic<float> micPeakDb_{-60.0f};
  std::atomic<float> sysPeakDb_{-60.0f};

  struct Impl;
  Impl* impl_ = nullptr;
};

}  // namespace pie_recorder
