#include "obs_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <shellscalingapi.h>
#endif

#if PIE_HAVE_LIBOBS
#include <obs.h>
#include <util/platform.h>
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <climits>
#endif
#endif

namespace pie_recorder {

namespace {

std::string currentIso8601Utc() {
  const auto now = std::chrono::system_clock::now();
  const std::time_t tt = std::chrono::system_clock::to_time_t(now);
  std::tm utcTm{};
#ifdef _WIN32
  gmtime_s(&utcTm, &tt);
#else
  gmtime_r(&tt, &utcTm);
#endif
  char buf[32]{};
  std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utcTm);
  return std::string(buf);
}

std::string defaultBundleIdNow() {
  const auto now = std::chrono::system_clock::now();
  const std::time_t tt = std::chrono::system_clock::to_time_t(now);
  std::tm localTm{};
#ifdef _WIN32
  localtime_s(&localTm, &tt);
#else
  localtime_r(&tt, &localTm);
#endif
  char buf[32]{};
  std::strftime(buf, sizeof(buf), "rec-%Y%m%d-%H%M%S", &localTm);
  return std::string(buf);
}

#ifdef _WIN32
std::string wideToUtf8(const wchar_t* wstr, int len = -1) {
  if (!wstr || len == 0) return {};
  const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, len, nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return {};
  std::string out(static_cast<size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wstr, len, out.data(), needed, nullptr, nullptr);
  if (len < 0 && !out.empty() && out.back() == '\0') out.pop_back();
  return out;
}

BOOL CALLBACK monitorEnumProc(HMONITOR hMon, HDC, LPRECT, LPARAM dwData) {
  auto* list = reinterpret_cast<std::vector<DisplayInfo>*>(dwData);
  MONITORINFOEXW mi{};
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(hMon, &mi)) return TRUE;

  DisplayInfo info;
  const size_t idx = list->size() + 1;
  info.id = "DISPLAY" + std::to_string(idx);
  info.x = mi.rcMonitor.left;
  info.y = mi.rcMonitor.top;
  info.width = mi.rcMonitor.right - mi.rcMonitor.left;
  info.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
  info.isPrimary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;

  UINT dpiX = 96, dpiY = 96;
  if (SUCCEEDED(GetDpiForMonitor(hMon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY))) {
    info.scaleFactor = static_cast<double>(dpiX) / 96.0;
  }

  DISPLAY_DEVICEW dd{};
  dd.cb = sizeof(dd);
  if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, EDD_GET_DEVICE_INTERFACE_NAME)) {
    info.nativeId = wideToUtf8(dd.DeviceID);
    std::string friendly = wideToUtf8(dd.DeviceString);
    info.name = friendly.empty() ? info.id : (info.id + " (" + friendly + ")");
  } else {
    info.nativeId = wideToUtf8(mi.szDevice);
    info.name = info.id;
  }

  list->push_back(std::move(info));
  return TRUE;
}

std::vector<DisplayInfo> enumerateWinDisplays() {
  std::vector<DisplayInfo> displays;
  EnumDisplayMonitors(nullptr, nullptr, monitorEnumProc, reinterpret_cast<LPARAM>(&displays));
  if (displays.empty()) {
    DisplayInfo fallback;
    fallback.id = "DISPLAY1";
    fallback.name = "Primary Display";
    fallback.width = std::max(1, GetSystemMetrics(SM_CXSCREEN));
    fallback.height = std::max(1, GetSystemMetrics(SM_CYSCREEN));
    fallback.isPrimary = true;
    displays.push_back(fallback);
  }
  return displays;
}

int runProcessQuiet(const std::wstring& cmdLine, std::string& outputOut) {
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE hRead = nullptr, hWrite = nullptr;
  if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return -1;
  SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  si.hStdOutput = hWrite;
  si.hStdError = hWrite;

  PROCESS_INFORMATION pi{};
  std::wstring mutableCmd = cmdLine;
  BOOL ok = CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(hWrite);

  if (!ok) {
    CloseHandle(hRead);
    return -1;
  }

  char buf[4096];
  DWORD readBytes = 0;
  outputOut.clear();
  while (ReadFile(hRead, buf, sizeof(buf), &readBytes, nullptr) && readBytes > 0) {
    outputOut.append(buf, readBytes);
  }
  CloseHandle(hRead);

  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD exitCode = 1;
  GetExitCodeProcess(pi.hProcess, &exitCode);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return static_cast<int>(exitCode);
}

std::wstring utf8ToWide(const std::string& str) {
  if (str.empty()) return {};
  const int needed = MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
  if (needed <= 0) return {};
  std::wstring out(static_cast<size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), out.data(), needed);
  return out;
}
#endif

#if PIE_HAVE_LIBOBS
#ifdef __APPLE__
std::string resolveMacPluginBinaryPath(const std::filesystem::path& bundlePath) {
  std::error_code ec;
  const std::string bundleStr = bundlePath.generic_string();
  CFURLRef bundleUrl = CFURLCreateFromFileSystemRepresentation(
      kCFAllocatorDefault,
      reinterpret_cast<const UInt8*>(bundleStr.data()),
      static_cast<CFIndex>(bundleStr.size()),
      true);
  if (bundleUrl) {
    CFBundleRef bundle = CFBundleCreate(kCFAllocatorDefault, bundleUrl);
    if (bundle) {
      CFURLRef execUrl = CFBundleCopyExecutableURL(bundle);
      if (execUrl) {
        char execBuf[PATH_MAX]{};
        const Boolean ok = CFURLGetFileSystemRepresentation(
            execUrl, true, reinterpret_cast<UInt8*>(execBuf), sizeof(execBuf));
        CFRelease(execUrl);
        if (ok && execBuf[0] != '\0' && std::filesystem::is_regular_file(execBuf, ec)) {
          CFRelease(bundle);
          CFRelease(bundleUrl);
          return std::string(execBuf);
        }
      }
      CFRelease(bundle);
    }
    CFRelease(bundleUrl);
  }

  const std::filesystem::path macOsDir = bundlePath / "Contents" / "MacOS";
  const std::filesystem::path byStem = macOsDir / bundlePath.stem();
  if (std::filesystem::is_regular_file(byStem, ec)) {
    return byStem.generic_string();
  }
  if (std::filesystem::is_directory(macOsDir, ec)) {
    for (const auto& f : std::filesystem::directory_iterator(macOsDir, ec)) {
      if (f.is_regular_file(ec)) {
        return f.path().generic_string();
      }
    }
  }
  return bundleStr;
}
#endif

std::vector<DeviceInfo> readObsPropertyList(const char* sourceId, const char* propName) {
  std::vector<DeviceInfo> devices;
  obs_properties_t* props = obs_get_source_properties(sourceId);
  if (!props) return devices;

  obs_property_t* prop = obs_properties_get(props, propName);
  if (prop && obs_property_get_type(prop) == OBS_PROPERTY_LIST) {
    const size_t count = obs_property_list_item_count(prop);
    for (size_t i = 0; i < count; ++i) {
      if (obs_property_list_item_disabled(prop, i)) continue;
      const char* name = obs_property_list_item_name(prop, i);
      const char* val = obs_property_list_item_string(prop, i);
      if (val && val[0] != '\0') {
        DeviceInfo d;
        d.id = val;
        d.name = name ? name : val;
        d.isDefault = (std::string(val) == "default");
        devices.push_back(std::move(d));
      }
    }
  }
  obs_properties_destroy(props);
  return devices;
}

void onScreenOutputStartSignal(void* data, calldata_t*) {
  auto* ts = static_cast<std::atomic<uint64_t>*>(data);
  ts->store(os_gettime_ns());
}

void onCamOutputStartSignal(void* data, calldata_t*) {
  auto* ts = static_cast<std::atomic<uint64_t>*>(data);
  ts->store(os_gettime_ns());
}

void onVolmeterCallback(void* data,
                        const float magnitude[MAX_AUDIO_CHANNELS],
                        const float peak[MAX_AUDIO_CHANNELS],
                        const float inputPeak[MAX_AUDIO_CHANNELS]) {
  (void)magnitude;
  (void)inputPeak;
  auto* atomicPeak = static_cast<std::atomic<float>*>(data);
  const float p = std::max(peak[0], peak[1]);
  atomicPeak->store(std::clamp(p, -60.0f, 0.0f), std::memory_order_relaxed);
}
#endif

}  // namespace

struct ObsEngine::Impl {
#if PIE_HAVE_LIBOBS
  obs_source_t* screenSrc = nullptr;
  obs_source_t* micSrc = nullptr;
  obs_source_t* sysSrc = nullptr;
  obs_encoder_t* screenVenc = nullptr;
  obs_encoder_t* micAenc = nullptr;
  obs_encoder_t* sysAenc = nullptr;
  obs_encoder_t* silentAenc = nullptr;
  obs_output_t* screenOut = nullptr;
  obs_volmeter_t* micMeter = nullptr;
  obs_volmeter_t* sysMeter = nullptr;

  obs_source_t* camSrc = nullptr;
  obs_scene_t* camScene = nullptr;
  obs_view_t* camView = nullptr;
  obs_encoder_t* camVenc = nullptr;
  obs_encoder_t* camAenc = nullptr;
  obs_output_t* camOut = nullptr;
#endif
};

ObsEngine::~ObsEngine() { shutdown(); }

bool ObsEngine::initialize(const std::filesystem::path& runtimeRoot) {
  if (initialized_) return true;
  impl_ = new Impl();

#if PIE_HAVE_LIBOBS
  if (!obs_startup("en-US", nullptr, nullptr)) {
    std::cerr << "[obs_engine] obs_startup failed\n";
    delete impl_;
    impl_ = nullptr;
    return false;
  }

  std::filesystem::path resolvedRoot = runtimeRoot;
#ifdef __APPLE__
  auto hasMacBundleContent = [](const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::exists(p / "PlugIns", ec) ||
           std::filesystem::exists(p / "Resources" / "data" / "libobs", ec) ||
           std::filesystem::exists(p / "data" / "libobs", ec);
  };
  if (!hasMacBundleContent(resolvedRoot)) {
    if (hasMacBundleContent(resolvedRoot / "PieRecorder.app" / "Contents")) {
      resolvedRoot = resolvedRoot / "PieRecorder.app" / "Contents";
    } else if (hasMacBundleContent(resolvedRoot / "Contents")) {
      resolvedRoot = resolvedRoot / "Contents";
    } else if (hasMacBundleContent(resolvedRoot.parent_path())) {
      resolvedRoot = resolvedRoot.parent_path();
    }
  }
  const std::filesystem::path dataRoot =
      std::filesystem::exists(resolvedRoot / "Resources" / "data" / "libobs")
          ? (resolvedRoot / "Resources" / "data")
          : (resolvedRoot / "data");
#else
  if (!std::filesystem::exists(resolvedRoot / "data" / "libobs") &&
      std::filesystem::exists(resolvedRoot.parent_path() / "data" / "libobs")) {
    resolvedRoot = resolvedRoot.parent_path();
  }
  const std::filesystem::path dataRoot = resolvedRoot / "data";
#endif

  // obs_add_data_path concatenates path + filename directly, so trailing '/' is required.
  const auto dataDir = (dataRoot / "libobs").generic_string() + "/";
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
  obs_add_data_path(dataDir.c_str());
#ifdef _MSC_VER
#pragma warning(pop)
#endif

  obs_audio_info2 aoi{};
  aoi.samples_per_sec = 48000;
  aoi.speakers = SPEAKERS_STEREO;
  if (!obs_reset_audio2(&aoi)) {
    std::cerr << "[obs_engine] obs_reset_audio2 failed\n";
    obs_shutdown();
    delete impl_;
    impl_ = nullptr;
    return false;
  }

  obs_video_info ovi{};
  ovi.fps_num = 60;
  ovi.fps_den = 1;
#if defined(_WIN32)
  ovi.graphics_module = "libobs-d3d11";
#elif defined(__APPLE__)
  ovi.graphics_module = "libobs-metal";
#else
  ovi.graphics_module = "libobs-opengl";
#endif
  ovi.base_width = 1920;
  ovi.base_height = 1080;
  ovi.output_width = 1920;
  ovi.output_height = 1080;
  ovi.output_format = VIDEO_FORMAT_NV12;
  ovi.colorspace = VIDEO_CS_709;
  ovi.range = VIDEO_RANGE_PARTIAL;
  ovi.adapter = 0;
  ovi.gpu_conversion = true;
  ovi.scale_type = OBS_SCALE_BICUBIC;

  const int vidRet = obs_reset_video(&ovi);
  if (vidRet != OBS_VIDEO_SUCCESS) {
    std::cerr << "[obs_engine] obs_reset_video failed with code " << vidRet << "\n";
    obs_shutdown();
    delete impl_;
    impl_ = nullptr;
    return false;
  }

  // OBS 33.x turned obs_load_all_modules() into a no-op stub and skips core plugins under
  // OBS_MODULE_TYPE_LEGACY_PLUGIN. Open & init each staged plugin explicitly via obs_open_module.
#ifdef __APPLE__
  const auto pluginsDir = resolvedRoot / "PlugIns";
#else
  const auto pluginsDir = resolvedRoot / "obs-plugins" / "64bit";
#endif
  std::error_code dirEc;
  if (std::filesystem::exists(pluginsDir, dirEc)) {
    for (const auto& entry : std::filesystem::directory_iterator(pluginsDir, dirEc)) {
#ifdef __APPLE__
      const bool isPlugin = entry.is_directory() && entry.path().extension() == ".plugin";
#else
      const bool isPlugin = entry.is_regular_file() && entry.path().extension() == ".dll";
#endif
      if (!isPlugin) continue;

      const std::string stem = entry.path().stem().string();
#ifdef __APPLE__
      const std::string binPath = resolveMacPluginBinaryPath(entry.path());
#else
      const std::string binPath = entry.path().generic_string();
#endif
      const std::string modDataDir = (dataRoot / "obs-plugins" / stem).generic_string();

      obs_module_t* mod = nullptr;
      const int code = obs_open_module(&mod, binPath.c_str(), modDataDir.c_str());
      if (code == MODULE_SUCCESS && mod) {
        if (!obs_init_module(mod)) {
          std::cerr << "[obs_engine] obs_init_module failed for " << stem << "\n";
        }
      } else {
        std::cerr << "[obs_engine] obs_open_module failed for " << stem << " (code=" << code
                  << ", bin=" << binPath << ")\n";
      }
    }
  }
  obs_post_load_modules();
#else
  (void)runtimeRoot;
#endif

  initialized_ = true;
  return true;
}

void ObsEngine::shutdown() {
  if (!initialized_) return;
  if (recording_.load()) {
    (void)stopRecording();
  }
  cleanupActiveObsObjects();
#if PIE_HAVE_LIBOBS
  obs_shutdown();
#endif
  delete impl_;
  impl_ = nullptr;
  initialized_ = false;
}

std::string ObsEngine::obsVersionString() const {
#if PIE_HAVE_LIBOBS
  return obs_get_version_string();
#else
  return "stub-no-libobs";
#endif
}

std::vector<std::string> ObsEngine::availableVideoEncoders() const {
  std::vector<std::string> out;
#if PIE_HAVE_LIBOBS
  const char* id = nullptr;
  for (size_t i = 0; obs_enum_encoder_types(i, &id); ++i) {
    if (obs_get_encoder_type(id) == OBS_ENCODER_VIDEO) {
      out.emplace_back(id);
    }
  }
#else
  out.emplace_back("stub_h264");
#endif
  return out;
}

DeviceCatalog ObsEngine::enumerateDevices() const {
  DeviceCatalog cat;
#ifdef _WIN32
  cat.displays = enumerateWinDisplays();
#if PIE_HAVE_LIBOBS
  // Prefer OBS monitor_id strings if available for exact duplicator_capture match
  auto obsMonitors = readObsPropertyList("monitor_capture", "monitor_id");
  for (size_t i = 0; i < obsMonitors.size() && i < cat.displays.size(); ++i) {
    if (!obsMonitors[i].id.empty()) {
      cat.displays[i].nativeId = obsMonitors[i].id;
    }
  }
  cat.cameras = readObsPropertyList("dshow_input", "video_device_id");
  cat.microphones = readObsPropertyList("wasapi_input_capture", "device_id");
  cat.systemAudioDevices = readObsPropertyList("wasapi_output_capture", "device_id");
#endif
#else
  DisplayInfo fallback;
  fallback.id = "DISPLAY1";
  fallback.name = "Primary Display";
  fallback.isPrimary = true;
  cat.displays.push_back(fallback);
#endif
  return cat;
}

std::string ObsEngine::selectVideoEncoder(const std::string& preference) const {
  const auto avail = availableVideoEncoders();
  auto has = [&](const std::string& id) {
    return std::find(avail.begin(), avail.end(), id) != avail.end();
  };

  if (!preference.empty() && preference != "auto" && has(preference)) {
    return preference;
  }

  const std::vector<std::string> priority = {
      "jim_nvenc",
      "obs_nvenc_h264_tex",
      "ffmpeg_nvenc",
      "obs_qsv11_v2",
      "obs_qsv11",
      "h264_texture_amf",
      "com.apple.videotoolbox.videoencoder.ave.avc",
      "obs_x264",
  };
  for (const auto& candidate : priority) {
    if (has(candidate)) return candidate;
  }
  return avail.empty() ? "obs_x264" : avail.front();
}

void ObsEngine::cleanupActiveObsObjects() {
#if PIE_HAVE_LIBOBS
  if (!impl_) return;

  if (impl_->micMeter) {
    obs_volmeter_detach_source(impl_->micMeter);
    obs_volmeter_destroy(impl_->micMeter);
    impl_->micMeter = nullptr;
  }
  if (impl_->sysMeter) {
    obs_volmeter_detach_source(impl_->sysMeter);
    obs_volmeter_destroy(impl_->sysMeter);
    impl_->sysMeter = nullptr;
  }

  obs_set_output_source(0, nullptr);
  obs_set_output_source(1, nullptr);
  obs_set_output_source(2, nullptr);

  if (impl_->camView) {
    obs_view_set_source(impl_->camView, 0, nullptr);
    obs_view_remove(impl_->camView);
    obs_view_destroy(impl_->camView);
    impl_->camView = nullptr;
  }

  if (impl_->screenOut) { obs_output_release(impl_->screenOut); impl_->screenOut = nullptr; }
  if (impl_->camOut) { obs_output_release(impl_->camOut); impl_->camOut = nullptr; }

  if (impl_->screenVenc) { obs_encoder_release(impl_->screenVenc); impl_->screenVenc = nullptr; }
  if (impl_->camVenc) { obs_encoder_release(impl_->camVenc); impl_->camVenc = nullptr; }
  if (impl_->camAenc) { obs_encoder_release(impl_->camAenc); impl_->camAenc = nullptr; }
  if (impl_->silentAenc) { obs_encoder_release(impl_->silentAenc); impl_->silentAenc = nullptr; }
  if (impl_->micAenc) { obs_encoder_release(impl_->micAenc); impl_->micAenc = nullptr; }
  if (impl_->sysAenc) { obs_encoder_release(impl_->sysAenc); impl_->sysAenc = nullptr; }

  if (impl_->camScene) { obs_scene_release(impl_->camScene); impl_->camScene = nullptr; }
  if (impl_->screenSrc) { obs_source_release(impl_->screenSrc); impl_->screenSrc = nullptr; }
  if (impl_->camSrc) { obs_source_release(impl_->camSrc); impl_->camSrc = nullptr; }
  if (impl_->micSrc) { obs_source_release(impl_->micSrc); impl_->micSrc = nullptr; }
  if (impl_->sysSrc) { obs_source_release(impl_->sysSrc); impl_->sysSrc = nullptr; }
#endif
  micPeakDb_.store(-60.0f);
  sysPeakDb_.store(-60.0f);
}

bool ObsEngine::startRecording(const RecordingRequest& req, std::string& errOut) {
  std::lock_guard<std::mutex> lk(opMu_);
  if (!initialized_) {
    errOut = "ObsEngine is not initialized";
    return false;
  }
  if (recording_.load()) {
    errOut = "Recording already in progress";
    return false;
  }

  activeReq_ = req;
  if (activeReq_.bundleId.empty()) {
    activeReq_.bundleId = defaultBundleIdNow();
  }
  if (activeReq_.outputRoot.empty()) {
    activeReq_.outputRoot = std::filesystem::current_path();
  }

  activeBundleDir_ = activeReq_.outputRoot / activeReq_.bundleId;
  std::error_code ec;
  std::filesystem::create_directories(activeBundleDir_, ec);
  if (ec) {
    errOut = "Failed to create bundle directory: " + ec.message();
    return false;
  }

  const auto catalog = enumerateDevices();
  activeDisplay_ = catalog.displays.front();
  for (const auto& d : catalog.displays) {
    if (d.isPrimary) activeDisplay_ = d;
    if (!activeReq_.screen.displayId.empty() &&
        (d.id == activeReq_.screen.displayId || d.nativeId == activeReq_.screen.displayId ||
         d.name == activeReq_.screen.displayId)) {
      activeDisplay_ = d;
      break;
    }
  }

  // Ensure even dimensions for NV12 / H.264 encoders.
  activeScreenW_ = static_cast<uint32_t>(std::max<int32_t>(2, activeDisplay_.width & ~1));
  activeScreenH_ = static_cast<uint32_t>(std::max<int32_t>(2, activeDisplay_.height & ~1));
  activeCamW_ = std::max<uint32_t>(2, activeReq_.camera.width & ~1);
  activeCamH_ = std::max<uint32_t>(2, activeReq_.camera.height & ~1);
  activeCreatedAtIso_ = currentIso8601Utc();

  const auto eventsPath = activeBundleDir_ / "events.jsonl";
  if (!eventWriter_.open(eventsPath)) {
    errOut = "Failed to open events.jsonl for streaming write";
    return false;
  }

  activeHasCamera_ = false;
  activeHasMic_ = false;
  activeHasSys_ = false;
  micAudioIdx_ = -1;
  sysAudioIdx_ = -1;
  screenStartNs_.store(0);
  camStartNs_.store(0);

#if PIE_HAVE_LIBOBS
  cleanupActiveObsObjects();

  obs_video_info screenOvi{};
  screenOvi.fps_num = activeReq_.screen.fps > 0 ? activeReq_.screen.fps : 60;
  screenOvi.fps_den = 1;
#if defined(_WIN32)
  screenOvi.graphics_module = "libobs-d3d11";
#elif defined(__APPLE__)
  screenOvi.graphics_module = "libobs-metal";
#else
  screenOvi.graphics_module = "libobs-opengl";
#endif
  screenOvi.base_width = activeScreenW_;
  screenOvi.base_height = activeScreenH_;
  screenOvi.output_width = activeScreenW_;
  screenOvi.output_height = activeScreenH_;
  screenOvi.output_format = VIDEO_FORMAT_NV12;
  screenOvi.colorspace = VIDEO_CS_709;
  screenOvi.range = VIDEO_RANGE_PARTIAL;
  screenOvi.adapter = 0;
  screenOvi.gpu_conversion = true;
  screenOvi.scale_type = OBS_SCALE_BICUBIC;

  const int resetRes = obs_reset_video(&screenOvi);
  if (resetRes != OBS_VIDEO_SUCCESS) {
    eventWriter_.close();
    errOut = "obs_reset_video failed for display resolution (" + std::to_string(resetRes) + ")";
    return false;
  }

  // 1. Screen capture source (with OS cursor stripped by default).
  obs_data_t* screenCfg = obs_data_create();
  obs_data_set_bool(screenCfg, "capture_cursor", activeReq_.screen.captureCursor);
#ifdef _WIN32
  obs_data_set_int(screenCfg, "method", 0);  // METHOD_AUTO (DXGI / WGC)
  if (!activeDisplay_.nativeId.empty()) {
    obs_data_set_string(screenCfg, "monitor_id", activeDisplay_.nativeId.c_str());
  }
  impl_->screenSrc = obs_source_create("monitor_capture", "pie_screen", screenCfg, nullptr);
#elif defined(__APPLE__)
  obs_data_set_bool(screenCfg, "show_cursor", activeReq_.screen.captureCursor);
  impl_->screenSrc = obs_source_create("screen_capture", "pie_screen", screenCfg, nullptr);
#endif
  obs_data_release(screenCfg);

  if (!impl_->screenSrc) {
    cleanupActiveObsObjects();
    eventWriter_.close();
    errOut = "Failed to create screen capture source";
    return false;
  }
  obs_set_output_source(0, impl_->screenSrc);

  // 2. Separated audio tracks: Track 0 -> Mic, Track 1 -> System audio.
  int nextAudioIdx = 0;
  if (activeReq_.audio.micDeviceId != "none") {
    obs_data_t* micCfg = obs_data_create();
    if (!activeReq_.audio.micDeviceId.empty()) {
      obs_data_set_string(micCfg, "device_id", activeReq_.audio.micDeviceId.c_str());
    }
    impl_->micSrc = obs_source_create("wasapi_input_capture", "pie_mic", micCfg, nullptr);
    obs_data_release(micCfg);
    if (impl_->micSrc) {
      obs_source_set_audio_mixers(impl_->micSrc, 1u << 0);
      obs_set_output_source(1, impl_->micSrc);
      impl_->micMeter = obs_volmeter_create(OBS_FADER_LOG);
      obs_volmeter_add_callback(impl_->micMeter, onVolmeterCallback, &micPeakDb_);
      obs_volmeter_attach_source(impl_->micMeter, impl_->micSrc);

      obs_data_t* aCfg = obs_data_create();
      obs_data_set_int(aCfg, "bitrate", activeReq_.audio.bitrateKbps);
      impl_->micAenc = obs_audio_encoder_create("ffmpeg_aac", "pie_mic_aac", aCfg, 0, nullptr);
      obs_data_release(aCfg);
      if (impl_->micAenc) {
        obs_encoder_set_audio(impl_->micAenc, obs_get_audio());
        activeHasMic_ = true;
        micAudioIdx_ = nextAudioIdx++;
      }
    }
  }

  if (activeReq_.audio.systemAudioDeviceId != "none") {
    obs_data_t* sysCfg = obs_data_create();
    if (!activeReq_.audio.systemAudioDeviceId.empty()) {
      obs_data_set_string(sysCfg, "device_id", activeReq_.audio.systemAudioDeviceId.c_str());
    }
    impl_->sysSrc = obs_source_create("wasapi_output_capture", "pie_sys_audio", sysCfg, nullptr);
    obs_data_release(sysCfg);
    if (impl_->sysSrc) {
      obs_source_set_audio_mixers(impl_->sysSrc, 1u << 1);
      obs_set_output_source(2, impl_->sysSrc);
      impl_->sysMeter = obs_volmeter_create(OBS_FADER_LOG);
      obs_volmeter_add_callback(impl_->sysMeter, onVolmeterCallback, &sysPeakDb_);
      obs_volmeter_attach_source(impl_->sysMeter, impl_->sysSrc);

      obs_data_t* aCfg = obs_data_create();
      obs_data_set_int(aCfg, "bitrate", activeReq_.audio.bitrateKbps);
      impl_->sysAenc = obs_audio_encoder_create("ffmpeg_aac", "pie_sys_aac", aCfg, 1, nullptr);
      obs_data_release(aCfg);
      if (impl_->sysAenc) {
        obs_encoder_set_audio(impl_->sysAenc, obs_get_audio());
        activeHasSys_ = true;
        sysAudioIdx_ = nextAudioIdx++;
      }
    }
  }

  auto makeVideoEncoder = [&](const std::string& encId, const char* name, int crf) -> obs_encoder_t* {
    obs_data_t* cfg = obs_data_create();
    if (encId == "obs_x264") {
      obs_data_set_string(cfg, "rate_control", "CRF");
      obs_data_set_int(cfg, "crf", crf);
      obs_data_set_string(cfg, "preset", "veryfast");
      obs_data_set_int(cfg, "keyint_sec", 2);
    } else if (encId.find("nvenc") != std::string::npos) {
      obs_data_set_string(cfg, "rate_control", "CQP");
      obs_data_set_int(cfg, "cqp", crf);
      obs_data_set_int(cfg, "keyint_sec", 2);
    } else {
      obs_data_set_string(cfg, "rate_control", "CQP");
      obs_data_set_int(cfg, "cqp", crf);
      obs_data_set_int(cfg, "qp_i", crf);
      obs_data_set_int(cfg, "qp_p", crf);
      obs_data_set_int(cfg, "keyint_sec", 2);
    }
    obs_encoder_t* enc = obs_video_encoder_create(encId.c_str(), name, cfg, nullptr);
    obs_data_release(cfg);
    return enc;
  };

  // 3. Screen ffmpeg_muxer output -> screen.mkv (with automatic fallback to obs_x264).
  const std::string screenMkv = (activeBundleDir_ / "screen.mkv").string();
  auto startScreenWithEncoder = [&](const std::string& encId) -> bool {
    if (impl_->screenOut) { obs_output_release(impl_->screenOut); impl_->screenOut = nullptr; }
    if (impl_->screenVenc) { obs_encoder_release(impl_->screenVenc); impl_->screenVenc = nullptr; }

    impl_->screenVenc = makeVideoEncoder(encId, "pie_screen_venc", activeReq_.screen.crfOrCqp);
    if (!impl_->screenVenc) return false;
    obs_encoder_set_video(impl_->screenVenc, obs_get_video());

    obs_data_t* outCfg = obs_data_create();
    obs_data_set_string(outCfg, "path", screenMkv.c_str());
    impl_->screenOut = obs_output_create("ffmpeg_muxer", "pie_screen_out", outCfg, nullptr);
    obs_data_release(outCfg);
    if (!impl_->screenOut) return false;

    obs_output_set_video_encoder(impl_->screenOut, impl_->screenVenc);
    if (activeHasMic_ && micAudioIdx_ >= 0) {
      obs_output_set_audio_encoder(impl_->screenOut, impl_->micAenc, static_cast<size_t>(micAudioIdx_));
    }
    if (activeHasSys_ && sysAudioIdx_ >= 0) {
      obs_output_set_audio_encoder(impl_->screenOut, impl_->sysAenc, static_cast<size_t>(sysAudioIdx_));
    }
    if (!activeHasMic_ && !activeHasSys_) {
      // ffmpeg_muxer has OBS_OUTPUT_AV and requires at least one audio encoder to start.
      if (!impl_->silentAenc) {
        obs_data_t* aCfg = obs_data_create();
        obs_data_set_int(aCfg, "bitrate", 64);
        impl_->silentAenc = obs_audio_encoder_create("ffmpeg_aac", "pie_silent_aac", aCfg, 2, nullptr);
        obs_data_release(aCfg);
        if (impl_->silentAenc) {
          obs_encoder_set_audio(impl_->silentAenc, obs_get_audio());
        }
      }
      if (impl_->silentAenc) {
        obs_output_set_audio_encoder(impl_->screenOut, impl_->silentAenc, 0);
      }
    }

    signal_handler_connect(obs_output_get_signal_handler(impl_->screenOut), "start",
                           onScreenOutputStartSignal, &screenStartNs_);

    if (!obs_output_start(impl_->screenOut)) {
      return false;
    }
    activeScreenEncoderId_ = encId;
    return true;
  };

  std::string chosenScreenEnc = selectVideoEncoder(activeReq_.screen.encoder);
  if (!startScreenWithEncoder(chosenScreenEnc)) {
    if (chosenScreenEnc == "obs_x264" || !startScreenWithEncoder("obs_x264")) {
      cleanupActiveObsObjects();
      eventWriter_.close();
      errOut = "Failed to start screen output with encoder " + chosenScreenEnc + " or obs_x264";
      return false;
    }
  }

  // 4. Optional independent camera view via obs_view_add2 -> camera.mkv.
  if (activeReq_.camera.enabled) {
    std::string camDevId = activeReq_.camera.deviceId;
    if (camDevId.empty() && !catalog.cameras.empty()) {
      camDevId = catalog.cameras.front().id;
    }
    if (!camDevId.empty()) {
      obs_data_t* camCfg = obs_data_create();
      obs_data_set_string(camCfg, "video_device_id", camDevId.c_str());
      obs_data_set_bool(camCfg, "active", true);
      impl_->camSrc = obs_source_create("dshow_input", "pie_camera", camCfg, nullptr);
      obs_data_release(camCfg);

      if (impl_->camSrc) {
        impl_->camScene = obs_scene_create("pie_cam_scene");
        obs_sceneitem_t* item = obs_scene_add(impl_->camScene, impl_->camSrc);
        if (item) {
          vec2 boundsVec{};
          boundsVec.x = static_cast<float>(activeCamW_);
          boundsVec.y = static_cast<float>(activeCamH_);
          obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
          obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
          obs_sceneitem_set_bounds(item, &boundsVec);
        }

        impl_->camView = obs_view_create();
        obs_view_set_source(impl_->camView, 0, obs_scene_get_source(impl_->camScene));

        obs_video_info camOvi = screenOvi;
        // Match the master libobs graphics tick rate so ffmpeg_muxer's output timebase
        // (which reads obs_output_video() == main canvas fps) stays 1:1 synced with camera frames.
        camOvi.fps_num = screenOvi.fps_num;
        camOvi.fps_den = screenOvi.fps_den;
        camOvi.base_width = activeCamW_;
        camOvi.base_height = activeCamH_;
        camOvi.output_width = activeCamW_;
        camOvi.output_height = activeCamH_;

        video_t* camVideo = obs_view_add2(impl_->camView, &camOvi);
        if (camVideo) {
          const std::string camMkv = (activeBundleDir_ / "camera.mkv").string();
          auto startCamWithEncoder = [&](const std::string& encId) -> bool {
            if (impl_->camOut) { obs_output_release(impl_->camOut); impl_->camOut = nullptr; }
            if (impl_->camVenc) { obs_encoder_release(impl_->camVenc); impl_->camVenc = nullptr; }
            if (impl_->camAenc) { obs_encoder_release(impl_->camAenc); impl_->camAenc = nullptr; }

            impl_->camVenc = makeVideoEncoder(encId, "pie_cam_venc", activeReq_.screen.crfOrCqp);
            if (!impl_->camVenc) return false;
            obs_encoder_set_video(impl_->camVenc, camVideo);

            // ffmpeg_muxer requires OBS_OUTPUT_AV (at least one audio encoder) to pass
            // obs_output_can_begin_data_capture(); remuxing camera.mkv -> camera.mp4 maps 0:v:0 only.
            obs_data_t* camAcfg = obs_data_create();
            obs_data_set_int(camAcfg, "bitrate", 64);
            impl_->camAenc = obs_audio_encoder_create("ffmpeg_aac", "pie_cam_aac", camAcfg, 2, nullptr);
            obs_data_release(camAcfg);
            if (impl_->camAenc) {
              obs_encoder_set_audio(impl_->camAenc, obs_get_audio());
            }

            obs_data_t* camOutCfg = obs_data_create();
            obs_data_set_string(camOutCfg, "path", camMkv.c_str());
            impl_->camOut = obs_output_create("ffmpeg_muxer", "pie_cam_out", camOutCfg, nullptr);
            obs_data_release(camOutCfg);
            if (!impl_->camOut) return false;

            obs_output_set_video_encoder(impl_->camOut, impl_->camVenc);
            if (impl_->camAenc) {
              obs_output_set_audio_encoder(impl_->camOut, impl_->camAenc, 0);
            }
            signal_handler_connect(obs_output_get_signal_handler(impl_->camOut), "start",
                                   onCamOutputStartSignal, &camStartNs_);
            if (!obs_output_start(impl_->camOut)) return false;

            activeCamEncoderId_ = encId;
            return true;
          };

          if (startCamWithEncoder(chosenScreenEnc) || startCamWithEncoder("obs_x264")) {
            activeHasCamera_ = true;
          }
        }
      }
    }
  }
#else
  activeScreenEncoderId_ = "stub_h264";
#endif

  const uint64_t anchorNs = screenStartNs_.load() > 0 ? screenStartNs_.load() : ClockSync::nowNs();
  clock_.anchorOrigin(anchorNs);

  CaptureBoundsPx hookBounds;
  hookBounds.x = activeDisplay_.x;
  hookBounds.y = activeDisplay_.y;
  hookBounds.width = activeDisplay_.width;
  hookBounds.height = activeDisplay_.height;
  hookBounds.scaleFactor = activeDisplay_.scaleFactor;

  inputHook_ = InputHook::createPlatformHook();
  if (inputHook_) {
    inputHook_->start(hookBounds, activeReq_.telemetry, clock_, [this](std::string line) {
      eventWriter_.pushJsonLine(std::move(line));
    });
  }

  recording_.store(true);
  return true;
}

bool ObsEngine::pauseRecording(double& pausedAtSecOut) {
  std::lock_guard<std::mutex> lk(opMu_);
  if (!recording_.load()) return false;
  pausedAtSecOut = clock_.pause();
#if PIE_HAVE_LIBOBS
  if (impl_ && impl_->screenOut && obs_output_can_pause(impl_->screenOut)) {
    obs_output_pause(impl_->screenOut, true);
  }
  if (impl_ && impl_->camOut && obs_output_can_pause(impl_->camOut)) {
    obs_output_pause(impl_->camOut, true);
  }
#endif
  return true;
}

bool ObsEngine::resumeRecording(double& resumedAtSecOut) {
  std::lock_guard<std::mutex> lk(opMu_);
  if (!recording_.load()) return false;
  resumedAtSecOut = clock_.resume();
#if PIE_HAVE_LIBOBS
  if (impl_ && impl_->screenOut && obs_output_can_pause(impl_->screenOut)) {
    obs_output_pause(impl_->screenOut, false);
  }
  if (impl_ && impl_->camOut && obs_output_can_pause(impl_->camOut)) {
    obs_output_pause(impl_->camOut, false);
  }
#endif
  return true;
}

bool ObsEngine::addMarker(const std::string& label, double& tSecOut) {
  if (!recording_.load()) return false;
  const uint64_t tNs = clock_.toMediaNs(ClockSync::nowNs());
  tSecOut = static_cast<double>(tNs) / 1e9;
  nlohmann::json j = {
      {"tNs", tNs},
      {"tSec", tSecOut},
      {"type", "marker"},
  };
  if (!label.empty()) j["label"] = label;
  eventWriter_.pushJsonLine(j.dump());
  return true;
}

RecordingResult ObsEngine::stopRecording() {
  std::lock_guard<std::mutex> lk(opMu_);
  RecordingResult result;
  if (!recording_.load()) {
    result.ok = false;
    result.error = "No active recording";
    return result;
  }

  finalizing_.store(true);
  if (clock_.isPaused()) {
    (void)clock_.resume();
  }
  const double durationSec = clock_.toMediaSec(ClockSync::nowNs());

  if (inputHook_) {
    inputHook_->stop();
    inputHook_.reset();
  }

#if PIE_HAVE_LIBOBS
  if (impl_) {
    if (impl_->screenOut && obs_output_active(impl_->screenOut)) {
      obs_output_stop(impl_->screenOut);
    }
    if (impl_->camOut && obs_output_active(impl_->camOut)) {
      obs_output_stop(impl_->camOut);
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (std::chrono::steady_clock::now() < deadline) {
      const bool sActive = impl_->screenOut && obs_output_active(impl_->screenOut);
      const bool cActive = impl_->camOut && obs_output_active(impl_->camOut);
      if (!sActive && !cActive) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }
#endif

  eventWriter_.close();
  const uint64_t eventCount = eventWriter_.eventCount();

#if PIE_HAVE_LIBOBS
  cleanupActiveObsObjects();
#endif

  double cameraOffsetSec = 0.0;
  if (activeHasCamera_ && camStartNs_.load() > 0 && screenStartNs_.load() > 0) {
    cameraOffsetSec = static_cast<double>(static_cast<int64_t>(camStartNs_.load()) -
                                          static_cast<int64_t>(screenStartNs_.load())) /
                      1e9;
  }

  std::string errMsg;
#if PIE_HAVE_LIBOBS
  if (!remuxAndSplitTracks(activeBundleDir_, activeHasCamera_, activeHasMic_, activeHasSys_,
                           micAudioIdx_, sysAudioIdx_, errMsg)) {
    recording_.store(false);
    finalizing_.store(false);
    result.ok = false;
    result.error = errMsg;
    return result;
  }
#endif

  if (!writeBundleJson(activeReq_, activeDisplay_, durationSec, activeHasCamera_, activeHasMic_,
                       activeHasSys_, cameraOffsetSec, eventCount, errMsg)) {
    recording_.store(false);
    finalizing_.store(false);
    result.ok = false;
    result.error = errMsg;
    return result;
  }

  recording_.store(false);
  finalizing_.store(false);

  result.ok = true;
  result.bundleId = activeReq_.bundleId;
  result.bundleDir = activeBundleDir_;
  result.bundleJsonPath = activeBundleDir_ / "bundle.json";
  result.durationSec = durationSec;
  result.hasCamera = activeHasCamera_;
  result.hasMic = activeHasMic_;
  result.hasSystemAudio = activeHasSys_;
  result.eventCount = eventCount;
  return result;
}

bool ObsEngine::remuxAndSplitTracks(const std::filesystem::path& bundleDir,
                                     bool hasCamera,
                                     bool hasMic,
                                     bool hasSys,
                                     int micStreamIdx,
                                     int sysStreamIdx,
                                     std::string& errOut) {
#ifdef _WIN32
  const auto screenMkv = bundleDir / "screen.mkv";
  if (std::filesystem::exists(screenMkv)) {
    std::ostringstream cmd;
    cmd << "ffmpeg -y -hide_banner -loglevel error -i \"" << screenMkv.string() << "\""
        << " -map 0:v:0 -c copy -movflags +faststart \"" << (bundleDir / "screen.mp4").string()
        << "\"";
    if (hasMic && micStreamIdx >= 0) {
      cmd << " -map 0:a:" << micStreamIdx << " -c copy \"" << (bundleDir / "mic.m4a").string()
          << "\"";
    }
    if (hasSys && sysStreamIdx >= 0) {
      cmd << " -map 0:a:" << sysStreamIdx << " -c copy \""
          << (bundleDir / "system.m4a").string() << "\"";
    }

    std::string procOut;
    const int rc = runProcessQuiet(utf8ToWide(cmd.str()), procOut);
    if (rc != 0) {
      errOut = "ffmpeg remux failed for screen.mkv (exit " + std::to_string(rc) + "): " + procOut;
      return false;
    }
    std::error_code ec;
    std::filesystem::remove(screenMkv, ec);
  }

  const auto camMkv = bundleDir / "camera.mkv";
  if (hasCamera && std::filesystem::exists(camMkv)) {
    std::ostringstream cmd;
    cmd << "ffmpeg -y -hide_banner -loglevel error -i \"" << camMkv.string() << "\""
        << " -map 0:v:0 -c copy -movflags +faststart \"" << (bundleDir / "camera.mp4").string()
        << "\"";
    std::string procOut;
    const int rc = runProcessQuiet(utf8ToWide(cmd.str()), procOut);
    if (rc != 0) {
      errOut = "ffmpeg remux failed for camera.mkv (exit " + std::to_string(rc) + "): " + procOut;
      return false;
    }
    std::error_code ec;
    std::filesystem::remove(camMkv, ec);
  }
#else
  (void)bundleDir;
  (void)hasCamera;
  (void)hasMic;
  (void)hasSys;
  (void)micStreamIdx;
  (void)sysStreamIdx;
  (void)errOut;
#endif
  return true;
}

bool ObsEngine::writeBundleJson(const RecordingRequest& req,
                                const DisplayInfo& display,
                                double durationSec,
                                bool hasCamera,
                                bool hasMic,
                                bool hasSys,
                                double cameraOffsetSec,
                                uint64_t eventCount,
                                std::string& errOut) const {
  nlohmann::json pauseArr = nlohmann::json::array();
  for (const auto& iv : clock_.pauseIntervals()) {
    pauseArr.push_back({{"startSec", iv.startSec}, {"endSec", iv.endSec}});
  }

  nlohmann::json bundle = {
      {"schemaVersion", 1},
      {"bundleId", req.bundleId},
      {"createdAt", activeCreatedAtIso_},
      {"durationSec", durationSec},
      {"status", "ready"},
      {"recorder",
       {
           {"pluginId", "pie-recorder"},
           {"version", PIE_RECORDER_VERSION},
           {"obsVersion", obsVersionString()},
#if defined(_WIN32)
           {"platform", "windows"},
           {"arch", "x64"},
#elif defined(__APPLE__)
           {"platform", "macos"},
           {"arch", "arm64"},
#else
           {"platform", "linux"},
           {"arch", "x64"},
#endif
       }},
      {"clock",
       {
           {"originMonotonicNs", clock_.originNs()},
           {"timebase", "obs_monotonic_ns"},
           {"pauseIntervals", pauseArr},
       }},
      {"display",
       {
           {"captureMode", req.screen.mode.empty() ? "display" : req.screen.mode},
           {"displayId", display.id},
           {"boundsPx",
            {
                {"x", display.x},
                {"y", display.y},
                {"width", display.width},
                {"height", display.height},
            }},
           {"scaleFactor", display.scaleFactor},
           {"cursorBakedIn", req.screen.captureCursor},
       }},
      {"tracks",
       {
           {"screen",
            {
                {"file", "screen.mp4"},
                {"width", activeScreenW_},
                {"height", activeScreenH_},
                {"fps", req.screen.fps},
                {"codec", req.screen.codec},
                {"encoderId", activeScreenEncoderId_},
                {"pixelFormat", "nv12"},
                {"colorSpace", "bt709"},
                {"startOffsetSec", 0.0},
                {"durationSec", durationSec},
                {"hasEmbeddedAudio", false},
            }},
           {"camera", nullptr},
           {"mic", nullptr},
           {"systemAudio", nullptr},
       }},
      {"events",
       {
           {"file", "events.jsonl"},
           {"format", "jsonl"},
           {"schemaVersion", 1},
           {"sampleRateHz", req.telemetry.mouseMoveHz},
           {"eventCount", eventCount},
           {"captures",
            {
                {"mouseMove", true},
                {"mouseClick", true},
                {"mouseWheel", true},
                {"cursorShape", req.telemetry.captureCursorShape},
                {"hotkeys", req.telemetry.captureHotkeys},
                {"rawKeystrokes", req.telemetry.captureRawKeystrokes},
                {"activeWindow", req.telemetry.captureActiveWindow},
            }},
       }},
      {"suggestedPreset",
       {
           {"template", req.handoff.templateId.empty() ? "template-course-tutorial"
                                                       : req.handoff.templateId},
           {"aspect", "16:9"},
           {"defaultCameraLayout", hasCamera ? "pip-right" : "none"},
       }},
  };

  if (!req.title.empty()) {
    bundle["title"] = req.title;
  }

  if (hasCamera) {
    bundle["tracks"]["camera"] = {
        {"file", "camera.mp4"},
        {"width", activeCamW_},
        {"height", activeCamH_},
        {"fps", req.camera.fps},
        {"codec", "h264"},
        {"encoderId", activeCamEncoderId_},
        {"pixelFormat", "nv12"},
        {"colorSpace", "bt709"},
        {"startOffsetSec", cameraOffsetSec},
        {"durationSec", durationSec},
        {"hasEmbeddedAudio", false},
        {"mirrored", req.camera.mirrored},
    };
  }

  if (hasMic) {
    bundle["tracks"]["mic"] = {
        {"file", "mic.m4a"},
        {"deviceName", req.audio.micDeviceId},
        {"sampleRate", req.audio.sampleRate},
        {"channels", 2},
        {"codec", "aac"},
        {"bitrateKbps", req.audio.bitrateKbps},
        {"startOffsetSec", 0.0},
        {"durationSec", durationSec},
    };
  }

  if (hasSys) {
    bundle["tracks"]["systemAudio"] = {
        {"file", "system.m4a"},
        {"deviceName", req.audio.systemAudioDeviceId},
        {"sampleRate", req.audio.sampleRate},
        {"channels", 2},
        {"codec", "aac"},
        {"bitrateKbps", req.audio.bitrateKbps},
        {"startOffsetSec", 0.0},
        {"durationSec", durationSec},
    };
  }

  const auto tmpPath = activeBundleDir_ / "bundle.json.tmp";
  const auto finalPath = activeBundleDir_ / "bundle.json";
  {
    std::ofstream out(tmpPath, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!out.is_open()) {
      errOut = "Failed to open bundle.json.tmp for write";
      return false;
    }
    out << bundle.dump(2) << '\n';
    out.flush();
    if (!out.good()) {
      errOut = "Failed writing bundle.json.tmp";
      return false;
    }
  }

  std::error_code ec;
  std::filesystem::rename(tmpPath, finalPath, ec);
  if (ec) {
    std::filesystem::remove(finalPath, ec);
    ec.clear();
    std::filesystem::rename(tmpPath, finalPath, ec);
    if (ec) {
      errOut = "Failed renaming bundle.json.tmp -> bundle.json: " + ec.message();
      return false;
    }
  }
  return true;
}

StatusSnapshot ObsEngine::getStatusSnapshot() const {
  StatusSnapshot snap;
  if (finalizing_.load()) {
    snap.state = "finalizing";
  } else if (recording_.load()) {
    snap.state = clock_.isPaused() ? "paused" : "recording";
    snap.elapsedSec = clock_.toMediaSec(ClockSync::nowNs());
  } else {
    snap.state = "idle";
  }

  snap.bundleId = activeReq_.bundleId;
  snap.bundleDir = activeBundleDir_;
  snap.micPeakDb = micPeakDb_.load(std::memory_order_relaxed);
  snap.sysPeakDb = sysPeakDb_.load(std::memory_order_relaxed);
  snap.eventCount = eventWriter_.eventCount();

#if PIE_HAVE_LIBOBS
  if (impl_ && impl_->screenOut) {
    snap.droppedFrames = static_cast<uint32_t>(obs_output_get_frames_dropped(impl_->screenOut));
  }
#endif

  std::error_code ec;
  const auto targetDir = activeBundleDir_.empty() ? std::filesystem::current_path() : activeBundleDir_;
  const auto spaceInfo = std::filesystem::space(targetDir, ec);
  if (!ec) {
    snap.diskFreeBytes = spaceInfo.available;
  }
  return snap;
}

}  // namespace pie_recorder
