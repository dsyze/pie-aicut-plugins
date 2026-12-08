#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

namespace pie_recorder {

/**
 * Streaming JSONL writer for events.jsonl.
 * Input hook threads push serialized lines non-blockingly; a dedicated writer
 * thread flushes periodically so crash recovery preserves almost all telemetry.
 */
class EventWriter {
 public:
  EventWriter() = default;
  ~EventWriter() { close(); }

  bool open(const std::filesystem::path& filePath) {
    close();
    file_.open(filePath, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!file_.is_open()) return false;

    running_.store(true);
    eventCount_.store(0);
    worker_ = std::thread([this]() { flushLoop(); });
    return true;
  }

  void pushJsonLine(std::string line) {
    if (!running_.load(std::memory_order_relaxed)) return;
    {
      std::lock_guard<std::mutex> lock(mu_);
      queue_.push(std::move(line));
    }
    eventCount_.fetch_add(1, std::memory_order_relaxed);
    cv_.notify_one();
  }

  void close() {
    if (!running_.exchange(false)) return;
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    if (file_.is_open()) {
      file_.flush();
      file_.close();
    }
  }

  bool isOpen() const { return running_.load(std::memory_order_relaxed); }
  uint64_t eventCount() const { return eventCount_.load(std::memory_order_relaxed); }

 private:
  void flushLoop() {
    std::queue<std::string> batch;
    uint64_t sinceFlush = 0;

    while (true) {
      {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait_for(lock, std::chrono::milliseconds(250), [this]() {
          return !queue_.empty() || !running_.load();
        });
        std::swap(batch, queue_);
      }

      while (!batch.empty()) {
        file_ << batch.front() << '\n';
        batch.pop();
        ++sinceFlush;
      }

      if (sinceFlush > 0) {
        file_.flush();
        sinceFlush = 0;
      }

      if (!running_.load()) {
        std::lock_guard<std::mutex> lock(mu_);
        if (queue_.empty()) break;
      }
    }
  }

  std::ofstream file_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::queue<std::string> queue_;
  std::atomic<bool> running_{false};
  std::atomic<uint64_t> eventCount_{0};
  std::thread worker_;
};

}  // namespace pie_recorder
