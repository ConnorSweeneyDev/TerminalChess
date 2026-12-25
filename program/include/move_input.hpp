#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "position.hpp"

// Turns typed characters into moves, choosing one as soon as only a single legal move could still be meant.
//
// Moves are typed in SAN, with some freedom: captures do not need an x, promotions do not need an =, checks do not need
// a +, and castling can be typed with zeros or without dashes. Pieces do need their capital, which is what tells a
// bishop from a pawn on the b-file.
class move_input
{
public:
  // Forgets the text if the position is different.
  void set_position(const std::string &fen);

  // Whether a character only finishes typing the move that was chosen last, in which case it has been dealt with.
  bool absorb(const char character);
  // Returns the chosen move once there is only one.
  std::optional<position> type(const char character);
  // Chooses the move that has been typed in full, even if longer moves start the same way.
  std::optional<position> confirm();
  void erase();
  void clear();

  const std::string &text() const { return typed; }
  const std::string &error() const { return message; }
  // The moves that the text could still become.
  std::vector<std::string> candidates() const;

private:
  std::string describe_problem() const;

  std::string fen{};
  std::vector<position> moves{};
  std::string typed{};
  std::string message{};

  // What was left to type of a move that was chosen early. Someone typing quickly will finish it anyway, and that must
  // not count towards the next move.
  std::vector<std::string> leftovers{};
  std::chrono::steady_clock::time_point last_typed{};
};
