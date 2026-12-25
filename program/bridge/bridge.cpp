#include "bridge.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "attacks.h"
#include "engine.h"
#include "misc.h"
#include "position.h"
#include "score.h"
#include "search.h"

namespace bridge
{
  static_assert(lowest_elo == Stockfish::Search::Skill::LowestElo);
  static_assert(highest_elo == Stockfish::Search::Skill::HighestElo);

  struct engine::implementation
  {
    Stockfish::Engine stockfish{};
    std::function<void(const report &)> on_report{};
    std::function<void(const std::string &)> on_move{};

    void set_option(const std::string &name, const std::string &value)
    {
      std::istringstream option{"name " + name + " value " + value};
      stockfish.get_options().setoption(option);
    }
  };

  engine::engine(const int threads, const int hash_megabytes, const int line_count)
  {
    static std::once_flag initialized{};
    std::call_once(initialized,
                   []
                   {
                     Stockfish::Attacks::init();
                     Stockfish::Position::init();
                   });

    state = std::make_unique<implementation>();
    auto &stockfish{state->stockfish};
    stockfish.set_on_verify_network([](std::string_view) {});
    stockfish.set_on_update_no_moves([](const auto &) {});
    stockfish.set_on_iter([](const auto &) {});
    stockfish.set_on_bestmove(
      [this](const std::string_view move, std::string_view)
      {
        if (state->on_move) state->on_move(std::string{move});
      });
    stockfish.set_on_start([] {});
    stockfish.set_on_update_full(
      [this](const Stockfish::Engine::InfoFull &info)
      {
        // Aspiration window failures report a bound rather than a real score.
        if (!info.bound.empty() || !state->on_report) return;
        report result{};
        result.rank = static_cast<int>(info.multiPV);
        result.depth = info.depth;
        result.nodes_per_second = info.nps;
        result.line = std::string{info.pv};
        using Stockfish::Score;
        if (info.score.is<Score::Mate>())
        {
          const auto plies{info.score.get<Score::Mate>().plies};
          result.is_mate = true;
          result.score = (plies > 0 ? plies + 1 : plies) / 2;
        }
        else if (info.score.is<Score::Tablebase>())
          result.score = info.score.get<Score::Tablebase>().win ? 20000 : -20000;
        else
          result.score = info.score.get<Score::InternalUnits>().value;
        state->on_report(result);
      });

    state->set_option("Threads", std::to_string(threads));
    state->set_option("Hash", std::to_string(hash_megabytes));
    state->set_option("MultiPV", std::to_string(line_count));
  }

  engine::~engine() { stop(); }

  bool engine::start(const std::string &fen, const int depth, std::function<void(const report &)> on_report)
  {
    stop();
    state->on_report = std::move(on_report);
    state->on_move = {};
    if (state->stockfish.set_position(fen, {}).has_value()) return false;
    Stockfish::Search::LimitsType limits{};
    limits.startTime = Stockfish::now();
    limits.depth = depth;
    state->stockfish.go(limits);
    return true;
  }

  bool engine::choose_move(const std::string &initial_fen, const std::vector<std::string> &moves,
                           const std::optional<int> &elo, const std::chrono::milliseconds time,
                           std::function<void(const std::string &)> on_move)
  {
    stop();
    state->on_report = {};
    state->on_move = std::move(on_move);
    state->set_option("UCI_LimitStrength", elo ? "true" : "false");
    if (elo) state->set_option("UCI_Elo", std::to_string(*elo));
    if (state->stockfish.set_position(initial_fen, moves).has_value()) return false;
    Stockfish::Search::LimitsType limits{};
    limits.startTime = Stockfish::now();
    limits.movetime = time.count();
    state->stockfish.go(limits);
    return true;
  }

  bool engine::evaluate(const std::string &initial_fen, const std::vector<std::string> &moves,
                        const std::chrono::milliseconds time,
                        std::function<void(const report &)> on_report, std::function<void()> on_end)
  {
    stop();
    state->on_report = std::move(on_report);
    state->on_move = [end = std::move(on_end)](const std::string &) { end(); };
    if (state->stockfish.set_position(initial_fen, moves).has_value()) return false;
    Stockfish::Search::LimitsType limits{};
    limits.startTime = Stockfish::now();
    limits.movetime = time.count();
    state->stockfish.go(limits);
    return true;
  }

  void engine::stop()
  {
    state->stockfish.stop();
    state->stockfish.wait_for_search_finished();
  }
}
