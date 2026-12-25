#include "reviewer.hpp"

#include <algorithm>
#include <chrono>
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
#include "review.hpp"

namespace
{
  constexpr int hash_megabytes{128};
}

bool reviewer::status::covers_start_of(const std::vector<position> &others) const
{
  return positions && positions->size() <= others.size() && positions->front().fen == others.front().fen &&
         std::equal(positions->begin(), positions->end(), others.begin(),
                    [](const position &first, const position &second) { return first.uci == second.uci; });
}

reviewer::reviewer(std::function<void()> on_change_callback) : on_change{std::move(on_change_callback)}
{
  worker = std::thread{[this] { work(); }};
}

reviewer::~reviewer()
{
  {
    const std::scoped_lock lock{mutex};
    stopping = true;
  }
  wake.notify_one();
  worker.join();
}

void reviewer::start(const std::vector<position> &positions, const std::chrono::milliseconds time)
{
  status next{};
  next.positions = std::make_shared<const std::vector<position>>(positions);
  next.time = time;
  replace(std::move(next));
}

void reviewer::cancel() { replace({}); }

reviewer::status reviewer::snapshot() const
{
  const std::scoped_lock lock{mutex};
  return current;
}

void reviewer::replace(status next)
{
  {
    const std::scoped_lock lock{mutex};
    current = std::move(next);
    changed = true;
  }
  wake.notify_one();
}

void reviewer::work()
{
  while (true)
  {
    std::shared_ptr<const std::vector<position>> positions{};
    std::chrono::milliseconds time{};
    {
      std::unique_lock lock{mutex};
      wake.wait(lock, [this] { return changed || stopping; });
      if (stopping) return;
      changed = false;
      positions = current.positions;
      time = current.time;
    }
    if (!positions) continue;
    const auto evaluations{evaluate(*positions, time)};
    const auto summary{
      evaluations ? std::make_shared<const review::summary>(review::summarise(*positions, *evaluations)) : nullptr};
    {
      const std::scoped_lock lock{mutex};
      if (stopping) return;
      if (changed) continue;
      current.summary = summary;
      current.has_failed = !summary;
    }
    on_change();
  }
}

std::optional<std::vector<review::evaluation>> reviewer::evaluate(const std::vector<position> &positions,
                                                                    const std::chrono::milliseconds time)
{
  // The callbacks use these, so they have to outlive the engine.
  bridge::report latest{};
  bool is_done{};
  const auto threads{std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 8)};
  bridge::engine engine{threads, hash_megabytes, 1};

  const auto ending{find_ending(positions)};
  std::vector<review::evaluation> evaluations{};
  std::vector<std::string> moves{};
  for (std::size_t index{}; index < positions.size(); ++index)
  {
    if (index > 0) moves.push_back(positions.at(index).uci);
    const auto is_last{index + 1 == positions.size()};
    const auto is_white{positions.at(index).fen.find(" w ") != std::string::npos};
    if (is_last && ending)
      // Whoever is to move has been mated.
      evaluations.push_back(*ending == "mate" ? review::evaluation{is_white ? -1 : 1, true, {}} : review::evaluation{});
    else
    {
      // The previous search might not have ended completely, but it no longer calls anything after its move.
      latest = {};
      is_done = false;
      const auto has_started{engine.evaluate(
        positions.front().fen, moves, time,
        [this, &latest](const bridge::report &report)
        {
          const std::scoped_lock lock{mutex};
          latest = report;
        },
        [this, &is_done]
        {
          {
            const std::scoped_lock lock{mutex};
            is_done = true;
          }
          wake.notify_one();
        })};
      if (!has_started) return {};
      std::unique_lock lock{mutex};
      wake.wait(lock, [this, &is_done] { return is_done || changed || stopping; });
      // The engine stops by itself when it is destroyed, which must not happen with the mutex held.
      if (changed || stopping) return {};
      evaluations.push_back({is_white ? latest.score : -latest.score, latest.is_mate,
                             latest.line.substr(0, latest.line.find(' '))});
    }
    {
      const std::scoped_lock lock{mutex};
      if (changed || stopping) return {};
      current.evaluated = index + 1;
    }
    on_change();
  }
  return evaluations;
}
