#include "analyzer.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "bridge.hpp"
#include "position.hpp"

namespace
{
  constexpr int maximum_depth{30};
  constexpr int hash_megabytes{128};
}

analyzer::analyzer(std::function<void()> on_change_callback) : on_change{std::move(on_change_callback)}
{
  worker = std::thread{[this] { work(); }};
}

analyzer::~analyzer()
{
  {
    const std::scoped_lock lock{mutex};
    stopping = true;
  }
  wake.notify_one();
  worker.join();
}

void analyzer::analyse(const std::optional<std::string> &fen)
{
  {
    const std::scoped_lock lock{mutex};
    if (wanted == fen) return;
    wanted = fen;
    current.reset();
    changed = true;
  }
  wake.notify_one();
}

std::optional<analyzer::result> analyzer::latest() const
{
  const std::scoped_lock lock{mutex};
  return current;
}

void analyzer::work()
{
  std::unique_ptr<bridge::engine> engine{};
  while (true)
  {
    std::optional<std::string> fen{};
    {
      std::unique_lock lock{mutex};
      wake.wait(lock, [this] { return changed || stopping; });
      if (stopping) return;
      changed = false;
      fen = wanted;
    }

    // The mutex must not be held here, since stopping waits for callbacks that take it.
    if (!fen)
    {
      if (engine) engine->stop();
      continue;
    }
    if (!engine)
    {
      const auto threads{std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 8)};
      engine = std::make_unique<bridge::engine>(threads, hash_megabytes, maximum_lines);
    }
    // Lines are only shown once all of them are known, as they could otherwise contradict each other.
    const auto line_count{std::min(legal_moves(*fen).size(), static_cast<std::size_t>(maximum_lines))};
    engine->start(*fen, maximum_depth,
                  [this, position = *fen, line_count, lines = std::vector<bridge::report>{}](
                    const bridge::report &report) mutable
                  {
                    if (report.rank == 1) lines.clear();
                    if (static_cast<std::size_t>(report.rank) != lines.size() + 1) return;
                    lines.push_back(report);
                    if (lines.size() < line_count) return;
                    {
                      const std::scoped_lock lock{mutex};
                      if (wanted != position) return;
                      current = result{position, lines};
                    }
                    on_change();
                  });
  }
}
