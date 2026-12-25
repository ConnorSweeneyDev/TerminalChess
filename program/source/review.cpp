#include "review.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

#include "position.hpp"

namespace
{
  constexpr int score_limit{1000};

  // Mates count as much as the largest score.
  int limited_score(const review::evaluation &evaluation)
  {
    if (evaluation.is_mate) return evaluation.score > 0 ? score_limit : -score_limit;
    return std::clamp(evaluation.score, -score_limit, score_limit);
  }

  // From 0 to 100.
  double winning_chances(const int score) { return 100.0 / (1.0 + std::exp(-0.00368208 * score)); }

  double move_accuracy(const double before, const double after)
  {
    if (after >= before) return 100.0;
    // The added point makes up for the evaluations not being exact.
    return std::clamp(103.1668100711649 * std::exp(-0.04354415386753951 * (before - after)) - 3.166924740191411 + 1.0,
                      0.0, 100.0);
  }

  review::judgement judge(const review::evaluation &before, const review::evaluation &after, const bool is_white)
  {
    using review::judgement;
    const auto sign{is_white ? 1 : -1};
    const auto had_mate{before.is_mate && before.score * sign > 0};
    const auto was_mated{before.is_mate && before.score * sign < 0};
    const auto has_mate{after.is_mate && after.score * sign > 0};
    const auto is_mated{after.is_mate && after.score * sign < 0};
    const auto old_score{limited_score(before) * sign};
    const auto new_score{limited_score(after) * sign};
    if (was_mated || has_mate) return judgement::good;
    // Allowing a mate matters less if the game was lost already, and so does missing one if it is still won.
    if (is_mated && !had_mate)
      return old_score < -999 ? judgement::inaccuracy : old_score < -700 ? judgement::mistake : judgement::blunder;
    if (had_mate)
      return new_score > 999 ? judgement::inaccuracy : new_score > 700 ? judgement::mistake : judgement::blunder;
    const auto loss{winning_chances(old_score) - winning_chances(new_score)};
    return loss >= 15.0   ? judgement::blunder
           : loss >= 10.0 ? judgement::mistake
           : loss >= 5.0  ? judgement::inaccuracy
                          : judgement::good;
  }

  // How much the pieces of both sides have met in a square of 2 by 2, where the lower of its rows goes from 1 to 7.
  int mixedness(const int row, const int white, const int black)
  {
    switch (white * 10 + black)
    {
      case 10: return 9 - row;
      case 20: return row > 2 ? row : 0;
      case 30:
      case 40: return row > 1 ? row + 2 : 0;
      case 1: return 1 + row;
      case 11: return 5 + std::abs(4 - row);
      case 21: return 3 + row;
      case 31: return 4 + row;
      case 2: return row < 6 ? 8 - row : 0;
      case 12: return 11 - row;
      case 22: return 7;
      case 3:
      case 4: return row < 7 ? 10 - row : 0;
      case 13: return 12 - row;
      default: return 0;
    }
  }

  // Phases never go back to an earlier one.
  review::phase find_phase(const std::string &fen, const review::phase previous)
  {
    using review::phase;
    if (previous == phase::endgame) return previous;
    const auto pieces{view(fen).pieces};
    const auto is_white{[](const char piece) { return std::isupper(static_cast<unsigned char>(piece)) != 0; }};
    const auto is_black{[](const char piece) { return std::islower(static_cast<unsigned char>(piece)) != 0; }};
    const auto officers{std::ranges::count_if(
      pieces, [](const char piece) { return std::string{"nbrqNBRQ"}.find(piece) != std::string::npos; })};
    if (officers <= 6) return phase::endgame;
    if (previous == phase::middlegame || officers <= 10) return phase::middlegame;
    // Pieces have left the back rank.
    if (std::count_if(pieces.begin(), pieces.begin() + 8, is_white) < 4 ||
        std::count_if(pieces.end() - 8, pieces.end(), is_black) < 4)
      return phase::middlegame;
    int total{};
    for (std::size_t row{}; row < 7; ++row)
      for (std::size_t column{}; column < 7; ++column)
      {
        const auto corner{row * 8 + column};
        const std::array square{pieces.at(corner), pieces.at(corner + 1), pieces.at(corner + 8), pieces.at(corner + 9)};
        total += mixedness(static_cast<int>(row) + 1, static_cast<int>(std::ranges::count_if(square, is_white)),
                           static_cast<int>(std::ranges::count_if(square, is_black)));
      }
    return total > 150 ? phase::middlegame : phase::opening;
  }

  double deviation(const std::vector<double> &values, const std::size_t first, const std::size_t count)
  {
    double mean{};
    for (auto index{first}; index < first + count; ++index) mean += values.at(index) / static_cast<double>(count);
    double variance{};
    for (auto index{first}; index < first + count; ++index)
      variance += (values.at(index) - mean) * (values.at(index) - mean) / static_cast<double>(count);
    return std::sqrt(variance);
  }

  // Collects the accuracy of moves, of which those in volatile parts of the game matter more.
  struct accumulator
  {
    double weighted{};
    double weights{};
    double inverses{};
    int count{};

    void add(const double accuracy, const double weight)
    {
      weighted += accuracy * weight;
      weights += weight;
      inverses += 1.0 / std::max(accuracy, 1.0);
      ++count;
    }
    // The harmonic mean is what makes single bad moves count.
    std::optional<double> result() const
    {
      if (count == 0) return {};
      return (weighted / weights + count / inverses) / 2.0;
    }
  };

  struct player_total
  {
    accumulator game{};
    std::array<accumulator, 3> phases{};
    int centipawns{};
  };
}

review::summary review::summarise(const std::vector<position> &positions, const std::vector<evaluation> &evaluations)
{
  summary result{};
  result.judgements.resize(positions.size(), judgement::good);
  if (positions.size() < 2 || evaluations.size() != positions.size()) return result;

  std::vector<double> chances{};
  for (const auto &evaluation : evaluations) chances.push_back(winning_chances(limited_score(evaluation)));
  const auto window{
    std::min(std::clamp<std::size_t>((positions.size() - 1) / 10, 2, 8), positions.size())};

  player_total white{};
  player_total black{};
  auto current_phase{phase::opening};
  for (std::size_t index{1}; index < positions.size(); ++index)
  {
    const auto &before{evaluations.at(index - 1)};
    const auto &after{evaluations.at(index)};
    const auto is_white{positions.at(index - 1).fen.find(" w ") != std::string::npos};
    auto &total{is_white ? white : black};
    auto &player{is_white ? result.white : result.black};

    // The window ends with the position after the move, except for the first few, which share the first window.
    const auto first{index + 1 < window ? 0 : index + 1 - window};
    const auto weight{std::clamp(deviation(chances, first, window), 0.5, 12.0)};
    const auto old_chances{is_white ? chances.at(index - 1) : 100.0 - chances.at(index - 1)};
    const auto new_chances{is_white ? chances.at(index) : 100.0 - chances.at(index)};
    const auto accuracy{move_accuracy(old_chances, new_chances)};
    current_phase = find_phase(positions.at(index - 1).fen, current_phase);
    total.game.add(accuracy, weight);
    total.phases.at(static_cast<std::size_t>(current_phase)).add(accuracy, weight);
    total.centipawns += std::max((limited_score(before) - limited_score(after)) * (is_white ? 1 : -1), 0);

    // The best move cannot be wrong, even if looking further ahead made the evaluation worse.
    if (positions.at(index).uci == before.best_move) continue;
    const auto verdict{judge(before, after, is_white)};
    result.judgements.at(index) = verdict;
    if (verdict == judgement::inaccuracy) ++player.inaccuracies;
    if (verdict == judgement::mistake) ++player.mistakes;
    if (verdict == judgement::blunder) ++player.blunders;
  }

  const auto finish{[](const player_total &total, player_summary &player)
                    {
                      player.accuracy = total.game.result();
                      if (total.game.count > 0)
                        player.centipawn_loss =
                          static_cast<int>(std::lround(static_cast<double>(total.centipawns) / total.game.count));
                      for (std::size_t index{}; index < total.phases.size(); ++index)
                        player.phase_accuracies.at(index) = total.phases.at(index).result();
                    }};
  finish(white, result.white);
  finish(black, result.black);
  return result;
}
