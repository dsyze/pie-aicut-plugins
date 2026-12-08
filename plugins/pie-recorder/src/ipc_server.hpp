#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "obs_engine.hpp"

namespace pie_recorder {

struct ServerConfig {
  std::string host = "127.0.0.1";
  uint16_t port = 17431;
  std::string authToken;
  uint64_t parentPid = 0;
  std::filesystem::path bridgeFile;
};

/**
 * Localhost HTTP/JSON + SSE control server (see protocol/recorder-ipc.v1.md).
 */
class IpcServer {
 public:
  explicit IpcServer(ObsEngine& engine) : engine_(engine) {}

  bool runBlocking(const ServerConfig& config);
  void requestStop();

 private:
  ObsEngine& engine_;
  std::atomic<bool> stopRequested_{false};
  std::function<void()> stopHttpServer_;
};

}  // namespace pie_recorder
