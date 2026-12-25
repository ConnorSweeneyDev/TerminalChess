#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

struct position
{
  std::string fen{};
  // The move that led to this position, which is empty for the first.
  std::string san{};
  std::string uci{};
};

struct board_view
{
  // Piece letters as in FEN with a1 first and h8 last; empty squares are spaces.
  std::array<char, 64> pieces{};
  bool white_to_move{true};
  bool has_legal_moves{true};
};

// Only variants that follow the standard rules can be shown and analysed.
bool is_supported_variant(const std::string &variant);
// Plays moves in SAN from a position (empty for the usual one), stopping early if one of them is invalid.
std::vector<position> replay(const std::string &initial_fen, const std::vector<std::string> &moves);
// As above, for moves in UCI notation.
std::vector<position> replay_uci(const std::string &initial_fen, const std::vector<std::string> &moves);
// How a game has ended by the rules, named like the status of a Lichess game, or nothing if it goes on. The player to move
// has lost if it is "mate", and it is a draw otherwise.
std::optional<std::string> find_ending(const std::vector<position> &positions);
std::vector<position> legal_moves(const std::string &fen);
board_view view(const std::string &fen);
// Converts space separated UCI moves to numbered SAN.
std::string format_line(const std::string &fen, const std::string &line, const std::size_t maximum_moves);
