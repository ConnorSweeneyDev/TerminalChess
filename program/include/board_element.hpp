#pragma once

#include <array>

#include <ftxui/dom/elements.hpp>

#include "review.hpp"

struct board_options
{
  // As in board_view.
  std::array<char, 64> pieces{};
  // The squares of the last move, or -1.
  int from{-1};
  int to{-1};
  // How good the last move was, which decides the colour of its squares.
  review::judgement judgement{review::judgement::good};
  bool is_flipped{};
  // The height of a square in rows; its width is twice that, or three columns for the smallest size of one row.
  int square_rows{1};
};

// Pieces are drawn with block characters instead of the chess symbols of the font, because terminals draw some of those
// symbols as coloured emoji.
ftxui::Element board_element(const board_options &options);
// Squares smaller than this only have room for letters.
constexpr int smallest_drawn_square{3};
