#include "position.hpp"

#include <cstddef>
#include <exception>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <chess.hpp>

bool is_supported_variant(const std::string &variant) { return variant == "standard" || variant == "fromPosition"; }

namespace
{
  position advance(chess::Board &board, const chess::Move &move)
  {
    position result{};
    result.san = chess::uci::moveToSan(board, move);
    result.uci = chess::uci::moveToUci(move);
    board.makeMove(move);
    result.fen = board.getFen();
    return result;
  }

  template <typename parser>
  std::vector<position> replay_with(const std::string &initial_fen, const std::vector<std::string> &moves,
                                    const parser &parse)
  {
    chess::Board board{};
    if (!initial_fen.empty()) board.setFen(initial_fen);
    std::vector<position> positions{{board.getFen(), {}, {}}};
    try
    {
      for (const auto &text : moves)
      {
        const auto move{parse(board, text)};
        if (move == chess::Move::NO_MOVE) break;
        positions.push_back(advance(board, move));
      }
    }
    catch (const std::exception &)
    {
      // Show the part of the game that was understood.
    }
    return positions;
  }
}

std::vector<position> replay(const std::string &initial_fen, const std::vector<std::string> &moves)
{
  return replay_with(initial_fen, moves, [](const chess::Board &board, const std::string &text)
                     { return chess::uci::parseSan(board, text); });
}

std::vector<position> replay_uci(const std::string &initial_fen, const std::vector<std::string> &moves)
{
  return replay_with(initial_fen, moves, [](const chess::Board &board, const std::string &text)
                     { return chess::uci::uciToMove(board, text); });
}

std::optional<std::string> find_ending(const std::vector<position> &positions)
{
  // Repetitions depend on everything that came before.
  chess::Board board{positions.front().fen};
  for (std::size_t index{1}; index < positions.size(); ++index)
    board.makeMove(chess::uci::uciToMove(board, positions.at(index).uci));
  switch (board.isGameOver().first)
  {
    case chess::GameResultReason::CHECKMATE: return "mate";
    case chess::GameResultReason::STALEMATE: return "stalemate";
    case chess::GameResultReason::INSUFFICIENT_MATERIAL: return "insufficientMaterial";
    case chess::GameResultReason::FIFTY_MOVE_RULE: return "fiftyMoves";
    case chess::GameResultReason::THREEFOLD_REPETITION: return "repetition";
    default: return {};
  }
}

std::vector<position> legal_moves(const std::string &fen)
{
  const chess::Board board{fen};
  chess::Movelist moves{};
  chess::movegen::legalmoves(moves, board);
  std::vector<position> result{};
  for (const auto &move : moves)
  {
    auto next{board};
    result.push_back(advance(next, move));
  }
  return result;
}

board_view view(const std::string &fen)
{
  const chess::Board board{fen};
  board_view result{};
  for (int index{}; index < 64; ++index)
  {
    const auto piece{board.at(chess::Square{index})};
    result.pieces.at(static_cast<std::size_t>(index)) =
      piece == chess::Piece::NONE ? ' ' : static_cast<std::string>(piece).front();
  }
  result.white_to_move = board.sideToMove() == chess::Color::WHITE;
  chess::Movelist moves{};
  chess::movegen::legalmoves(moves, board);
  result.has_legal_moves = !moves.empty();
  return result;
}

std::string format_line(const std::string &fen, const std::string &line, const std::size_t maximum_moves)
{
  chess::Board board{fen};
  std::istringstream moves{line};
  std::string result{};
  std::string uci{};
  try
  {
    for (std::size_t count{}; count < maximum_moves && moves >> uci; ++count)
    {
      const auto move{chess::uci::uciToMove(board, uci)};
      const auto is_white{board.sideToMove() == chess::Color::WHITE};
      if (is_white || count == 0)
        result += std::to_string(board.fullMoveNumber()) + (is_white ? "." : "...") + " ";
      result += chess::uci::moveToSan(board, move) + " ";
      board.makeMove(move);
    }
  }
  catch (const std::exception &)
  {
    // Show the part of the line that was understood.
  }
  return result;
}
