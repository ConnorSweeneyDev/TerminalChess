#pragma once

#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "bridge.hpp"

// Runs Stockfish on its own thread so that the interface never waits for it. Stockfish is only loaded on first use.
class analyzer
{
public:
  static constexpr int maximum_lines{5};

  struct result
  {
    std::string fen{};
    // From best to worst, with fewer than the maximum if there are not enough legal moves.
    std::vector<bridge::report> lines{};
  };

  explicit analyzer(std::function<void()> on_change_callback);
  ~analyzer();
  analyzer(const analyzer &) = delete;
  analyzer &operator=(const analyzer &) = delete;
  analyzer(analyzer &&) = delete;
  analyzer &operator=(analyzer &&) = delete;

  // Replaces the position being analysed; without one, the engine is stopped.
  void analyse(const std::optional<std::string> &fen);
  std::optional<result> latest() const;

private:
  void work();

  std::function<void()> on_change{};
  mutable std::mutex mutex{};
  std::condition_variable wake{};
  std::optional<std::string> wanted{};
  std::optional<result> current{};
  bool changed{};
  bool stopping{};
  std::thread worker{};
};
