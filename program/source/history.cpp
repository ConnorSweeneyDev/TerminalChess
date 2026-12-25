#include "history.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

#include "position.hpp"

void history::reset(std::vector<position> positions)
{
  lines.clear();
  lines.push_back({0, std::move(positions)});
  cursor = lines.back().last();
  is_sealed = false;
}

void history::play(const position &move)
{
  auto &line{lines.back()};
  const auto next{cursor + 1};
  if (cursor < line.last())
  {
    if (line.positions.at(next - line.first).uci != move.uci) lines.push_back({next, {move}});
  }
  else if (lines.size() == 1 && is_sealed)
    lines.push_back({next, {move}});
  else
    line.positions.push_back(move);
  cursor = next;
}

void history::go_to(const std::size_t index)
{
  cursor = std::min(index, lines.back().last());
  while (cursor < lines.back().first) lines.pop_back();
}

const position &history::current() const { return lines.back().positions.at(cursor - lines.back().first); }
