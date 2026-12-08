#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

#include "ipc_server.hpp"
#include "obs_engine.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

void printUsage() {
  std::cout
      << "pie-recorder v" << PIE_RECORDER_VERSION << " (GPL-3.0-or-later)\n"
      << "Headless multi-track screen + camera + cursor telemetry companion for Pie AICut.\n\n"
      << "Usage:\n"
      << "  pie-recorder [options]\n\n"
      << "Options:\n"
      << "  --host <addr>           Bind address (default: 127.0.0.1)\n"
      << "  --port <port>           HTTP/SSE control port (default: 17431)\n"
      << "  --token <hex>           Bearer auth token required by control API\n"
      << "  --parent-pid <pid>      Parent Pie AICut PID for orphan shutdown protection\n"
      << "  --bridge-file <path>    Path to ~/.pie-aicut/bridge.json for auto handoff\n"
      << "  --runtime-root <dir>    Directory containing data/libobs and obs-plugins\n"
      << "  --smoke-record <sec>    Record directly for <sec> seconds and exit (CLI test mode)\n"
      << "  --output-root <dir>     Output root for --smoke-record\n"
      << "  --version               Print version and libobs status\n"
      << "  --help                  Show this help\n";
}

}  // namespace

int main(int argc, char* argv[]) {
#ifdef _WIN32
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif

  pie_recorder::ServerConfig serverCfg;
  std::filesystem::path exeDir = std::filesystem::weakly_canonical(argv[0]).parent_path();
  std::filesystem::path runtimeRoot = exeDir;
  if (!std::filesystem::exists(runtimeRoot / "data" / "libobs") &&
      std::filesystem::exists(exeDir.parent_path() / "data" / "libobs")) {
    runtimeRoot = exeDir.parent_path();
  }

  bool showVersionOnly = false;
  int smokeRecordSec = 0;
  std::filesystem::path smokeOutputRoot = std::filesystem::temp_directory_path() / "pie-recorder-smoke";

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto nextVal = [&](const char* flag) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << "Missing value for " << flag << "\n";
        std::exit(2);
      }
      return argv[++i];
    };

    if (arg == "--help" || arg == "-h") {
      printUsage();
      return 0;
    } else if (arg == "--version") {
      showVersionOnly = true;
    } else if (arg == "--host") {
      serverCfg.host = nextVal("--host");
    } else if (arg == "--port") {
      serverCfg.port = static_cast<uint16_t>(std::stoi(nextVal("--port")));
    } else if (arg == "--token") {
      serverCfg.authToken = nextVal("--token");
    } else if (arg == "--parent-pid") {
      serverCfg.parentPid = std::stoull(nextVal("--parent-pid"));
    } else if (arg == "--bridge-file") {
      serverCfg.bridgeFile = nextVal("--bridge-file");
    } else if (arg == "--runtime-root") {
      runtimeRoot = nextVal("--runtime-root");
    } else if (arg == "--smoke-record") {
      smokeRecordSec = std::stoi(nextVal("--smoke-record"));
    } else if (arg == "--output-root") {
      smokeOutputRoot = nextVal("--output-root");
    } else {
      std::cerr << "Unknown option: " << arg << "\n";
      return 2;
    }
  }

  pie_recorder::ObsEngine engine;
  if (!engine.initialize(runtimeRoot)) {
    std::cerr << "[pie-recorder] Failed to initialize runtime at " << runtimeRoot << "\n";
    return 1;
  }

  if (showVersionOnly) {
    std::cout << "pie-recorder " << PIE_RECORDER_VERSION
              << " (libobs=" << engine.obsVersionString() << ")\n";
    engine.shutdown();
    return 0;
  }

  if (smokeRecordSec > 0) {
    pie_recorder::RecordingRequest req;
    req.outputRoot = smokeOutputRoot;
    req.title = "CLI Smoke Recording";
    std::string err;
    if (!engine.startRecording(req, err)) {
      std::cerr << "[pie-recorder] Smoke start failed: " << err << "\n";
      engine.shutdown();
      return 1;
    }
    std::this_thread::sleep_for(std::chrono::seconds(smokeRecordSec));
    double markerT = 0.0;
    engine.addMarker("smoke-marker", markerT);
    const auto res = engine.stopRecording();
    engine.shutdown();
    if (!res.ok) {
      std::cerr << "[pie-recorder] Smoke stop failed: " << res.error << "\n";
      return 1;
    }
    std::cout << "[pie-recorder] Smoke recording ready: " << res.bundleJsonPath
              << " (duration=" << res.durationSec << "s, events=" << res.eventCount << ")\n";
    return 0;
  }

  std::cout << "[pie-recorder] Initialized (version=" << PIE_RECORDER_VERSION
            << ", libobs=" << engine.obsVersionString()
            << ", bind=" << serverCfg.host << ":" << serverCfg.port << ")\n";

  pie_recorder::IpcServer server(engine);
  const bool serverOk = server.runBlocking(serverCfg);
  engine.shutdown();
  return serverOk ? 0 : 1;
}
