#include "move_input.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "position.hpp"

namespace
{
  constexpr std::chrono::milliseconds leftover_time{1200};
  constexpr std::string_view decorations{"x=-+#"};

  bool is_castling(const char character) { return character == 'O' || character == 'o' || character == '0'; }

  // Removes everything optional from a move so that different spellings of it become equal.
  std::string normalize(const std::string &input)
  {
    std::string result{};
    for (const auto character : input)
      if (decorations.find(character) == std::string_view::npos)
        result += is_castling(character) ? 'O' : character;
    return result;
  }

  // The normalized spellings of a move.
  std::vector<std::string> spellings(const position &move, const bool is_verbose)
  {
    const auto text{normalize(move.san)};
    if (!is_verbose) return {text};
    // Players may name the origin of a piece even when it is not needed.
    if (std::string_view{"NBRQ"}.find(text.front()) == std::string_view::npos) return {};
    const auto from{move.uci.substr(0, 2)};
    const auto to{move.uci.substr(2, 2)};
    const std::string piece(1, text.front());
    return {piece + from.substr(0, 1) + to, piece + from.substr(1, 1) + to, piece + from + to};
  }

  struct match
  {
    const position *move{};
    bool is_complete{};
  };

  std::vector<match> find_matches(const std::vector<position> &moves, const std::string &typed)
  {
    const auto text{normalize(typed)};
    for (const auto is_verbose : {false, true})
    {
      std::vector<match> matches{};
      for (const auto &move : moves)
      {
        const auto has_decorations{std::ranges::all_of(
          typed, [&move](const char character)
          {
            return decorations.find(character) == std::string_view::npos ||
                   move.san.find(character) != std::string::npos;
          })};
        if (!has_decorations) continue;
        const auto options{spellings(move, is_verbose)};
        if (std::ranges::any_of(options, [&text](const auto &option) { return option.starts_with(text); }))
          matches.push_back({&move, std::ranges::find(options, text) != options.end()});
      }
      if (!matches.empty()) return matches;
    }
    return {};
  }
}

void move_input::set_position(const std::string &new_fen)
{
  if (fen == new_fen) return;
  fen = new_fen;
  moves = legal_moves(fen);
  typed.clear();
  message.clear();
}

bool move_input::absorb(const char character)
{
  const auto now{std::chrono::steady_clock::now()};
  const auto is_continuing{now - last_typed < leftover_time};
  last_typed = now;
  if (!is_continuing) leftovers.clear();
  if (leftovers.empty()) return false;
  if (decorations.find(character) != std::string_view::npos) return true;

  bool was_expected{};
  std::vector<std::string> remaining{};
  for (const auto &leftover : leftovers)
  {
    if (leftover.front() != (is_castling(character) ? 'O' : character)) continue;
    was_expected = true;
    if (leftover.size() > 1) remaining.push_back(leftover.substr(1));
  }
  leftovers = remaining;
  return was_expected;
}

std::optional<position> move_input::type(const char character)
{
  if (absorb(character)) return {};
  // No move starts with these, so they are most likely left over from the last one.
  if (typed.empty() && (decorations.find(character) != std::string_view::npos || (character >= '1' && character <= '9')))
    return {};
  message.clear();
  typed += character;
  const auto matches{find_matches(moves, typed)};
  if (matches.empty())
  {
    // The text is kept, since dropping only this character could turn the rest of it into a different move: Kd4 must not
    // become d4 because the king cannot move.
    message = describe_problem();
    return {};
  }
  if (matches.size() > 1) return {};

  const auto result{*matches.front().move};
  const auto normalized{normalize(typed)};
  for (const auto is_verbose : {false, true})
    for (const auto &spelling : spellings(result, is_verbose))
      if (spelling.starts_with(normalized) && spelling.size() > normalized.size())
        leftovers.push_back(spelling.substr(normalized.size()));
  typed.clear();
  return result;
}

std::optional<position> move_input::confirm()
{
  if (typed.empty()) return {};
  auto matches{find_matches(moves, typed)};
  std::erase_if(matches, [](const auto &match) { return !match.is_complete; });
  if (matches.size() != 1)
  {
    message = typed + " is not a complete move";
    return {};
  }
  typed.clear();
  message.clear();
  return *matches.front().move;
}

std::string move_input::describe_problem() const
{
  auto capitalized{typed};
  capitalized.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(capitalized.front())));
  if (capitalized != typed && !find_matches(moves, capitalized).empty()) return "Pieces need a capital, Esc clears";
  return "No such move, Esc clears";
}

void move_input::erase()
{
  if (!typed.empty()) typed.pop_back();
  message = typed.empty() || !find_matches(moves, typed).empty() ? "" : describe_problem();
  leftovers.clear();
}

void move_input::clear()
{
  typed.clear();
  message.clear();
  leftovers.clear();
}

std::vector<std::string> move_input::candidates() const
{
  std::vector<std::string> result{};
  if (typed.empty()) return result;
  for (const auto &match : find_matches(moves, typed)) result.push_back(match.move->san);
  std::ranges::sort(result);
  return result;
}
