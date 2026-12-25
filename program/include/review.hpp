#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "position.hpp"

// Judges the moves of a game by how much they changed the evaluation, with the same formulas as Lichess.
namespace review
{
  struct evaluation
  {
    // From the perspective of white. For a mate, only the sign matters.
    int score{};
    bool is_mate{};
    // In UCI notation, and empty if the game is over.
    std::string best_move{};
  };

  enum class judgement { good, inaccuracy, mistake, blunder };
  enum class phase { opening, middlegame, endgame };

  struct player_summary
  {
    int inaccuracies{};
    int mistakes{};
    int blunders{};
    // These are missing if the player has not made any moves, in that phase for the latter.
    std::optional<int> centipawn_loss{};
    std::optional<double> accuracy{};
    std::array<std::optional<double>, 3> phase_accuracies{};
  };

  struct summary
  {
    // One for the move that led to each position, so the first means nothing.
    std::vector<judgement> judgements{};
    player_summary white{};
    player_summary black{};
  };

  // Needs an evaluation for every position.
  summary summarise(const std::vector<position> &positions, const std::vector<evaluation> &evaluations);
}
