#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "position.hpp"

// The moves of a game along with whatever is being tried out instead of them. Playing a different move than the one that
// follows starts a branch, which leaves everything it deviates from alone, and going back to before a branch forgets it.
class history
{
public:
  struct line
  {
    // How many moves come before the first position. The main line begins with the initial position, which has no move.
    std::size_t first{};
    std::vector<position> positions{};

    std::size_t last() const { return first + positions.size() - 1; }
  };

  history() { reset(replay({}, {})); }

  // Replaces everything, and goes to the last position.
  void reset(std::vector<position> positions);
  // Makes moves that follow the end of the main line start a branch as well.
  void seal() { is_sealed = true; }

  void play(const position &move);
  void go_to(const std::size_t index);
  void go_back() { go_to(cursor == 0 ? 0 : cursor - 1); }
  void go_forward() { go_to(cursor + 1); }
  void go_to_start() { go_to(0); }
  // The end of the branch if there is one.
  void go_to_end() { go_to(lines.back().last()); }

  const position &current() const;
  std::size_t index() const { return cursor; }
  bool is_at_end() const { return cursor == lines.back().last(); }
  // The main line, followed by the branches that lead to the current position. Each starts from the line before it.
  const std::vector<line> &all_lines() const { return lines; }

private:
  std::vector<line> lines{};
  // Always within the last line.
  std::size_t cursor{};
  bool is_sealed{};
};
