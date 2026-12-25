#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "position.hpp"
#include "review.hpp"

// Goes through a whole game with a Stockfish of its own, which is only loaded while there is something to do.
class reviewer
{
public:
  struct status
  {
    // The game that was asked for, or nothing.
    std::shared_ptr<const std::vector<position>> positions{};
    // How long to spend on each of them.
    std::chrono::milliseconds time{};
    std::size_t evaluated{};
    // Set once every position has been evaluated.
    std::shared_ptr<const review::summary> summary{};
    bool has_failed{};

    bool is_running() const { return positions && !summary && !has_failed; }
    // Whether this is about these moves, or at least about the first of them.
    bool covers_start_of(const std::vector<position> &others) const;
    bool covers(const std::vector<position> &others) const
    { return covers_start_of(others) && positions->size() == others.size(); }
  };

  explicit reviewer(std::function<void()> on_change_callback);
  ~reviewer();
  reviewer(const reviewer &) = delete;
  reviewer &operator=(const reviewer &) = delete;
  reviewer(reviewer &&) = delete;
  reviewer &operator=(reviewer &&) = delete;

  // Replaces whatever was there before.
  void start(const std::vector<position> &positions, const std::chrono::milliseconds time);
  void cancel();
  status snapshot() const;

private:
  void replace(status next);
  void work();
  // Returns nothing if it was interrupted or failed.
  std::optional<std::vector<review::evaluation>> evaluate(const std::vector<position> &positions,
                                                          const std::chrono::milliseconds time);

  std::function<void()> on_change{};
  mutable std::mutex mutex{};
  std::condition_variable wake{};
  status current{};
  bool changed{};
  bool stopping{};
  std::thread worker{};
};
