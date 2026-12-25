#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Plays against the user with a Stockfish of its own, so that its strength does not affect the analysis. Like there, it
// runs on its own thread and is only loaded on first use.
class practice_engine
{
public:
  struct request
  {
    std::string initial_fen{};
    // In UCI notation, and needed in full to recognise repetitions.
    std::vector<std::string> moves{};
    // Full strength without one.
    std::optional<int> elo{};
  };

  explicit practice_engine(std::function<void()> on_change_callback);
  ~practice_engine();
  practice_engine(const practice_engine &) = delete;
  practice_engine &operator=(const practice_engine &) = delete;
  practice_engine(practice_engine &&) = delete;
  practice_engine &operator=(practice_engine &&) = delete;

  // Replaces whatever it was thinking about.
  void think(const request &next);
  void cancel();
  // The move for the last request in UCI notation, once.
  std::optional<std::string> take_move();

private:
  void work();
  void replace(const std::optional<request> &next);

  std::function<void()> on_change{};
  std::mutex mutex{};
  std::condition_variable wake{};
  std::optional<request> wanted{};
  // Tells moves for the last request from those for earlier ones.
  std::uint64_t request_number{};
  std::optional<std::string> found{};
  bool changed{};
  bool stopping{};
  std::thread worker{};
};
