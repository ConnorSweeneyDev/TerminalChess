#include "practice_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "bridge.hpp"

namespace
{
  constexpr int hash_megabytes{64};
  // Weaker engines decide long before this, but an instant reply would feel unnatural.
  constexpr std::chrono::milliseconds thinking_time{1000};
}

practice_engine::practice_engine(std::function<void()> on_change_callback) : on_change{std::move(on_change_callback)}
{
  worker = std::thread{[this] { work(); }};
}

practice_engine::~practice_engine()
{
  {
    const std::scoped_lock lock{mutex};
    stopping = true;
  }
  wake.notify_one();
  worker.join();
}

void practice_engine::think(const request &next) { replace(next); }

void practice_engine::cancel() { replace({}); }

std::optional<std::string> practice_engine::take_move()
{
  const std::scoped_lock lock{mutex};
  return std::exchange(found, {});
}

void practice_engine::replace(const std::optional<request> &next)
{
  {
    const std::scoped_lock lock{mutex};
    wanted = next;
    ++request_number;
    found.reset();
    changed = true;
  }
  wake.notify_one();
}

void practice_engine::work()
{
  std::unique_ptr<bridge::engine> engine{};
  while (true)
  {
    std::optional<request> next{};
    std::uint64_t number{};
    {
      std::unique_lock lock{mutex};
      wake.wait(lock, [this] { return changed || stopping; });
      if (stopping) return;
      changed = false;
      next = wanted;
      number = request_number;
    }

    // The mutex must not be held here, since stopping waits for callbacks that take it.
    if (!next)
    {
      if (engine) engine->stop();
      continue;
    }
    if (!engine)
    {
      const auto threads{std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 4, 1, 4)};
      engine = std::make_unique<bridge::engine>(threads, hash_megabytes, 1);
    }
    engine->choose_move(next->initial_fen, next->moves, next->elo, thinking_time,
                        [this, number](const std::string &move)
                        {
                          {
                            const std::scoped_lock lock{mutex};
                            if (number != request_number) return;
                            found = move;
                          }
                          on_change();
                        });
  }
}
