#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The only interface between the program and Stockfish; Stockfish's own headers must not leak out of bridge.cpp.
namespace bridge
{
  // The strengths that Stockfish can imitate, which are anything in between.
  constexpr int lowest_elo{1320};
  constexpr int highest_elo{3190};

  // One of the best lines of a position.
  struct report
  {
    // The place of the line, where 1 is the best. Each update of the search reports every line in order.
    int rank{};
    int depth{};
    // Centipawns, or the signed number of moves until mate, from the perspective of the side to move.
    int score{};
    bool is_mate{};
    std::uint64_t nodes_per_second{};
    // Space separated moves in UCI notation.
    std::string line{};
  };

  class engine
  {
  public:
    engine(const int threads, const int hash_megabytes, const int line_count);
    ~engine();
    engine(const engine &) = delete;
    engine &operator=(const engine &) = delete;
    engine(engine &&) = delete;
    engine &operator=(engine &&) = delete;

    // Stops any current search and starts a new one. The callback runs on a Stockfish thread.
    bool start(const std::string &fen, const int depth, std::function<void(const report &)> on_report);
    // Stops any current search, and picks a move like a player with a certain Elo would, or the best one without it. The
    // callback runs on a Stockfish thread, and is also called when this is stopped early.
    bool choose_move(const std::string &initial_fen, const std::vector<std::string> &moves,
                     const std::optional<int> &elo, const std::chrono::milliseconds time,
                     std::function<void(const std::string &)> on_move);
    // Stops any current search, and evaluates the position after some moves for a certain time. Both callbacks run on
    // a Stockfish thread, and the last one is also called when this is stopped early.
    bool evaluate(const std::string &initial_fen, const std::vector<std::string> &moves,
                  const std::chrono::milliseconds time, std::function<void(const report &)> on_report,
                  std::function<void()> on_end);
    // Blocks until the current search has ended, after which its callback will not be called again.
    void stop();

  private:
    struct implementation;
    std::unique_ptr<implementation> state;
  };
}
