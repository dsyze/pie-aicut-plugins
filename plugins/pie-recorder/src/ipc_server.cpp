// IMPORTANT: Include httplib.h before windows.h to avoid Winsock header conflicts.
#include <httplib.h>

#include "ipc_server.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#endif

namespace pie_recorder {

namespace {

void sendJson(httplib::Response& res, int status, const nlohmann::json& body) {
  res.status = status;
  res.set_content(body.dump(), "application/json; charset=utf-8");
}

bool parseJsonBody(const httplib::Request& req, nlohmann::json& out, std::string& errOut) {
  if (req.body.empty()) {
    out = nlohmann::json::object();
    return true;
  }
  try {
    out = nlohmann::json::parse(req.body);
    return true;
  } catch (const std::exception& e) {
    errOut = std::string("Invalid JSON body: ") + e.what();
    return false;
  }
}

RecordingRequest parseRecordingRequest(const nlohmann::json& j) {
  RecordingRequest r;
  if (j.contains("outputRoot") && j["outputRoot"].is_string()) {
    r.outputRoot = std::filesystem::path(j["outputRoot"].get<std::string>());
  }
  if (j.contains("bundleId") && j["bundleId"].is_string()) {
    r.bundleId = j["bundleId"].get<std::string>();
  }
  if (j.contains("title") && j["title"].is_string()) {
    r.title = j["title"].get<std::string>();
  }

  if (j.contains("screen") && j["screen"].is_object()) {
    const auto& s = j["screen"];
    if (s.contains("mode") && s["mode"].is_string()) r.screen.mode = s["mode"].get<std::string>();
    if (s.contains("displayId") && s["displayId"].is_string()) {
      r.screen.displayId = s["displayId"].get<std::string>();
    }
    if (s.contains("fps") && s["fps"].is_number_unsigned()) r.screen.fps = s["fps"].get<uint32_t>();
    if (s.contains("captureCursor") && s["captureCursor"].is_boolean()) {
      r.screen.captureCursor = s["captureCursor"].get<bool>();
    }
    if (s.contains("codec") && s["codec"].is_string()) r.screen.codec = s["codec"].get<std::string>();
    if (s.contains("encoder") && s["encoder"].is_string()) {
      r.screen.encoder = s["encoder"].get<std::string>();
    }
    if (s.contains("crfOrCqp") && s["crfOrCqp"].is_number_integer()) {
      r.screen.crfOrCqp = s["crfOrCqp"].get<int32_t>();
    }
  }

  if (j.contains("camera") && j["camera"].is_object()) {
    const auto& c = j["camera"];
    if (c.contains("enabled") && c["enabled"].is_boolean()) r.camera.enabled = c["enabled"].get<bool>();
    if (c.contains("deviceId") && c["deviceId"].is_string()) {
      r.camera.deviceId = c["deviceId"].get<std::string>();
    }
    if (c.contains("width") && c["width"].is_number_unsigned()) r.camera.width = c["width"].get<uint32_t>();
    if (c.contains("height") && c["height"].is_number_unsigned()) {
      r.camera.height = c["height"].get<uint32_t>();
    }
    if (c.contains("fps") && c["fps"].is_number_unsigned()) r.camera.fps = c["fps"].get<uint32_t>();
    if (c.contains("mirrored") && c["mirrored"].is_boolean()) {
      r.camera.mirrored = c["mirrored"].get<bool>();
    }
  }

  if (j.contains("audio") && j["audio"].is_object()) {
    const auto& a = j["audio"];
    if (a.contains("micDeviceId") && a["micDeviceId"].is_string()) {
      r.audio.micDeviceId = a["micDeviceId"].get<std::string>();
    }
    if (a.contains("systemAudioDeviceId") && a["systemAudioDeviceId"].is_string()) {
      r.audio.systemAudioDeviceId = a["systemAudioDeviceId"].get<std::string>();
    }
    if (a.contains("sampleRate") && a["sampleRate"].is_number_unsigned()) {
      r.audio.sampleRate = a["sampleRate"].get<uint32_t>();
    }
    if (a.contains("codec") && a["codec"].is_string()) r.audio.codec = a["codec"].get<std::string>();
    if (a.contains("bitrateKbps") && a["bitrateKbps"].is_number_unsigned()) {
      r.audio.bitrateKbps = a["bitrateKbps"].get<uint32_t>();
    }
  }

  if (j.contains("telemetry") && j["telemetry"].is_object()) {
    const auto& t = j["telemetry"];
    if (t.contains("mouseMoveHz") && t["mouseMoveHz"].is_number_unsigned()) {
      r.telemetry.mouseMoveHz = t["mouseMoveHz"].get<uint32_t>();
    }
    if (t.contains("cursorShape") && t["cursorShape"].is_boolean()) {
      r.telemetry.captureCursorShape = t["cursorShape"].get<bool>();
    }
    if (t.contains("hotkeys") && t["hotkeys"].is_boolean()) {
      r.telemetry.captureHotkeys = t["hotkeys"].get<bool>();
    }
    if (t.contains("rawKeystrokes") && t["rawKeystrokes"].is_boolean()) {
      r.telemetry.captureRawKeystrokes = t["rawKeystrokes"].get<bool>();
    }
    if (t.contains("activeWindow") && t["activeWindow"].is_boolean()) {
      r.telemetry.captureActiveWindow = t["activeWindow"].get<bool>();
    }
  }

  if (j.contains("handoff") && j["handoff"].is_object()) {
    const auto& h = j["handoff"];
    if (h.contains("notifyPieAicut") && h["notifyPieAicut"].is_boolean()) {
      r.handoff.notifyPieAicut = h["notifyPieAicut"].get<bool>();
    }
    if (h.contains("autoCreateDraft") && h["autoCreateDraft"].is_boolean()) {
      r.handoff.autoCreateDraft = h["autoCreateDraft"].get<bool>();
    }
    if (h.contains("template") && h["template"].is_string()) {
      r.handoff.templateId = h["template"].get<std::string>();
    }
  }

  return r;
}

bool notifyPieAicutBridge(const std::filesystem::path& bridgeFile,
                          const RecordingResult& result) {
  std::filesystem::path path = bridgeFile;
  if (path.empty()) {
#ifdef _WIN32
    if (const char* home = std::getenv("USERPROFILE")) {
      path = std::filesystem::path(home) / ".pie-aicut" / "bridge.json";
    }
#else
    if (const char* home = std::getenv("HOME")) {
      path = std::filesystem::path(home) / ".pie-aicut" / "bridge.json";
    }
#endif
  }

  if (path.empty() || !std::filesystem::exists(path)) return false;

  try {
    std::ifstream in(path);
    nlohmann::json bridge;
    in >> bridge;
    int port = bridge.value("port", 17420);
    std::string host = bridge.value("host", std::string("127.0.0.1"));
    if (bridge.contains("url") && bridge["url"].is_string()) {
      const std::string url = bridge["url"].get<std::string>();
      const auto colonPos = url.rfind(':');
      if (colonPos != std::string::npos) {
        port = std::stoi(url.substr(colonPos + 1));
      }
    }

    httplib::Client cli(host, port);
    cli.set_connection_timeout(1, 0);
    cli.set_read_timeout(2, 0);

    nlohmann::json payload = {
        {"bundleId", result.bundleId},
        {"bundleDir", result.bundleDir.string()},
        {"bundlePath", result.bundleJsonPath.string()},
        {"durationSec", result.durationSec},
    };
    auto res = cli.Post("/api/recordings/handoff", payload.dump(), "application/json");
    return res && res->status >= 200 && res->status < 300;
  } catch (...) {
    return false;
  }
}

bool isParentAlive(uint64_t parentPid) {
  if (parentPid == 0) return true;
#ifdef _WIN32
  HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(parentPid));
  if (!proc) return false;
  const DWORD wait = WaitForSingleObject(proc, 0);
  CloseHandle(proc);
  return wait == WAIT_TIMEOUT;
#else
  return kill(static_cast<pid_t>(parentPid), 0) == 0;
#endif
}

}  // namespace

void IpcServer::requestStop() {
  stopRequested_.store(true);
  if (stopHttpServer_) stopHttpServer_();
}

bool IpcServer::runBlocking(const ServerConfig& config) {
  httplib::Server svr;
  stopRequested_.store(false);
  stopHttpServer_ = [&svr]() { svr.stop(); };

  if (config.authToken.empty()) {
    std::cerr << "[ipc_server] WARNING: running without --token (localhost dev mode)\n";
  }

  std::mutex sseMu;
  nlohmann::json lastReadyEvent;
  uint64_t readySeq = 0;

  // Bearer token gate (skip /api/health so discovery can probe readiness).
  svr.set_pre_routing_handler([&](const httplib::Request& req, httplib::Response& res) {
    if (req.path == "/api/health" || config.authToken.empty()) {
      return httplib::Server::HandlerResponse::Unhandled;
    }
    const std::string expected = "Bearer " + config.authToken;
    if (req.get_header_value("Authorization") != expected) {
      sendJson(res, 401, {{"ok", false}, {"error", "Unauthorized"}});
      return httplib::Server::HandlerResponse::Handled;
    }
    return httplib::Server::HandlerResponse::Unhandled;
  });

  svr.Get("/api/health", [&](const httplib::Request&, httplib::Response& res) {
    const auto snap = engine_.getStatusSnapshot();
    nlohmann::json body = {
        {"ok", engine_.isInitialized()},
        {"pluginId", "pie-recorder"},
        {"version", PIE_RECORDER_VERSION},
        {"obsVersion", engine_.obsVersionString()},
        {"state", snap.state},
        {"encoders", engine_.availableVideoEncoders()},
        {"permissions",
         {
             {"screenRecording", true},
             {"camera", true},
             {"microphone", true},
             {"inputMonitoring", true},
             {"accessibility", true},
         }},
    };
    sendJson(res, 200, body);
  });

  svr.Get("/api/devices", [&](const httplib::Request&, httplib::Response& res) {
    const auto cat = engine_.enumerateDevices();
    nlohmann::json displays = nlohmann::json::array();
    for (const auto& d : cat.displays) {
      displays.push_back({
          {"id", d.id},
          {"nativeId", d.nativeId},
          {"name", d.name},
          {"x", d.x},
          {"y", d.y},
          {"width", d.width},
          {"height", d.height},
          {"scaleFactor", d.scaleFactor},
          {"isPrimary", d.isPrimary},
      });
    }

    auto toDevArray = [](const std::vector<DeviceInfo>& devs) {
      nlohmann::json arr = nlohmann::json::array();
      for (const auto& v : devs) {
        arr.push_back({{"id", v.id}, {"name", v.name}, {"isDefault", v.isDefault}});
      }
      return arr;
    };

    sendJson(res, 200, {
        {"ok", true},
        {"displays", displays},
        {"windows", nlohmann::json::array()},
        {"cameras", toDevArray(cat.cameras)},
        {"microphones", toDevArray(cat.microphones)},
        {"systemAudioDevices", toDevArray(cat.systemAudioDevices)},
    });
  });

  svr.Get("/api/permissions", [&](const httplib::Request&, httplib::Response& res) {
    sendJson(res, 200, {
        {"screenRecording", true},
        {"camera", true},
        {"microphone", true},
        {"inputMonitoring", true},
        {"accessibility", true},
    });
  });

  svr.Post("/api/recording/start", [&](const httplib::Request& req, httplib::Response& res) {
    nlohmann::json body;
    std::string err;
    if (!parseJsonBody(req, body, err)) {
      sendJson(res, 400, {{"ok", false}, {"error", err}});
      return;
    }

    RecordingRequest r = parseRecordingRequest(body);
    if (!engine_.startRecording(r, err)) {
      sendJson(res, 409, {{"ok", false}, {"error", err}});
      return;
    }

    const auto snap = engine_.getStatusSnapshot();
    sendJson(res, 200, {
        {"ok", true},
        {"bundleId", snap.bundleId},
        {"bundleDir", snap.bundleDir.string()},
    });
  });

  svr.Post("/api/recording/pause", [&](const httplib::Request&, httplib::Response& res) {
    double t = 0.0;
    if (!engine_.pauseRecording(t)) {
      sendJson(res, 409, {{"ok", false}, {"error", "No active recording"}});
      return;
    }
    sendJson(res, 200, {{"ok", true}, {"pausedAtSec", t}});
  });

  svr.Post("/api/recording/resume", [&](const httplib::Request&, httplib::Response& res) {
    double t = 0.0;
    if (!engine_.resumeRecording(t)) {
      sendJson(res, 409, {{"ok", false}, {"error", "No active recording"}});
      return;
    }
    sendJson(res, 200, {{"ok", true}, {"resumedAtSec", t}});
  });

  svr.Post("/api/recording/marker", [&](const httplib::Request& req, httplib::Response& res) {
    nlohmann::json body;
    std::string err;
    if (!parseJsonBody(req, body, err)) {
      sendJson(res, 400, {{"ok", false}, {"error", err}});
      return;
    }
    std::string label = body.value("label", std::string(""));
    double t = 0.0;
    if (!engine_.addMarker(label, t)) {
      sendJson(res, 409, {{"ok", false}, {"error", "No active recording"}});
      return;
    }
    sendJson(res, 200, {{"ok", true}, {"tSec", t}});
  });

  svr.Post("/api/recording/stop", [&](const httplib::Request&, httplib::Response& res) {
    const auto result = engine_.stopRecording();
    if (!result.ok) {
      sendJson(res, 409, {{"ok", false}, {"error", result.error}});
      return;
    }

    const bool bridged = notifyPieAicutBridge(config.bridgeFile, result);
    nlohmann::json resp = {
        {"ok", true},
        {"bundleId", result.bundleId},
        {"bundleDir", result.bundleDir.string()},
        {"bundlePath", result.bundleJsonPath.string()},
        {"durationSec", result.durationSec},
        {"tracks",
         {
             {"screen", true},
             {"camera", result.hasCamera},
             {"mic", result.hasMic},
             {"systemAudio", result.hasSystemAudio},
         }},
        {"eventCount", result.eventCount},
        {"handoff", {{"notified", bridged}}},
    };

    {
      std::lock_guard<std::mutex> lk(sseMu);
      lastReadyEvent = resp;
      ++readySeq;
    }

    sendJson(res, 200, resp);
  });

  svr.Get("/api/events/stream", [&](const httplib::Request&, httplib::Response& res) {
    res.set_header("Cache-Control", "no-cache");
    res.set_chunked_content_provider(
        "text/event-stream; charset=utf-8",
        [&, seenReady = readySeq](size_t, httplib::DataSink& sink) mutable {
          if (stopRequested_.load() || !svr.is_running()) return false;

          const auto snap = engine_.getStatusSnapshot();
          nlohmann::json j = {
              {"state", snap.state},
              {"bundleId", snap.bundleId},
              {"elapsedSec", snap.elapsedSec},
              {"micPeakDb", snap.micPeakDb},
              {"sysPeakDb", snap.sysPeakDb},
              {"droppedFrames", snap.droppedFrames},
              {"diskFreeBytes", snap.diskFreeBytes},
              {"eventCount", snap.eventCount},
          };
          std::string chunk = "event: status\ndata: " + j.dump() + "\n\n";

          {
            std::lock_guard<std::mutex> lk(sseMu);
            if (readySeq != seenReady) {
              seenReady = readySeq;
              chunk += "event: recording_ready\ndata: " + lastReadyEvent.dump() + "\n\n";
            }
          }

          if (!sink.write(chunk.data(), chunk.size())) return false;
          std::this_thread::sleep_for(std::chrono::milliseconds(200));
          return true;
        });
  });

  svr.Post("/api/shutdown", [&](const httplib::Request&, httplib::Response& res) {
    sendJson(res, 200, {{"ok", true}});
    std::thread([this]() {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      requestStop();
    }).detach();
  });

  std::thread watchdog;
  if (config.parentPid != 0) {
    watchdog = std::thread([&]() {
      while (!stopRequested_.load()) {
        if (!isParentAlive(config.parentPid)) {
          std::cerr << "[ipc_server] Parent PID " << config.parentPid
                    << " exited; finalizing and shutting down.\n";
          if (engine_.isRecording()) {
            (void)engine_.stopRecording();
          }
          requestStop();
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
      }
    });
  }

  std::cout << "[ipc_server] Listening on http://" << config.host << ":" << config.port << "\n";
  const bool ok = svr.listen(config.host, config.port);

  stopRequested_.store(true);
  if (watchdog.joinable()) watchdog.join();
  return ok;
}

}  // namespace pie_recorder
