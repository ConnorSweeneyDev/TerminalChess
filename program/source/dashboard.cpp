#include "dashboard.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>

#include "access_token.hpp"
#include "analyzer.hpp"
#include "board_element.hpp"
#include "bridge.hpp"
#include "frame_output.hpp"
#include "history.hpp"
#include "lichess.hpp"
#include "move_input.hpp"
#include "position.hpp"
#include "practice_engine.hpp"
#include "qr_code.hpp"
#include "review.hpp"
#include "reviewer.hpp"
#include "session.hpp"
#include "terminal.hpp"

namespace
{
  using namespace ftxui;
  using clock = std::chrono::steady_clock;

  constexpr int largest_square{12};
  // Just enough for a row of moves.
  constexpr int smallest_sidebar{28};
  constexpr int largest_sidebar{46};
  constexpr int sidebar_gap{3};
  constexpr int card_padding{2};
  // The players, the status and the controls.
  constexpr int rows_around_board{4};
  constexpr std::chrono::milliseconds tick_interval{100};
  constexpr std::chrono::seconds confirmation_time{3};
  constexpr std::chrono::milliseconds refusal_time{700};
  constexpr std::chrono::seconds refresh_interval{60};
  // Replies in puzzles are known in advance, but would be hard to follow if they were instant.
  constexpr std::chrono::milliseconds reply_delay{400};
  // How long a new message is shown for outside of the chat.
  constexpr std::chrono::seconds talk_notice_time{8};
  constexpr std::size_t longest_message{140};
  // How long the analysis of a game can spend on each move, in steps of 10 seconds from there on.
  constexpr auto review_times{[]
                              {
                                using std::chrono::milliseconds;
                                std::array<milliseconds, 36> times{milliseconds{250},  milliseconds{500},
                                                                   milliseconds{1000}, milliseconds{2000},
                                                                   milliseconds{3000}, milliseconds{5000}};
                                for (std::size_t index{6}; index < times.size(); ++index)
                                  times.at(index) = std::chrono::seconds{10} * (index - 5);
                                return times;
                              }()};
  // How close to the end of the list the selection can get before older games are fetched.
  constexpr std::size_t load_margin{25};

  // Everything is told apart by its background instead of by borders.
  Color card_color() { return Color::RGB(28, 28, 28); }
  Color panel_color() { return Color::RGB(38, 38, 38); }
  Color selection_color() { return Color::RGB(66, 66, 66); }
  // A brighter version of the squares of the last move.
  Color accent_color() { return Color::RGB(120, 180, 225); }
  Color text_color() { return Color::RGB(214, 214, 214); }
  Color faint_color() { return Color::RGB(128, 128, 128); }
  Color win_color() { return Color::RGB(130, 180, 120); }
  Color loss_color() { return Color::RGB(210, 110, 100); }
  // Brighter versions of the squares of such moves.
  Color inaccuracy_color() { return Color::RGB(246, 232, 60); }
  Color mistake_color() { return Color::RGB(236, 134, 52); }
  Color blunder_color() { return Color::RGB(226, 72, 78); }

  Element faint(const std::string &content) { return text(content) | color(faint_color()); }

  // Redraws the screen regularly while a clock is running.
  class ticker
  {
  public:
    explicit ticker(std::function<void()> on_tick)
    {
      worker = std::thread{[this, tick = std::move(on_tick)]
                           {
                             std::unique_lock lock{mutex};
                             while (!stopping)
                             {
                               wake.wait(lock, [this] { return stopping || is_enabled; });
                               if (wake.wait_for(lock, tick_interval, [this] { return stopping; })) return;
                               tick();
                             }
                           }};
    }
    ~ticker()
    {
      {
        const std::scoped_lock lock{mutex};
        stopping = true;
      }
      wake.notify_one();
      worker.join();
    }
    ticker(const ticker &) = delete;
    ticker &operator=(const ticker &) = delete;
    ticker(ticker &&) = delete;
    ticker &operator=(ticker &&) = delete;

    void enable(const bool value)
    {
      {
        const std::scoped_lock lock{mutex};
        is_enabled = value;
      }
      wake.notify_one();
    }

  private:
    std::mutex mutex{};
    std::condition_variable wake{};
    bool is_enabled{};
    bool stopping{};
    std::thread worker{};
  };

  std::string format_age(const std::int64_t created_at)
  {
    const auto now{
      std::chrono::duration_cast<std::chrono::minutes>(std::chrono::system_clock::now().time_since_epoch()).count()};
    const auto minutes{std::max<std::int64_t>(now - created_at / 60000, 0)};
    if (minutes < 60) return std::format("{}m", minutes);
    if (minutes < 60 * 24) return std::format("{}h", minutes / 60);
    if (minutes < 60 * 24 * 365) return std::format("{}d", minutes / (60 * 24));
    return std::format("{}y", minutes / (60 * 24 * 365));
  }

  std::string format_player(const lichess::player &player)
  { return player.rating > 0 ? std::format("{} ({})", player.name, player.rating) : player.name; }

  std::string format_clock(const std::int64_t milliseconds)
  {
    const auto remaining{std::max<std::int64_t>(milliseconds, 0)};
    const auto seconds{remaining / 1000};
    if (seconds < 10) return std::format("0:0{}.{}", seconds, remaining % 1000 / 100);
    if (seconds < 3600) return std::format("{}:{:02}", seconds / 60, seconds % 60);
    return std::format("{}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60);
  }

  std::string format_duration(const std::chrono::seconds duration)
  {
    const auto seconds{duration.count()};
    if (seconds < 60) return std::format("{}s", seconds);
    if (seconds < 3600) return std::format("{}m {:02}s", seconds / 60, seconds % 60);
    return std::format("{}h {:02}m", seconds / 3600, seconds / 60 % 60);
  }

  // Reads minutes and seconds of increment from text such as 10+5 or 10.
  std::optional<std::pair<int, int>> parse_time_control(const std::string &text)
  {
    const auto split{text.find('+')};
    const auto parse{[](const std::string &part) -> std::optional<int>
                     {
                       const auto is_number{!part.empty() && part.size() <= 3 &&
                                            part.find_first_not_of("0123456789") == std::string::npos};
                       return is_number ? std::optional{std::stoi(part)} : std::nullopt;
                     }};
    const auto minutes{parse(text.substr(0, split))};
    const auto increment{split == std::string::npos ? std::optional{0} : parse(text.substr(split + 1))};
    if (!minutes || !increment || *minutes > 180 || *increment > 180) return {};
    return std::pair{*minutes, *increment};
  }

  // The time control and mode of the most recent game, leaving out any that could not be played from here.
  lichess::seek find_last_played(const std::vector<lichess::game> &games)
  {
    // Games go from newest to oldest.
    const auto last{std::ranges::find_if(games,
                                         [](const auto &game)
                                         {
                                           return game.variant == "standard" && game.limit && *game.limit % 60 == 0 &&
                                                  *game.limit + game.increment * 40 >= 180;
                                         })};
    if (last == games.end()) return {600, 5, true};
    return {*last->limit, last->increment, last->is_rated};
  }

  // Stockfish can imitate anything in between as well, but choosing from every number would take forever. The last one is
  // its full strength.
  constexpr std::array<std::optional<int>, 21> practice_elos{
    bridge::lowest_elo, 1400, 1500, 1600, 1700, 1800, 1900, 2000, 2100, 2200, 2300,
    2400, 2500, 2600, 2700, 2800, 2900, 3000, 3100, bridge::highest_elo, {}};

  struct invite_link
  {
    std::string id{};
    // Some links decide which side the player who opens them gets.
    std::string color{};
  };

  // Finds the invite in a link such as https://lichess.org/game/XEGK1xcK?color=white, or in only its ID.
  std::optional<invite_link> parse_invite(const std::string &input)
  {
    constexpr std::string_view host{"lichess.org/"};
    constexpr std::size_t id_size{8};
    const auto start{input.find(host)};
    const auto path{start == std::string::npos ? input : input.substr(start + host.size())};
    invite_link result{};
    for (const auto *const side : {"white", "black"})
      if (path.find(side) != std::string::npos) result.color = side;

    std::istringstream segments{path.substr(0, path.find_first_of("?#"))};
    for (std::string segment{}; std::getline(segments, segment, '/');)
    {
      const auto is_id{segment.size() >= id_size && segment != "challenge" &&
                       std::ranges::all_of(segment, [](const unsigned char character)
                                           { return std::isalnum(character) != 0; })};
      if (!is_id) continue;
      // The links that players have to their own side of a game are longer.
      if (start == std::string::npos && segment.size() != id_size) return {};
      result.id = segment.substr(0, id_size);
      return result;
    }
    return {};
  }

  struct reusable_link
  {
    std::string username{};
    // As in the form, or empty if the link leaves it open.
    std::string time{};
    std::optional<bool> is_rated{};
    // What the player who opens the link gets, or empty for either.
    std::string color{};
    // Whether it asks for something that cannot be played here.
    bool is_unsupported{};
  };

  // Reads links such as the one below.
  std::optional<reusable_link> parse_reusable_link(const std::string &input)
  {
    constexpr std::string_view host{"lichess.org/?"};
    const auto start{input.find(host)};
    if (start == std::string::npos) return {};
    const auto query{input.substr(start + host.size())};
    reusable_link result{};
    std::string minutes{};
    std::string increment{"0"};
    std::istringstream parameters{query.substr(0, query.find('#'))};
    for (std::string parameter{}; std::getline(parameters, parameter, '&');)
    {
      const auto split{parameter.find('=')};
      if (split == std::string::npos) continue;
      const auto key{parameter.substr(0, split)};
      const auto value{parameter.substr(split + 1)};
      if (key == "user")
        result.username = value;
      else if (key == "minutesPerSide")
        // Lichess can write whole minutes as 10.0.
        minutes = value.ends_with(".0") ? value.substr(0, value.size() - 2) : value;
      else if (key == "increment")
        increment = value;
      else if (key == "gameMode" && (value == "rated" || value == "casual"))
        result.is_rated = value == "rated";
      else if (key == "color" && (value == "white" || value == "black"))
        result.color = value;
      else if (key == "days" || key == "fen" || (key == "time" && value != "realTime") ||
               (key == "variant" && value != "standard"))
        result.is_unsupported = true;
    }
    const auto is_username{result.username.size() >= 2 && result.username.size() <= 30 &&
                           std::ranges::all_of(result.username, [](const unsigned char character)
                                               { return std::isalnum(character) != 0 || character == '_' ||
                                                        character == '-'; })};
    if (!is_username) return {};
    if (!minutes.empty()) result.time = minutes + "+" + increment;
    if (!result.time.empty() && !parse_time_control(result.time)) result.is_unsupported = true;
    return result;
  }

  std::string lower(std::string name)
  {
    std::ranges::transform(name, name.begin(), [](const unsigned char character)
                           { return static_cast<char>(std::tolower(character)); });
    return name;
  }

  // The permanent link of Lichess with which anyone can challenge a user to a game.
  std::string make_reusable_link(const std::string &username, const lichess::seek &options)
  {
    return std::format("https://lichess.org/?user={}&variant=standard&gameMode={}&minutesPerSide={}&increment={}#friend",
                       lower(username), options.is_rated ? "rated" : "casual", options.limit.value_or(0) / 60, options.increment);
  }

  // Lichess only lets apps play games that it calls blitz or slower.
  bool is_slow_enough(const std::string &speed) { return speed != "ultraBullet" && speed != "bullet"; }
  bool is_playable(const std::string &variant, const std::string &speed)
  { return is_supported_variant(variant) && is_slow_enough(speed); }
  bool is_playable(const lichess::challenge &challenge) { return is_playable(challenge.variant, challenge.speed); }

  std::string describe_time(const std::optional<int> &limit, const int increment)
  {
    return !limit             ? "without a clock"
           : *limit % 60 == 0 ? std::format("{}+{}", *limit / 60, increment)
                              : std::format("{}s+{}", *limit, increment);
  }

  std::string describe_seek(const lichess::seek &options)
  {
    return describe_time(options.limit, options.increment) + (options.is_rated ? " rated" : " casual") +
           (options.color.empty() ? "" : " as " + options.color);
  }

  std::string describe_challenge(const lichess::challenge &challenge)
  {
    const auto time{describe_time(challenge.limit, challenge.increment)};
    // The challenger chooses for both.
    const std::string side{challenge.color == "white"   ? " as black"
                           : challenge.color == "black" ? " as white"
                                                        : ""};
    return time + (challenge.is_rated ? " rated" : " casual") +
           (is_supported_variant(challenge.variant) ? "" : " " + challenge.variant) + side;
  }

  // Puts a space before each word, and an ellipsis in place of those at the end that do not fit.
  std::string join_fitting(const std::vector<std::string> &words, const std::size_t width)
  {
    const std::string ellipsis{" ..."};
    std::string result{};
    for (std::size_t index{}; index < words.size(); ++index)
    {
      const auto next{result + " " + words.at(index)};
      const auto is_last{index + 1 == words.size()};
      if (next.size() + (is_last ? 0 : ellipsis.size()) > width) return result + ellipsis;
      result = next;
    }
    return result;
  }

  // How long Lichess considers a message to be, which counts in units of UTF-16.
  std::size_t message_size(const std::string &text)
  {
    std::size_t result{};
    for (const auto character : text)
    {
      const auto byte{static_cast<unsigned char>(character)};
      if ((byte & 0xC0) != 0x80) result += byte >= 0xF0 ? 2 : 1;
    }
    return result;
  }

  // Breaks text into rows between its words, or within those that are longer than a row.
  std::vector<std::string> wrap(const std::string &content, const int width)
  {
    std::vector<std::string> rows{""};
    int used{};
    std::string word{};
    int word_width{};
    const auto finish_word{[&]
                           {
                             if (used > 0 && used + word_width > width)
                             {
                               // The space in front of the word is not needed at the end of a row.
                               rows.emplace_back();
                               used = 0;
                             }
                             rows.back() += word;
                             used += word_width;
                             word.clear();
                             word_width = 0;
                           }};
    for (const auto &glyph : Utf8ToGlyphs(content))
    {
      // Wide characters are followed by an empty cell.
      if (glyph.empty()) continue;
      const auto glyph_width{string_width(glyph)};
      if (word_width + glyph_width > width) finish_word();
      word += glyph;
      word_width += glyph_width;
      if (glyph == " ") finish_word();
    }
    finish_word();
    return rows;
  }

  // Index of the square that a UCI move starts or ends on.
  int square_index(const std::string &uci, const std::size_t offset)
  { return uci.size() < offset + 2 ? -1 : (uci.at(offset) - 'a') + 8 * (uci.at(offset + 1) - '1'); }

  // How much more the pieces of white are worth than those of black, in pawns.
  int material_balance(const board_view &board)
  {
    int balance{};
    for (const auto piece : board.pieces)
    {
      const auto type{std::tolower(static_cast<unsigned char>(piece))};
      const auto value{type == 'p' ? 1 : type == 'n' || type == 'b' ? 3 : type == 'r' ? 5 : type == 'q' ? 9 : 0};
      balance += type == piece ? -value : value;
    }
    return balance;
  }

  // Something to say about what just happened.
  struct announcement
  {
    std::string content{};
    bool is_error{};

    bool empty() const { return content.empty(); }
    Element draw() const { return text(" " + content) | color(is_error ? loss_color() : accent_color()); }
  };

  // What Lichess calls something, and what to show for it.
  struct choice
  {
    std::string key{};
    std::string name{};
  };
  const std::vector<choice> &puzzle_themes()
  {
    static const std::vector<choice> themes{
      {"mix", "Mix"},
      {"opening", "Opening"},
      {"middlegame", "Middlegame"},
      {"endgame", "Endgame"},
      {"mate", "Checkmate"},
      {"mateIn1", "Mate in 1"},
      {"mateIn2", "Mate in 2"},
      {"mateIn3", "Mate in 3"},
      {"fork", "Fork"},
      {"pin", "Pin"},
      {"skewer", "Skewer"},
      {"discoveredAttack", "Discovered attack"},
      {"sacrifice", "Sacrifice"},
      {"deflection", "Deflection"},
      {"hangingPiece", "Hanging piece"},
      {"trappedPiece", "Trapped piece"},
      {"promotion", "Promotion"},
    };
    return themes;
  }
  const std::vector<choice> &puzzle_difficulties()
  {
    static const std::vector<choice> difficulties{{"easiest", "Easiest"},
                                                  {"easier", "Easier"},
                                                  {"normal", "Normal"},
                                                  {"harder", "Harder"},
                                                  {"hardest", "Hardest"}};
    return difficulties;
  }

  std::string describe_result(const lichess::game &game)
  {
    if (game.result == lichess::outcome::ongoing) return {};
    if (game.status == "aborted" || game.status == "noStart") return "Aborted";
    const std::string reason{game.status == "mate"        ? " by checkmate"
                             : game.status == "resign"    ? " by resignation"
                             : game.status == "outoftime" ? " on time"
                             : game.status == "stalemate" ? " by stalemate"
                             : game.status == "repetition" ? " by repetition"
                             : game.status == "fiftyMoves" ? " by the fifty-move rule"
                             : game.status == "insufficientMaterial" ? " by insufficient material"
                                                                     : ""};
    return (game.result == lichess::outcome::win    ? "You won"
            : game.result == lichess::outcome::loss ? "You lost"
                                                    : "Draw") +
           reason;
  }

  class dashboard
  {
  public:
    explicit dashboard(const std::string &token)
      : client{token}, screen{ScreenInteractive::Fullscreen()},
        redraw{[this]
               {
                 if (!is_redrawing.exchange(true)) screen.PostEvent(Event::Custom);
               }},
        engine{redraw}, practice{redraw}, game_reviewer{redraw}, tokens{redraw}, account{client, redraw}, events{client, redraw}, seeks{client, redraw}, invites{client, redraw},
        computer_games{client, redraw}, puzzles{client, redraw},
        live{client, redraw}, talks{client, redraw}, actions{client, redraw}, ticks{redraw}
    {
      update_position();
      needs_token = token.empty();
      if (needs_token) opened = panel::token;
    }

    void run()
    {
      const auto component{
        CatchEvent(Renderer([this] { return render(); }), [this](const Event &event) { return handle(event); })};
      // Ctrl+C is one of the controls.
      const interrupt_blocker blocker{};
      screen.ForceHandleCtrlC(false);
      const frame_output output{};
      screen.Loop(component);
    }

  private:
    enum class source { analysis, finished, live, practice, puzzle };
    enum class panel { none, info, games, live, practice, puzzle, token, review, talk };
    enum puzzle_row { theme_row, difficulty_row, puzzle_mode_row, puzzle_row_count };
    enum class side { random, white, black };
    enum practice_row { opponent_row, strength_row, side_row, practice_row_count };
    enum form_row
    {
      time_row,
      mode_row,
      find_row,
      invite_row,
      reusable_row,
      join_row,
      user_row,
      form_row_count
    };

    // ---- The board ----

    bool is_live_running() const { return live_status.details && live_status.state.is_running(); }
    bool is_user_turn() const
    {
      if (shown == source::puzzle) return !is_puzzle_over && !reply_at;
      return (shown == source::practice || (shown == source::live && is_live_running() && !pending_move)) &&
             view(moves.all_lines().front().positions.back().fen).white_to_move == game.user_is_white;
    }

    // Has to be called whenever the current position could be a different one.
    void update_position()
    {
      board = view(moves.current().fen);
      input.set_position(moves.current().fen);
      update_engine();
    }

    // Has to be called before showing something else.
    void leave()
    {
      practice.cancel();
      game_reviewer.cancel();
      is_puzzle_wanted = false;
      reply_at.reset();
      // Confirming only makes sense for the game that it was asked for.
      resign_requested_at = {};
      // The analysis is gone, so its panel can only be about the next one.
      is_choosing_review = true;
    }

    void reset_board()
    {
      leave();
      shown = source::analysis;
      game = {};
      pending_move.reset();
      is_flipped = false;
      moves.reset(replay({}, {}));
      input.clear();
      update_position();
    }

    void show_finished(const lichess::game &next)
    {
      leave();
      shown = source::finished;
      game = next;
      pending_move.reset();
      is_flipped = !game.user_is_white;
      moves.reset(is_supported_variant(game.variant) ? replay(game.fen, game.moves) : replay({}, {}));
      moves.seal();
      input.clear();
      update_position();
    }

    // The game only needs an ID, as everything else follows once it is connected.
    void show_live(const lichess::game &next)
    {
      leave();
      shown = source::live;
      game = next;
      pending_move.reset();
      is_flipped = !game.user_is_white;
      moves.reset(game.fen.empty() || !is_supported_variant(game.variant)
                    ? replay({}, {})
                    : std::vector<position>{{game.fen, {}, game.last_move}});
      input.clear();
      live.open(game.id, overview->account ? overview->account->username : std::string{});
      update_position();
      receive_live(true);
    }

    // ---- Practice ----

    void start_practice()
    {
      start_practice(practice_elos.at(practice_elo),
                     practice_side == side::random ? std::random_device{}() % 2 == 0 : practice_side == side::white);
    }

    void start_practice(const std::optional<int> elo, const bool user_is_white)
    {
      reset_board();
      shown = source::practice;
      game.variant = "standard";
      game.user_is_white = user_is_white;
      (game.user_is_white ? game.white : game.black).name = overview->account ? overview->account->username : "You";
      (game.user_is_white ? game.black : game.white) = {"Stockfish", elo.value_or(0)};
      is_flipped = !game.user_is_white;
      active_elo = elo;
      continue_practice();
    }

    // Ends the game if it is over, and otherwise has Stockfish move if it is its turn.
    void continue_practice()
    {
      const auto &positions{moves.all_lines().front().positions};
      if (const auto ending{find_ending(positions)})
      {
        end_practice(*ending, *ending != "mate"    ? lichess::outcome::draw
                              : is_user_turn() ? lichess::outcome::loss
                                               : lichess::outcome::win);
        return;
      }
      if (is_user_turn()) return;
      practice_engine::request request{positions.front().fen, {}, active_elo};
      for (std::size_t index{1}; index < positions.size(); ++index) request.moves.push_back(positions.at(index).uci);
      practice.think(request);
    }

    void end_practice(const std::string &status, const lichess::outcome result)
    {
      practice.cancel();
      game.status = status;
      game.result = result;
      shown = source::finished;
      moves.seal();
      update_engine();
    }

    void receive_practice()
    {
      const auto uci{practice.take_move()};
      if (!uci || shown != source::practice) return;
      moves.go_to_end();
      const auto options{legal_moves(moves.current().fen)};
      const auto move{std::ranges::find(options, *uci, &position::uci)};
      if (move == options.end()) return;
      moves.play(*move);
      update_position();
      continue_practice();
    }

    // ---- Puzzles ----

    void fetch_puzzle()
    {
      is_puzzle_wanted = true;
      puzzles.fetch(puzzle_themes().at(theme_index).key, puzzle_difficulties().at(difficulty_index).key);
    }

    void show_puzzle(const lichess::puzzle &next)
    {
      auto positions{replay({}, next.moves)};
      if (positions.size() != next.moves.size() + 1 || next.solution.empty() ||
          replay_uci(positions.back().fen, next.solution).size() != next.solution.size() + 1)
      {
        message = {"Lichess sent a puzzle that could not be understood", true};
        return;
      }
      leave();
      opened = panel::none;
      message = {};
      shown = source::puzzle;
      puzzle = next;
      puzzle_theme = puzzle_themes().at(theme_index).key;
      is_puzzle_rated = wants_rated_puzzles;
      is_puzzle_failed = false;
      is_puzzle_over = false;
      solved_moves = 0;
      game = {};
      game.variant = "standard";
      game.user_is_white = view(positions.back().fen).white_to_move;
      is_flipped = !game.user_is_white;
      moves.reset(std::move(positions));
      input.clear();
      update_position();
    }

    void receive_puzzle()
    {
      if (const auto next{puzzles.take()}; next && is_puzzle_wanted) show_puzzle(*next);
      if (!reply_at || clock::now() < *reply_at) return;
      reply_at.reset();
      moves.go_to_end();
      play_solution();
    }

    // Only the first attempt counts.
    void submit_puzzle(const bool is_solved)
    {
      puzzles.submit(puzzle_theme, puzzle.id, is_solved, is_puzzle_rated);
      // The rating has changed.
      refreshed_at = {};
    }

    void play_solution()
    {
      moves.play(replay_uci(moves.current().fen, {puzzle.solution.at(solved_moves)}).back());
      ++solved_moves;
      update_position();
    }

    void end_puzzle()
    {
      if (!is_puzzle_failed) submit_puzzle(true);
      is_puzzle_over = true;
      moves.seal();
    }

    void attempt(const position &move)
    {
      const auto expected{replay_uci(moves.current().fen, {puzzle.solution.at(solved_moves)}).back()};
      // Every checkmate is a solution, even if it is not the one that Lichess has in mind.
      const auto is_mate{find_ending({{move.fen, {}, {}}}) == "mate"};
      if (move.fen != expected.fen && !is_mate)
      {
        message = {move.san + " is not the move, try again or press ^Resign for the solution", true};
        if (!is_puzzle_failed) submit_puzzle(false);
        is_puzzle_failed = true;
        return;
      }
      moves.play(move);
      ++solved_moves;
      update_position();
      if (is_mate || solved_moves == puzzle.solution.size())
        end_puzzle();
      else
      {
        reply_at = clock::now() + reply_delay;
        update_ticks();
      }
    }

    void give_up_puzzle()
    {
      if (!is_puzzle_failed) submit_puzzle(false);
      is_puzzle_failed = true;
      reply_at.reset();
      moves.go_to_end();
      while (solved_moves < puzzle.solution.size()) play_solution();
      end_puzzle();
    }

    // ---- Engine ----

    // Only the user decides whether the engine runs, no matter what is on the board.
    bool can_analyse() const { return shown == source::analysis || is_supported_variant(game.variant); }

    void update_engine()
    {
      const auto is_active{is_engine_enabled && board.has_legal_moves && can_analyse()};
      engine.analyse(is_active ? std::optional{moves.current().fen} : std::nullopt);
    }

    // ---- Analysis ----

    const std::vector<position> &main_line() const { return moves.all_lines().front().positions; }

    // Why there is nothing to analyse, or empty if there is.
    std::string review_obstacle() const
    {
      if (!can_analyse() && !game.variant.empty()) return "This variant is not supported";
      return main_line().size() < 2 ? "There are no moves to analyse" : "";
    }

    static review::judgement judgement_at(const review::summary *const summary, const std::size_t index)
    {
      // Moves can have been played since.
      return summary && index < summary->judgements.size() ? summary->judgements.at(index) : review::judgement::good;
    }

    // How good the move that led to the current position was, if that is known.
    review::judgement current_judgement() const
    {
      const auto state{game_reviewer.snapshot()};
      // The current position is always on the last line, so any other line means that it is on a branch.
      if (moves.all_lines().size() > 1 || !state.covers_start_of(main_line())) return review::judgement::good;
      return judgement_at(state.summary.get(), moves.index());
    }

    // ---- News from other threads ----

    void receive_token()
    {
      const auto token{tokens.take_accepted()};
      if (!token) return;
      client.set_token(*token);
      account.retry();
      events.restart();
      needs_token = false;
      if (opened == panel::token) close();
      if (save_access_token(*token))
        message = {"Connected to Lichess"};
      else
        message = {"Connected, but the token could not be saved for next time", true};
    }

    void receive()
    {
      receive_token();
      if (const auto latest{account.snapshot()}; latest != overview)
      {
        overview = latest;
        // This only interrupts the user once.
        if (overview->is_token_rejected && !needs_token)
        {
          close();
          open(panel::token);
        }
        needs_token = overview->is_token_rejected;
        if (is_form_untouched)
        {
          const auto last{find_last_played(*overview->finished)};
          time_text = describe_time(last.limit, last.increment);
          is_rated = last.is_rated;
        }
        for (std::size_t index{}; index < game_count(); ++index)
          if (listed_game(index)->id == selected_id) selected = index;
        select_game(selected);
      }
      for (const auto &[id, has_started] : events.take())
      {
        account.check_ongoing();
        if (has_started) start_expected(id);
      }
      receive_challenges();
      settle_rematch();
      // In case the event was missed.
      if (const auto id{invites.snapshot().id};
          !id.empty() && std::ranges::find(overview->ongoing, id, &lichess::game::id) != overview->ongoing.end())
        start_expected(id);
      // Otherwise the panel shows it.
      if (const auto invite{invites.snapshot()}; std::exchange(invite_error, invite.error) != invite.error &&
                                                 !invite.error.empty() && opened != panel::live)
        message = {invite.error, !invite.is_turned_down};
      if (const auto computer{computer_games.snapshot()}; computer.has_started)
      {
        computer_games.finish();
        account.check_ongoing();
        show_started(computer.id);
      }
      if (const auto error{computer_games.snapshot().error};
          std::exchange(computer_error, error) != error && !error.empty() && opened != panel::practice)
        message = {error, true};
      if (const auto failure{actions.take_failure()})
      {
        message = {failure->error, true};
        if (failure->action.starts_with("move/") && pending_move)
        {
          pending_move.reset();
          receive_live(true);
        }
      }
      receive_live(false);
      receive_practice();
      receive_puzzle();
      update_ticks();
      update_engine();
    }

    // Shows a game that has just started if it is one that was being waited for.
    void start_expected(const std::string &id)
    {
      const auto is_invite{invites.snapshot().id == id};
      if (!is_invite && !seeks.snapshot().is_active) return;
      if (is_invite)
        invites.finish();
      else
        seeks.stop();
      show_started(id);
    }

    void show_started(const std::string &id)
    {
      if (shown == source::live && game.id == id) return;
      if (shown == source::live && is_live_running())
      {
        message = {"Another game has started, find it in ^Games"};
        return;
      }
      opened = panel::none;
      message = {};
      lichess::game next{};
      next.id = id;
      show_live(next);
    }

    // Clocks have to be redrawn while they are running.
    void update_ticks()
    { ticks.enable(reply_at || talk_notice_until || (is_live_running() && live_status.details->speed != "correspondence")); }

    void receive_live(const bool is_forced)
    {
      const auto was_running{is_live_running()};
      const auto previous_id{live_status.id};
      live_status = live.snapshot();
      if (was_running && previous_id == live_status.id && !is_live_running()) account.refresh();
      if (shown != source::live || live_status.id != game.id || !live_status.details) return;

      const auto &details{*live_status.details};
      const auto is_new{game.white.name.empty() || game.white.name != details.white.name ||
                        game.user_is_white != details.user_is_white};
      if (is_new) is_flipped = !details.user_is_white;
      game = details;
      game.status = live_status.state.status;
      const auto &winner{live_status.state.winner};
      game.result = live_status.state.is_running()                ? lichess::outcome::ongoing
                    : winner.empty()                              ? lichess::outcome::draw
                    : (winner == "white") == details.user_is_white ? lichess::outcome::win
                                                                   : lichess::outcome::loss;
      if (is_supported_variant(details.variant))
      {
        const auto &played{live_status.state.moves};
        if (pending_move && (played.size() > pending_after || !live_status.state.is_running())) pending_move.reset();
        const auto expected{played.size() + 1 + (pending_move ? 1 : 0)};
        const auto &known{moves.all_lines().front().positions};
        if (is_forced || expected != known.size() || !known.front().uci.empty())
        {
          auto positions{replay_uci(details.fen, played)};
          if (pending_move) positions.push_back(*pending_move);
          moves.reset(std::move(positions));
          update_position();
        }
      }
      if (is_live_running()) return;
      // From here on it can be analysed like any other game.
      shown = source::finished;
      moves.seal();
      update_engine();
    }

    // ---- Chat ----

    // Whether the game on the board has a chat that Lichess lets apps use.
    bool can_talk() const
    {
      // Until a game is connected, it is not known who the opponent is.
      const auto is_known{shown == source::finished ||
                          (shown == source::live && live_status.id == game.id && live_status.details)};
      return is_known && !needs_token && overview->account && !game.id.empty() && game.opponent().level == 0 &&
             is_slow_enough(game.speed);
    }

    bool is_from_opponent(const lichess::chat_line &line) const
    { return line.user != "lichess" && line.user != lower(overview->account->username); }

    // Has to be called whenever there could be something else on the board, or something new in its chat.
    void update_talk()
    {
      const auto is_possible{can_talk()};
      if (!is_possible && opened == panel::talk) close();
      const auto id{is_possible ? game.id : std::string{}};
      if (id != talk_id)
      {
        talk_id = id;
        talk_text.clear();
        talk_notice.clear();
        talk_notice_until.reset();
        has_unread = false;
        known_chat_count = 0;
      }
      talks.open(id, is_possible ? overview->account->username : "", shown == source::live);
      if (!is_possible) return;
      if (live_status.id == id && std::exchange(known_chat_count, live_status.chat_count) != live_status.chat_count)
        talks.check();
      if (talk_notice_until && clock::now() >= *talk_notice_until) talk_notice_until.reset();

      const auto state{talks.snapshot()};
      if (state.id != id || !state.is_loaded) return;
      const auto count{state.lines.size()};
      // Whatever was written before an old game is opened is not news.
      auto &progress{talk_progress.try_emplace(id, shown == source::finished ? count : 0, 0).first->second};
      if (opened == panel::talk)
      {
        progress.read = count;
        talk_notice_until.reset();
      }
      progress.read = std::min(progress.read, count);
      has_unread = std::any_of(state.lines.begin() + static_cast<std::ptrdiff_t>(progress.read), state.lines.end(),
                               [this](const auto &line) { return is_from_opponent(line); });
      for (auto index{std::max(progress.read, progress.announced)}; index < count; ++index)
        if (const auto &line{state.lines.at(index)}; is_from_opponent(line))
        {
          talk_notice = speaker_name(line) + ": " + line.text;
          talk_notice_until = clock::now() + talk_notice_time;
        }
      progress.announced = count;
    }

    // The chat only has usernames in lower case.
    std::string speaker_name(const lichess::chat_line &line) const
    {
      for (const auto &player : {game.white, game.black})
        if (lower(player.name) == line.user) return player.name;
      return line.user;
    }

    static int talk_height() { return std::clamp(Terminal::Size().dimy - 16, 3, 14); }

    // ---- Actions ----

    void play(const position &move)
    {
      message = {};
      if (shown == source::puzzle && !is_puzzle_over)
      {
        attempt(move);
        return;
      }
      if (shown == source::live)
      {
        pending_move = move;
        pending_after = live_status.state.moves.size();
        actions.send(game.id, "move/" + move.uci);
      }
      moves.play(move);
      update_position();
      if (shown == source::practice) continue_practice();
    }

    void type(const char character)
    {
      if (input.absorb(character))
      {
        // This only finishes the last move, so whatever there is to say about it still applies.
        message = previous_message;
        return;
      }
      if (shown != source::analysis && !is_supported_variant(game.variant))
        message = {"This variant is not supported", true};
      else if (shown == source::live || shown == source::practice || (shown == source::puzzle && !is_puzzle_over))
      {
        if (shown == source::live && !is_live_running())
          message = {"Connecting to the game"};
        else if (!is_user_turn())
          message = {"It is not your turn", true};
        else if (!moves.is_at_end())
        {
          moves.go_to_end();
          update_position();
        }
      }
      // If the turn begins halfway through typing a move, the rest of it must not be taken for another move.
      const auto now{clock::now()};
      if (message.empty() && now - refused_at < refusal_time) message = {"Typed too early, try again", true};
      if (!message.empty())
      {
        refused_at = now;
        return;
      }
      if (const auto move{input.type(character)}) play(*move);
    }

    // Also whether a puzzle can be given up.
    bool can_resign() const
    {
      return shown == source::practice || (shown == source::puzzle && !is_puzzle_over) ||
             (shown == source::live && is_live_running());
    }

    void resign()
    {
      if (!can_resign()) return;
      const auto is_practice{shown == source::practice};
      const auto is_puzzle{shown == source::puzzle};
      if (is_puzzle && is_puzzle_failed)
      {
        give_up_puzzle();
        return;
      }
      const auto now{clock::now()};
      const auto can_abort{!is_practice && !is_puzzle && live_status.state.moves.size() < 2};
      if (now - resign_requested_at > confirmation_time)
      {
        resign_requested_at = now;
        message = {std::format("Press ^Resign again to {}", is_puzzle   ? "give up and see the solution"
                                                      : can_abort ? "abort"
                                                                  : "resign")};
        return;
      }
      resign_requested_at = {};
      if (is_puzzle)
        give_up_puzzle();
      else if (is_practice)
        end_practice("resign", lichess::outcome::loss);
      else
        actions.send(game.id, can_abort ? "abort" : "resign");
    }

    // The challenge with which the opponent of the game on the board has already asked for a rematch.
    const lichess::challenge *find_rematch_offer() const
    { return shown == source::finished ? find_rematch_offer(game) : nullptr; }

    const lichess::challenge *find_rematch_offer(const lichess::game &played) const
    {
      if (played.id.empty()) return nullptr;
      const auto &opponent{played.opponent()};
      // Only Lichess itself can mark a challenge as a rematch, so one from an app is recognised by what it is for.
      const auto is_same{[&](const lichess::challenge &challenge)
                         {
                           return !opponent.is_anonymous && challenge.challenger.name == opponent.name &&
                                  challenge.variant == played.variant && challenge.limit &&
                                  challenge.limit == played.limit && challenge.increment == played.increment &&
                                  challenge.is_rated == played.is_rated &&
                                  challenge.color == (played.user_is_white ? "white" : "black");
                         }};
      const auto found{std::ranges::find_if(challenges, [&](const auto &challenge)
                                            {
                                              return is_playable(challenge) &&
                                                     (challenge.rematch_of == played.id || is_same(challenge));
                                            })};
      return found == challenges.end() ? nullptr : &*found;
    }

    // Starts the rematch if both players have asked for it, instead of leaving them waiting for each other.
    void settle_rematch()
    {
      if (!rematched) return;
      const auto invite{invites.snapshot()};
      if (!invite.is_busy && invite.id.empty()) rematched.reset();
      // Until the challenge has an ID there is nothing to withdraw, and once it is accepted there is no reason to.
      if (!rematched || !invite.is_waiting() || (invite.challenged.empty() && invite.url.empty())) return;
      const auto *const offer{find_rematch_offer(*rematched)};
      if (!offer) return;
      // An app at the other end does the same, so both have to agree on which challenge to keep. Lichess only marks those
      // from its website, which does not withdraw anything by itself.
      if (offer->rematch_of != rematched->id && offer->id > invite.id) return;
      rematched.reset();
      invites.exchange_for(offer->id);
    }

    bool can_rematch() const
    {
      if (shown != source::finished || seeks.snapshot().is_active) return false;
      // Only games against the built-in Stockfish have no ID.
      if (game.id.empty()) return true;
      if (needs_token) return false;
      const auto is_idle{[](const session::inviter &inviter)
                         {
                           const auto state{inviter.snapshot()};
                           return !state.is_busy && state.id.empty();
                         }};
      if (!is_idle(game.opponent().level > 0 ? computer_games : invites)) return false;
      if (find_rematch_offer()) return true;
      // Challenges allow less increment than seeks do.
      constexpr int longest_increment{60};
      return is_playable(game.variant, game.speed) && game.increment <= longest_increment;
    }

    // Asks for the same game with the sides swapped, as Lichess does.
    void rematch()
    {
      if (!can_rematch()) return;
      // The game can end right before a key press that was meant to confirm resigning it.
      if (clock::now() - resign_requested_at <= confirmation_time)
      {
        resign_requested_at = {};
        message = {"The game is already over, press ^Rematch again"};
        return;
      }
      close();
      // Failing for the same reason as last time is still news.
      invite_error.clear();
      computer_error.clear();
      if (game.id.empty())
      {
        start_practice(active_elo, !game.user_is_white);
        return;
      }
      if (const auto *const offer{find_rematch_offer()})
      {
        answer_challenge(*offer, true);
        return;
      }
      const auto &opponent{game.opponent()};
      lichess::seek options{game.limit, game.increment, game.is_rated, game.user_is_white ? "black" : "white", game.days,
                            game.variant == "fromPosition" ? game.fen : std::string{}};
      if (opponent.level > 0)
        computer_games.play_computer(opponent.level, options);
      else if (opponent.is_anonymous)
      {
        rematched = game;
        // Nobody can be challenged without an account, but they can still open a link.
        options.is_rated = false;
        copied_link.clear();
        invites.create(options);
      }
      else
      {
        rematched = game;
        invites.challenge(opponent.name, options);
      }
    }

    // Lichess ignores offers before both sides have moved, to its computer, and while there already is one.
    bool can_draw() const
    {
      return shown == source::live && is_live_running() && live_status.state.moves.size() >= 2 &&
             game.opponent().level == 0 &&
             !(game.user_is_white ? live_status.state.white_offers_draw : live_status.state.black_offers_draw);
    }

    void offer_draw()
    {
      if (!can_draw()) return;
      message = {is_draw_offered() ? "Draw accepted" : "Draw offered"};
      actions.send(game.id, "draw/yes");
    }

    bool can_claim_victory() const
    {
      return shown == source::live && is_live_running() && live_status.claim_at &&
             clock::now() >= *live_status.claim_at;
    }

    bool is_draw_offered() const
    { return game.user_is_white ? live_status.state.black_offers_draw : live_status.state.white_offers_draw; }

    // Reads the form, given the seconds that a game has to last and the longest increment.
    std::optional<lichess::seek> read_form(const int shortest, const int longest_increment)
    {
      const auto time_control{parse_time_control(time_text)};
      if (!time_control)
        form_error = "Enter a time such as 10+5";
      // Lichess estimates 40 moves per game.
      else if (time_control->first * 60 + time_control->second * 40 < shortest)
        form_error = std::format("Has to be {}+0 or longer", shortest / 60);
      else if (time_control->second > longest_increment)
        form_error = std::format("The increment can be up to {}", longest_increment);
      else
      {
        is_form_untouched = false;
        return lichess::seek{time_control->first * 60, time_control->second, is_rated};
      }
      return {};
    }

    void find_opponent()
    {
      // Apps are only allowed to look for games that Lichess calls rapid or slower.
      const auto options{read_form(480, 180)};
      if (!options) return;
      if (!overview->is_ongoing_known)
        form_error = "Not connected to Lichess";
      else
        seeks.start(*options);
      update_engine();
    }

    void create_invite()
    {
      if (const auto options{read_form(180, 60)})
      {
        copied_link.clear();
        invites.create(*options);
      }
    }

    void challenge_user()
    {
      const auto options{read_form(180, 60)};
      if (!options) return;
      if (username_text.size() < 2)
        form_error = "Enter a username first";
      else
        invites.challenge(username_text, *options);
    }

    void copy_reusable_link()
    {
      const auto options{read_form(180, 60)};
      if (!options) return;
      if (!overview->account)
        form_error = "Not connected to Lichess";
      else if (copy_to_clipboard(make_reusable_link(overview->account->username, *options)))
        is_reusable_copied = true;
      else
        form_error = "The link could not be copied";
    }

    // Keeps the same challenge selected, wherever it is in the list by now.
    void receive_challenges()
    {
      const auto selected_challenge{find_selected_challenge()};
      const auto id{selected_challenge ? selected_challenge->id : std::string{}};
      challenges = events.challenges();
      std::erase_if(challenges, [this](const auto &challenge)
                    { return !overview->account || challenge.recipient != overview->account->username; });
      if (form_selected < form_row_count) return;
      const auto found{std::ranges::find(challenges, id, &lichess::challenge::id)};
      form_selected = found == challenges.end() ? static_cast<int>(join_row)
                                                : form_row_count + static_cast<int>(found - challenges.begin());
    }

    // The challenges follow the other rows of the form.
    const lichess::challenge *find_selected_challenge() const
    {
      const auto index{form_selected - form_row_count};
      return index >= 0 && index < static_cast<int>(challenges.size()) ? &challenges.at(index) : nullptr;
    }

    void answer_challenge(const lichess::challenge &challenge, const bool is_accepting)
    {
      if (is_accepting && !is_playable(challenge))
      {
        form_error = "Only standard games of 3 minutes or longer work here";
        return;
      }
      const auto id{challenge.id};
      events.dismiss(id);
      receive_challenges();
      if (is_accepting)
        invites.join(id, {});
      else
        invites.decline(id);
    }

    void join_invite()
    {
      if (const auto reusable{parse_reusable_link(link_text)})
        challenge_with(*reusable);
      else if (const auto link{parse_invite(link_text)})
        invites.join(link->id, link->color);
      else
        form_error = link_text.empty() ? "Paste a link first" : "This is not a Lichess invite";
    }

    // Sends the challenge that opening the link on Lichess would. The form takes over its settings, and decides whatever
    // the link leaves open.
    void challenge_with(const reusable_link &link)
    {
      if (link.is_unsupported)
      {
        form_error = "Only standard games with a clock work here";
        return;
      }
      const auto previous_time{time_text};
      const auto was_rated{is_rated};
      if (!link.time.empty()) time_text = link.time;
      is_rated = link.is_rated.value_or(is_rated);
      if (auto options{read_form(180, 60)})
      {
        options->color = link.color;
        invites.challenge(link.username, *options);
        return;
      }
      time_text = previous_time;
      is_rated = was_rated;
    }

    // ---- Panels ----

    void open(const panel next)
    {
      form_error.clear();
      token_text.clear();
      form_selected = find_row;
      link_text.clear();
      talk_scroll = 0;
      is_time_untouched = true;
      is_reusable_copied = false;
      is_game_link_copied.reset();
      if (next == panel::review)
      {
        const auto state{game_reviewer.snapshot()};
        is_choosing_review = !state.covers(main_line()) && !(state.is_running() && state.covers_start_of(main_line()));
      }
      if (next == panel::games)
      {
        selected = 0;
        select_game(0);
      }
      if ((next == panel::games || next == panel::info) && clock::now() - refreshed_at > refresh_interval)
      {
        refreshed_at = clock::now();
        account.refresh();
      }
      opened = next;
    }

    void close()
    {
      if (opened == panel::live) seeks.stop();
      if (opened == panel::puzzle) is_puzzle_wanted = false;
      opened = panel::none;
      update_engine();
    }

    // The names of those that the user has games in.
    std::vector<std::string> played_speeds() const
    {
      std::vector<std::string> speeds{};
      if (overview->account)
        for (const auto &rating : overview->account->ratings)
          if (rating.is_played()) speeds.push_back(rating.name);
      return speeds;
    }

    // The one in the account panel, which is the most played one until another is chosen. Empty without any games.
    std::string shown_speed() const
    {
      const auto speeds{played_speeds()};
      if (speeds.empty()) return {};
      if (std::ranges::find(speeds, chosen_speed) != speeds.end()) return chosen_speed;
      const lichess::rating *most{};
      for (const auto &rating : overview->account->ratings)
        if (rating.is_played() && (!most || rating.games > most->games)) most = &rating;
      return most->name;
    }

    void show_next_speed()
    {
      const auto speeds{played_speeds()};
      if (speeds.empty()) return;
      const auto index{std::ranges::find(speeds, shown_speed()) - speeds.begin()};
      chosen_speed = speeds.at((static_cast<std::size_t>(index) + 1) % speeds.size());
    }

    std::size_t game_count() const { return overview->ongoing.size() + overview->finished->size(); }
    const lichess::game *listed_game(const std::size_t index) const
    {
      const auto ongoing_count{overview->ongoing.size()};
      if (index < ongoing_count) return &overview->ongoing.at(index);
      return index < game_count() ? &overview->finished->at(index - ongoing_count) : nullptr;
    }

    void select_game(const std::size_t index)
    {
      selected = game_count() == 0 ? 0 : std::min(index, game_count() - 1);
      const auto *const listed{listed_game(selected)};
      selected_id = listed ? listed->id : std::string{};
      if (opened == panel::games && !overview->has_all_finished && selected + load_margin >= game_count())
        account.load_more();
    }

    // ---- Keyboard ----

    bool handle(const Event &event)
    {
      const auto is_handled{handle_event(event)};
      update_talk();
      update_ticks();
      return is_handled;
    }

    bool handle_event(const Event &event)
    {
      if (event == Event::Custom)
      {
        is_redrawing = false;
        receive();
        // The clipboard belongs to whoever is using it, so a link is only copied once by itself.
        if (const auto url{invites.snapshot().url}; !url.empty() && copied_link != url) copy_link(url);
        return true;
      }
      if (event.is_mouse()) return false;
      if (event == Event::CtrlQ)
      {
        screen.Exit();
        return true;
      }
      previous_message = std::exchange(message, {});
      is_link_copied_again.reset();
      // Terminals cannot tell Ctrl+I and Tab apart.
      for (const auto &[key, target] : {std::pair{Event::Tab, panel::info}, std::pair{Event::CtrlG, panel::games},
                                        std::pair{Event::CtrlL, panel::live}, std::pair{Event::CtrlC, panel::practice},
                                        std::pair{Event::CtrlP, panel::puzzle}, std::pair{Event::CtrlA, panel::review},
                                        std::pair{Event::CtrlT, panel::talk}})
        if (event == key)
        {
          if (target == panel::talk && !can_talk()) return true;
          // Only the computer and the analysis can be used without an account.
          const auto needs_account{target != panel::practice && target != panel::review};
          const auto next{needs_token && needs_account ? panel::token : target};
          const auto is_closing{opened == next};
          if (opened != panel::none) close();
          if (!is_closing) open(next);
          return true;
        }
      if (opened != panel::none && event == Event::Escape)
      {
        close();
        return true;
      }
      if (handle_control(event)) return true;
      switch (opened)
      {
        case panel::info:
          if (event == Event::Return) show_next_speed();
          if (event == Event::Backspace) open(panel::token);
          return true;
        case panel::games: return handle_games(event);
        case panel::live: return handle_form(event);
        case panel::practice: return handle_practice(event);
        case panel::puzzle: return handle_puzzle(event);
        case panel::token: return handle_token(event);
        case panel::review: return handle_review(event);
        case panel::talk: return handle_talk(event);
        default: return handle_board(event);
      }
    }

    // Those that are about the board, which work no matter what is in front of it.
    bool handle_control(const Event &event)
    {
      if (event == Event::CtrlB)
        reset_board();
      else if (event == Event::CtrlR && can_resign())
        resign();
      else if (event == Event::CtrlR)
        rematch();
      else if (event == Event::CtrlD)
        offer_draw();
      else if (event == Event::CtrlF)
        is_flipped = !is_flipped;
      else if (event == Event::CtrlE)
      {
        is_engine_enabled = !is_engine_enabled;
        update_engine();
      }
      else
        return false;
      return true;
    }

    bool handle_board(const Event &event)
    {
      if (event == Event::ArrowLeft)
        navigate(&history::go_back);
      else if (event == Event::ArrowRight)
        navigate(&history::go_forward);
      else if (event == Event::Home)
        navigate(&history::go_to_start);
      else if (event == Event::End)
        navigate(&history::go_to_end);
      else if (event == Event::Escape)
        input.clear();
      else if (event == Event::Backspace)
        input.erase();
      else if (event == Event::Return)
      {
        if (input.text().empty() && can_claim_victory())
          actions.send(game.id, "claim-victory");
        else if (input.text().empty() && shown == source::puzzle && is_puzzle_over)
          fetch_puzzle();
        else if (const auto move{input.confirm()})
          play(*move);
      }
      else if (event.is_character() && event.character().size() == 1 && event.character() != " ")
        type(event.character().front());
      else
        return false;
      return true;
    }

    void navigate(void (history::*const step)())
    {
      (moves.*step)();
      update_position();
    }

    bool handle_games(const Event &event)
    {
      const auto page{static_cast<std::size_t>(list_height())};
      is_game_link_copied.reset();
      if (event == Event::ArrowUp)
        select_game(selected == 0 ? 0 : selected - 1);
      else if (event == Event::ArrowDown)
        select_game(selected + 1);
      else if (event == Event::PageUp)
        select_game(selected < page ? 0 : selected - page);
      else if (event == Event::PageDown)
        select_game(selected + page);
      else if (event == Event::Home)
        select_game(0);
      else if (event == Event::Return)
      {
        const auto *const listed{listed_game(selected)};
        if (!listed) return true;
        const auto next{*listed};
        close();
        if (next.result == lichess::outcome::ongoing)
          show_live(next);
        else
          show_finished(next);
      }
      else if (event == Event::Backspace)
      {
        if (const auto *const listed{listed_game(selected)})
        {
          // Lichess shows the board from the side of white unless the link says otherwise.
          const auto url{"https://lichess.org/" + listed->id + (listed->user_is_white ? "" : "/black")};
          is_game_link_copied = copy_to_clipboard(url);
        }
      }
      return true;
    }

    bool handle_form(const Event &event)
    {
      if (seeks.snapshot().is_active) return true;
      if (const auto invite{invites.snapshot()}; invite.is_busy || !invite.id.empty())
      {
        if (event == Event::Return && !invite.url.empty())
        {
          copy_link(invite.url);
          is_link_copied_again = is_link_copied;
        }
        if (event == Event::Backspace || event == Event::Delete) invites.cancel();
        return true;
      }

      is_reusable_copied = false;
      if (event == Event::ArrowUp)
        form_selected = std::max(form_selected - 1, 0);
      else if (event == Event::ArrowDown)
        form_selected = std::min(form_selected + 1, form_row_count + static_cast<int>(challenges.size()) - 1);
      else if (event == Event::Return)
      {
        form_error.clear();
        if (const auto *const challenge{find_selected_challenge()})
          answer_challenge(*challenge, true);
        else if (form_selected == join_row)
          join_invite();
        else if (form_selected == user_row)
          challenge_user();
        else if (form_selected == invite_row)
          create_invite();
        else if (form_selected == reusable_row)
          copy_reusable_link();
        else
          find_opponent();
      }
      else if (form_selected == mode_row &&
               (event == Event::Character(' ') || event == Event::ArrowLeft || event == Event::ArrowRight))
      {
        is_rated = !is_rated;
        is_form_untouched = false;
      }
      else if (event == Event::Backspace)
      {
        form_error.clear();
        if (const auto *const challenge{find_selected_challenge()})
        {
          answer_challenge(*challenge, false);
          return true;
        }
        if (form_selected == join_row)
        {
          if (!link_text.empty()) link_text.pop_back();
          return true;
        }
        if (form_selected == user_row)
        {
          if (!username_text.empty()) username_text.pop_back();
          return true;
        }
        form_selected = time_row;
        if (!time_text.empty()) time_text.pop_back();
        is_time_untouched = false;
        is_form_untouched = false;
      }
      else if (event.is_character())
        type_in_form(event.character());
      return true;
    }

    bool handle_practice(const Event &event)
    {
      if (computer_games.snapshot().is_busy) return true;
      const auto is_right{event == Event::ArrowRight || event == Event::Character(' ')};
      if (event == Event::ArrowUp)
        practice_selected = std::max(practice_selected - 1, 0);
      else if (event == Event::ArrowDown)
        practice_selected = std::min(practice_selected + 1, practice_row_count - 1);
      else if (event == Event::Return && is_practice_on_lichess)
        // The panel closes once the game has started.
        computer_games.play_computer(practice_level, {{}, 0, false, practice_side == side::random  ? ""
                                                                    : practice_side == side::white ? "white"
                                                                                                   : "black"});
      else if (event == Event::Return)
      {
        close();
        start_practice();
      }
      else if (event != Event::ArrowLeft && !is_right)
        return true;
      else if (practice_selected == opponent_row)
        is_practice_on_lichess = !is_practice_on_lichess;
      else if (practice_selected == side_row)
        practice_side = static_cast<side>((static_cast<int>(practice_side) + (is_right ? 1 : 2)) % 3);
      else if (is_practice_on_lichess)
        practice_level = std::clamp(practice_level + (is_right ? 1 : -1), 1, 8);
      else if (is_right)
        practice_elo = std::min(practice_elo + 1, practice_elos.size() - 1);
      else if (practice_elo > 0)
        --practice_elo;
      return true;
    }

    bool handle_review(const Event &event)
    {
      if (!is_choosing_review)
      {
        const auto is_running{game_reviewer.snapshot().is_running()};
        if (is_running && (event == Event::Backspace || event == Event::Delete))
          game_reviewer.cancel();
        else if (is_running || event != Event::Return)
          return true;
        is_choosing_review = true;
      }
      else if (!review_obstacle().empty())
        return true;
      else if (event == Event::Return)
      {
        // This goes on in the background if the panel is closed.
        game_reviewer.start(main_line(), review_times.at(review_time));
        is_choosing_review = false;
      }
      else if (event == Event::ArrowRight || event == Event::Character(' '))
        review_time = std::min(review_time + 1, review_times.size() - 1);
      else if (event == Event::ArrowLeft && review_time > 0)
        --review_time;
      return true;
    }

    bool handle_talk(const Event &event)
    {
      if (event == Event::Return)
      {
        // Lichess ignores messages without any text.
        if (talk_text.find_first_not_of(' ') == std::string::npos) return true;
        talks.send(std::exchange(talk_text, {}));
        talk_scroll = 0;
      }
      else if (event == Event::Backspace)
      {
        // Characters can consist of several bytes, of which all but the first look like this.
        while (!talk_text.empty() && (static_cast<unsigned char>(talk_text.back()) & 0xC0) == 0x80) talk_text.pop_back();
        if (!talk_text.empty()) talk_text.pop_back();
      }
      else if (event == Event::ArrowUp || event == Event::PageUp)
      {
        const auto hidden{static_cast<int>(talk_rows().size()) - talk_height()};
        talk_scroll = std::clamp(talk_scroll + (event == Event::PageUp ? talk_height() : 1), 0, std::max(hidden, 0));
      }
      else if (event == Event::ArrowDown || event == Event::PageDown)
        talk_scroll = std::max(talk_scroll - (event == Event::PageDown ? talk_height() : 1), 0);
      else if (event.is_character() && message_size(talk_text + event.character()) <= longest_message)
        talk_text += event.character();
      return true;
    }

    bool handle_token(const Event &event)
    {
      if (tokens.snapshot().is_checking) return true;
      if (event == Event::Return && !token_text.empty())
      {
        form_error.clear();
        tokens.check(token_text);
        token_text.clear();
      }
      else if (event == Event::Return)
        form_error = open_in_browser(token_creation_page)     ? ""
                     : copy_to_clipboard(token_creation_page) ? "No browser was found, so the link was copied"
                                                              : "No browser was found";
      else if (event == Event::Backspace)
      {
        if (!token_text.empty()) token_text.pop_back();
      }
      else if (event.is_character() && event.character().size() == 1 && token_text.size() < 200)
      {
        // Tokens have nothing else in them, so anything around one that was copied along with it is left out.
        const auto character{event.character().front()};
        if (std::isalnum(static_cast<unsigned char>(character)) != 0 || character == '_') token_text += character;
      }
      return true;
    }

    bool handle_puzzle(const Event &event)
    {
      if (is_puzzle_wanted && puzzles.snapshot().is_loading) return true;
      const auto is_right{event == Event::ArrowRight || event == Event::Character(' ')};
      // Goes around, since the list of themes is long.
      const auto step{[is_right](const std::size_t index, const std::size_t count)
                      { return (index + (is_right ? 1 : count - 1)) % count; }};
      if (event == Event::ArrowUp)
        puzzle_selected = std::max(puzzle_selected - 1, 0);
      else if (event == Event::ArrowDown)
        puzzle_selected = std::min(puzzle_selected + 1, puzzle_row_count - 1);
      else if (event == Event::Return)
        // The panel closes once there is a puzzle.
        fetch_puzzle();
      else if (event != Event::ArrowLeft && !is_right)
        return true;
      else if (puzzle_selected == theme_row)
        theme_index = step(theme_index, puzzle_themes().size());
      else if (puzzle_selected == difficulty_row)
        difficulty_index = step(difficulty_index, puzzle_difficulties().size());
      else
        wants_rated_puzzles = !wants_rated_puzzles;
      return true;
    }

    void type_in_form(const std::string &character)
    {
      form_error.clear();
      const auto is_time{character.find_first_not_of("0123456789+") == std::string::npos};
      if (form_selected == user_row)
      {
        if (character != ":" && character != "/" && character != ".")
        {
          const auto is_allowed{character.size() == 1 &&
                                (std::isalnum(static_cast<unsigned char>(character.front())) != 0 ||
                                 character == "_" || character == "-")};
          if (is_allowed && username_text.size() < 30) username_text += character;
          return;
        }
        // Usernames do not have these, so it is a link that is being pasted.
        link_text = std::exchange(username_text, {});
        form_selected = join_row;
      }
      // Only links have letters, so one can be pasted no matter what is selected.
      if (form_selected == join_row || !is_time)
      {
        if (character == " ") return;
        form_selected = join_row;
        if (link_text.size() < 200) link_text += character;
      }
      else
      {
        form_selected = time_row;
        if (std::exchange(is_time_untouched, false)) time_text.clear();
        is_form_untouched = false;
        if (time_text.size() < 7) time_text += character;
      }
    }

    void copy_link(const std::string &url)
    {
      copied_link = url;
      is_link_copied = copy_to_clipboard(url);
    }

    // ---- Drawing ----

    Element render()
    {
#ifdef _WIN32
      // Every supported version of Windows can show all colours, but FTXUI only expects them from some terminals, and
      // the board is badly discoloured without them. This has to be repeated because it detects the terminal again
      // after starting.
      Terminal::SetColorSupport(Terminal::Color::TrueColor);
#endif
      const auto size{Terminal::Size()};
      const auto board_height{[](const int square) { return square * 8 + (square < 4 ? 1 : 0); }};
      const auto board_width{[](const int square) { return square == 1 ? 26 : square * 16 + (square < 4 ? 2 : 0); }};
      const auto find_square{[&](const int reserved_width)
                             {
                               int square{largest_square};
                               while (square > 1 && (board_height(square) + rows_around_board > size.dimy ||
                                                     board_width(square) + reserved_width > size.dimx))
                                 --square;
                               return square;
                             }};
      // The board matters most, so the sidebar is always smaller, and makes way if there would only be room for letters
      // next to it.
      auto square{find_square(sidebar_gap + smallest_sidebar)};
      const auto lone_square{find_square(0)};
      const auto has_sidebar{square > 1 && (square >= smallest_drawn_square || lone_square < smallest_drawn_square)};
      if (!has_sidebar) square = lone_square;
      const auto width{board_width(square)};
      // This has to be even for the evaluation to have an exact middle.
      const auto sidebar_width{std::min({size.dimx - width - sidebar_gap, std::max(width * 3 / 5, smallest_sidebar),
                                         largest_sidebar}) /
                               2 * 2};
      const auto sidebar_height{square * 8};
      const auto content_width{std::min(width + (has_sidebar ? sidebar_gap + sidebar_width : 0), size.dimx)};

      const auto &last_move{moves.current().uci};
      Elements sidebar{};
      if (is_engine_enabled)
      {
        sidebar.push_back(render_engine(sidebar_width, square < smallest_drawn_square ? 2 : analyzer::maximum_lines));
        sidebar.push_back(text(""));
      }
      sidebar.push_back(render_moves() | yflex);

      auto side{hbox({
        text(std::string(sidebar_gap, ' ')),
        vbox({
          text(""),
          vbox(std::move(sidebar)) | ftxui::size(HEIGHT, EQUAL, sidebar_height),
          filler(),
        }) | ftxui::size(WIDTH, EQUAL, sidebar_width),
      })};
      auto content{hbox({
        filler(),
        vbox({
          hbox({
            vbox({
              render_player(is_flipped),
              board_element({board.pieces, square_index(last_move, 0), square_index(last_move, 2), current_judgement(),
                             is_flipped, square}),
              render_player(!is_flipped),
              filler(),
            }) | ftxui::size(WIDTH, EQUAL, width),
            has_sidebar ? std::move(side) : text(""),
          }),
          // Whatever it says must not change where everything else is.
          render_status(content_width) | ftxui::size(WIDTH, EQUAL, content_width),
        }),
        filler(),
      })};
      auto page{vbox({filler(), std::move(content), filler(), render_controls(size.dimx)}) | color(text_color())};
      if (opened == panel::none) return page;
      Elements layers{std::move(page), render_panel()};
      // The panel can cover the status, but the controls still have something to say.
      if (!message.empty())
        layers.push_back(vbox({
          filler(),
          hbox({filler(), hbox({message.draw(), text(" ")}) | bgcolor(panel_color()) | clear_under,
                filler()}),
          text(""),
        }));
      return dbox(std::move(layers));
    }

    Element render_controls(const int available) const
    {
      const auto has_other_games{std::ranges::any_of(overview->ongoing, [this](const auto &ongoing)
                                                     { return ongoing.id != game.id; })};
      // Only what can be used at the moment, and whether there is something waiting behind it.
      std::vector<std::pair<std::string, bool>> controls{
        {"Info", false},     {"Games", has_other_games}, {"Live", !challenges.empty()},
        {"Puzzle", false},   {"Computer", false},        {"Analyse", false},
        {"Engine", false},   {"Board", false},           {"Flip", false},
      };
      if (can_draw()) controls.emplace_back("Draw", false);
      if (can_resign()) controls.emplace_back("Resign", false);
      if (can_rematch()) controls.emplace_back("Rematch", false);
      if (can_talk()) controls.emplace_back("Talk", has_unread);
      controls.emplace_back("Quit", false);
      const auto measure{[&controls]
                         {
                           std::size_t total{};
                           for (const auto &[name, is_marked] : controls) total += name.size() + (is_marked ? 2 : 1);
                           return total;
                         }};
      // Without enough room, the longest names lose their ends, since the first letter is what matters.
      while (measure() + controls.size() - 1 > static_cast<std::size_t>(std::max(available, 0)))
      {
        auto &longest{std::ranges::max_element(controls, {}, [](const auto &control) { return control.first.size(); })
                        ->first};
        if (longest.size() == 1) break;
        longest.pop_back();
      }
      const auto width{measure()};
      const auto spare{std::max(available - static_cast<int>(width), 0) / static_cast<int>(controls.size())};
      const std::string gap(static_cast<std::size_t>(std::clamp(spare, 1, 3)), ' ');
      Elements parts{filler()};
      for (const auto &[name, is_marked] : controls)
      {
        if (parts.size() > 1) parts.push_back(text(gap));
        parts.push_back(text("^" + name.substr(0, 1)) | color(accent_color()));
        parts.push_back(text(name.substr(1)) | color(Color::RGB(150, 150, 150)));
        if (is_marked) parts.push_back(text("*") | color(accent_color()));
      }
      parts.push_back(filler());
      return hbox(std::move(parts));
    }

    // A player's name, along with their clock if the game is being played.
    Element render_player(const bool is_white) const
    {
      const auto &player{is_white ? game.white : game.black};
      const auto is_live{shown == source::live && live_status.id == game.id && is_live_running()};
      const auto &state{live_status.state};
      const auto starts_white{moves.all_lines().front().positions.front().fen.find(" w ") != std::string::npos};
      const auto is_practice{shown == source::practice};
      const auto is_moving{is_live       ? ((state.moves.size() % 2 == 0) == starts_white) == is_white
                           : is_practice ? is_user_turn() == (is_white == game.user_is_white)
                                         : false};
      // The analysis board has no players, and those of a game are not known until it is connected.
      auto name{text(" " + (player.name.empty() ? std::string{is_white ? "White" : "Black"} : format_player(player)))};
      const auto balance{is_white ? material_balance(board) : -material_balance(board)};
      Elements parts{
        (is_live || is_practice) && !is_moving ? name | color(faint_color()) : name | bold,
        text(balance == 0 ? "" : std::format("  {:+}", balance)) | color(balance < 0 ? loss_color() : win_color()),
        filler(),
      };
      if (is_live && game.speed != "correspondence")
      {
        auto remaining{is_white ? state.white_milliseconds : state.black_milliseconds};
        // Clocks only start once both players have moved.
        if (is_moving && state.moves.size() >= 2)
          remaining -=
            std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - live_status.received_at).count();
        auto element{text(" " + format_clock(remaining) + " ")};
        const auto shade{remaining < 20000 ? loss_color() : is_moving ? accent_color() : faint_color()};
        parts.push_back(is_moving ? element | bold | color(Color::Black) | bgcolor(shade) : element | color(shade));
      }
      return hbox(std::move(parts));
    }

    // A single line for whatever needs attention, which is empty most of the time.
    Element render_status(const int width) const
    {
      const auto notice{[](const std::string &content) { return announcement{content}.draw(); }};
      const auto failure{[](const std::string &content) { return announcement{content, true}.draw(); }};
      const auto typed{" " + input.text()};
      // In front of a panel, it is shown there instead.
      if (!message.empty()) return opened == panel::none ? message.draw() : text("");
      if (!input.error().empty()) return hbox({text(typed + "  ") | bold, text(input.error()) | color(loss_color())});
      if (!input.text().empty())
      {
        const auto space{static_cast<std::size_t>(std::max(width - static_cast<int>(typed.size()), 0))};
        return hbox({text(typed) | bold, faint("_ " + join_fitting(input.candidates(), space < 2 ? 0 : space - 2))});
      }
      if (shown != source::analysis && !is_supported_variant(game.variant) && !game.variant.empty())
        return failure("The variant " + game.variant + " cannot be shown yet");
      if (shown == source::live)
      {
        if (!live_status.error.empty()) return failure(live_status.error);
        if (!live_status.details) return faint(" Connecting to the game");
        if (can_claim_victory()) return notice("Your opponent left, Enter claims the win");
        if (is_draw_offered()) return notice("Your opponent offers a draw, ^Draw accepts");
        if (live_status.claim_at)
          return notice(std::format(
            "Your opponent left, you can claim the win in {}s",
            std::chrono::duration_cast<std::chrono::seconds>(*live_status.claim_at - clock::now()).count() + 1));
      }
      if (talk_notice_until) return notice(talk_notice);
      if (shown == source::practice && !is_user_turn()) return faint(" Stockfish is thinking");
      if (const auto *const offer{can_rematch() ? find_rematch_offer() : nullptr})
        return notice(offer->challenger.name + " wants a rematch, ^Rematch accepts");
      if (const auto state{game_reviewer.snapshot()}; state.is_running())
        return faint(std::format(" Analysing move {} of {}", std::max<std::size_t>(state.evaluated, 1) - 1,
                                 state.positions->size() - 1));
      if (shown == source::puzzle) return render_puzzle_status();
      const auto invite{invites.snapshot()};
      if (invite.is_busy || computer_games.snapshot().is_busy) return faint(" Waiting for Lichess");
      if (!invite.challenged.empty())
        return faint(" Waiting for " + invite.challenged + " to accept, ^Live shows the challenge");
      // Only invites for a rematch come with a side, and those are created without showing the link.
      if (!invite.url.empty() && !invite.options.color.empty())
        return faint(std::string{is_link_copied ? " Link copied - send it" : " There is a link to send"} +
                     " to your opponent, ^Live shows the invite");
      if (invite.is_waiting()) return faint(" Waiting for your friend, ^Live shows the invite");
      if (needs_token) return faint(" Not connected, ^Info connects to Lichess");
      if (!overview->error.empty()) return failure(overview->error);
      return text("");
    }

    Element render_puzzle_status() const
    {
      const auto state{puzzles.snapshot()};
      if (!is_puzzle_over)
      {
        const std::string side{game.user_is_white ? "white" : "black"};
        if (is_puzzle_failed) return faint(" Keep trying for " + side + ", or press ^Resign for the solution");
        return faint(" Find the best move for " + side);
      }
      if (is_puzzle_wanted && state.is_loading) return faint(" Loading the next puzzle");
      std::string rating{};
      if (is_puzzle_rated && state.submitted_id == puzzle.id)
        rating = std::format("  {} ({:+})", state.result.rating, state.result.change);
      return hbox({
        text(is_puzzle_failed ? " Failed" : " Solved") | bold | color(is_puzzle_failed ? loss_color() : win_color()),
        text(rating),
        text(state.error.empty() ? "" : "  " + state.error) | color(loss_color()),
        faint("  Enter for the next puzzle"),
      });
    }

    // A part of the sidebar, with something to say about it on the right of its title.
    static Element card(const std::string &title, Element detail, Element content)
    {
      const std::string padding(card_padding, ' ');
      return vbox({
               text(""),
               hbox({text(padding + title) | bold, filler(), std::move(detail), text(padding)}),
               text(""),
               hbox({text(padding), std::move(content) | flex, text(padding)}) | flex,
               text(""),
             }) |
             bgcolor(card_color());
    }

    // Scores are always shown from the perspective of white.
    int white_score(const bridge::report &report) const { return board.white_to_move ? report.score : -report.score; }
    std::string format_score(const bridge::report &report) const
    {
      const auto score{white_score(report)};
      return report.is_mate ? std::format("{}#{}", score < 0 ? "-" : "", std::abs(score))
                            : std::format("{:+.2f}", score / 100.0);
    }

    // A bar that is filled by the winning chances of white, with a line in the middle where they are equal.
    static Element render_advantage(const double advantage, const int width)
    {
      const std::array<std::string, 9> eighths{" ", "▏", "▎", "▍", "▌", "▋", "▊", "▉", "█"};
      const auto filled{static_cast<int>(std::lround(advantage * width * 8))};
      const auto white{Color::RGB(250, 240, 220)};
      const auto black{Color::RGB(70, 70, 70)};
      Elements cells{};
      for (int index{}; index < width; ++index)
      {
        const auto part{std::clamp(filled - index * 8, 0, 8)};
        // The line runs along the edge that the two cells in the middle share, and leaves them only one other colour.
        if (index == width / 2 - 1 || index == width / 2)
          cells.push_back(text(index == width / 2 ? "▏" : "▕") | color(Color::RGB(220, 50, 47)) |
                          bgcolor(part >= 4 ? white : black));
        else
          cells.push_back(text(eighths.at(static_cast<std::size_t>(part))) | color(white) | bgcolor(black));
      }
      return hbox(std::move(cells));
    }

    Element render_engine(const int width, const int line_count) const
    {
      const auto height{line_count + 2};
      const auto show{[height](Element detail, Element content)
                      {
                        return card("Stockfish", std::move(detail),
                                    std::move(content) | ftxui::size(HEIGHT, EQUAL, height));
                      }};
      if (!can_analyse()) return show(text(""), faint("Variant is not supported"));
      if (!board.has_legal_moves) return show(text(""), faint("The game is over here"));
      const auto &fen{moves.current().fen};
      const auto latest{engine.latest()};
      if (!latest || latest->fen != fen || latest->lines.empty()) return show(text(""), faint("Thinking"));

      const auto &best{latest->lines.front()};
      const auto score{white_score(best)};
      // The same curve that Lichess uses to turn centipawns into winning chances.
      const auto advantage{best.is_mate ? (score > 0 ? 1.0 : 0.0) : 1.0 / (1.0 + std::exp(-0.00368208 * score))};
      Elements rows{
        render_advantage(advantage, width - card_padding * 2),
        text(""),
      };
      for (const auto &line : latest->lines)
      {
        if (rows.size() == static_cast<std::size_t>(height)) break;
        rows.push_back(hbox({
          text(std::format("{:<7}", format_score(line))) | bold,
          text(format_line(fen, line.line, 16)) | color(Color::RGB(165, 165, 165)) | xflex_shrink,
        }));
      }
      return show(hbox({faint(width < 34 ? "" : std::format("depth {}  ", best.depth)), text(format_score(best)) | bold}),
                  vbox(std::move(rows)));
    }

    Element render_moves() const
    {
      Elements rows{};
      int current_row{};
      const auto state{game_reviewer.snapshot()};
      add_moves(rows, 0, current_row, state.covers_start_of(main_line()) ? state.summary.get() : nullptr);
      const auto detail{shown != source::puzzle ? describe_result(game)
                        : is_puzzle_over        ? std::format("Puzzle rated {}", puzzle.rating)
                                                : std::string{is_puzzle_rated ? "Rated puzzle" : "Casual puzzle"}};
      return card("Moves", faint(detail),
                  vbox(std::move(rows)) | focusPosition(0, current_row) | vscroll_indicator | yframe);
    }

    // Adds a line in rows of a white and a black move, with the branch that leaves it below the row that it leaves.
    // Moves of the main line are marked if there is a summary of it.
    void add_moves(Elements &rows, const std::size_t depth, int &current_row, const review::summary *const summary) const
    {
      const auto &lines{moves.all_lines()};
      const auto &line{lines.at(depth)};
      const auto *const branch{depth + 1 < lines.size() ? &lines.at(depth + 1) : nullptr};
      // Games can also start with a move of black.
      const std::size_t offset{lines.front().positions.front().fen.find(" w ") != std::string::npos ? 0U : 1U};
      auto is_branch_added{!branch};
      Elements cells{};
      for (auto index{std::max<std::size_t>(line.first, 1)}; index <= line.last(); ++index)
      {
        const auto half_move{index - 1 + offset};
        const auto is_black{half_move % 2 == 1};
        if (cells.empty())
        {
          for (std::size_t level{}; level < depth; ++level) cells.push_back(text("│ ") | color(accent_color()));
          cells.push_back(faint(std::format("{:>3}. ", half_move / 2 + 1)));
          if (is_black) cells.push_back(faint(std::format("{:<9}", "...")));
        }
        auto content{line.positions.at(index - line.first).san};
        const auto judgement{judgement_at(depth == 0 ? summary : nullptr, index)};
        // The longest moves have no room for a symbol, and are only coloured.
        if (const auto symbol{judgement_symbol(judgement)}; content.size() + symbol.size() <= 8) content += symbol;
        auto cell{text(std::format(" {:<8}", content))};
        if (!branch && index == moves.index())
        {
          cell = cell | bold | color(Color::Black) | bgcolor(accent_color());
          current_row = static_cast<int>(rows.size());
        }
        else if (branch && index >= branch->first)
          cell = cell | color(faint_color());
        else if (judgement != review::judgement::good)
          cell = cell | color(judgement_color(judgement));
        cells.push_back(std::move(cell));
        if (!is_black && index != line.last()) continue;
        rows.push_back(hbox(std::exchange(cells, {})));
        if (is_branch_added || index < branch->first) continue;
        is_branch_added = true;
        add_moves(rows, depth + 1, current_row, summary);
      }
      if (!is_branch_added) add_moves(rows, depth + 1, current_row, summary);
    }

    static std::string judgement_symbol(const review::judgement judgement)
    {
      switch (judgement)
      {
        case review::judgement::inaccuracy: return "?!";
        case review::judgement::mistake: return "?";
        case review::judgement::blunder: return "??";
        default: return {};
      }
    }
    static Color judgement_color(const review::judgement judgement)
    {
      switch (judgement)
      {
        case review::judgement::inaccuracy: return inaccuracy_color();
        case review::judgement::mistake: return mistake_color();
        case review::judgement::blunder: return blunder_color();
        default: return text_color();
      }
    }

    Element render_panel() const
    {
      switch (opened)
      {
        case panel::info: return render_info();
        case panel::games: return render_games();
        case panel::practice: return render_practice();
        case panel::puzzle: return render_puzzle();
        case panel::token: return render_token();
        case panel::review: return render_review();
        case panel::talk: return render_talk();
        default: return render_live();
      }
    }

    // A hint about a key that copies something, which makes way for the result once there is one.
    static Element render_copy_hint(const std::string &hint, const std::optional<bool> &is_copied)
    {
      if (!is_copied) return faint(hint);
      return *is_copied ? text("Copied") | color(accent_color()) : text("Could not copy") | color(loss_color());
    }

    // Esc closes every panel, so it is only part of the hint when it does more than that. It then sits at the right edge,
    // while any other keys stay at the left.
    static Element popup(const int width, Element title, Element detail, Element content, const std::string &hint)
    {
      const auto split{std::min(hint.find("Esc "), hint.size())};
      return popup(width, std::move(title), std::move(detail), std::move(content),
                   hint.empty() ? Element{} : hbox({faint(hint.substr(0, split)), filler(), faint(hint.substr(split))}));
    }

    // Takes a hint of any style, or none at all if it is null. The width is what the content needs, which grows if the hint
    // needs more than that.
    static Element popup(int width, Element title, Element detail, Element content, Element hint)
    {
      constexpr int hint_padding{6};
      if (hint)
      {
        hint->ComputeRequirement();
        width = std::max(width, hint->requirement().min_x + hint_padding);
      }
      Elements rows{
        text(""),
        hbox({text("   "), std::move(title) | bold, filler(), std::move(detail), text("   ")}),
        text(""),
        std::move(content),
        text(""),
      };
      if (hint)
      {
        rows.push_back(hbox({text("   "), std::move(hint) | flex, text("   ")}));
        rows.push_back(text(""));
      }
      return vbox(std::move(rows)) | color(text_color()) | bgcolor(panel_color()) |
             ftxui::size(WIDTH, EQUAL, std::min(width, Terminal::Size().dimx)) | clear_under | center;
    }

    // Adds whatever went wrong below the rows of a panel, which takes up no space otherwise.
    static Element with_error(Elements rows, const std::string &error)
    {
      if (!error.empty())
      {
        rows.push_back(text(""));
        rows.push_back(text("   " + error) | color(loss_color()));
      }
      return vbox(std::move(rows));
    }

    static std::string capitalise(std::string name)
    {
      if (!name.empty()) name.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(name.front())));
      return name;
    }

    // The upper part is about the whole account, and the lower part about one speed at a time.
    Element render_info() const
    {
      constexpr int width{46};
      const auto &user{overview->account};
      if (!user)
        return popup(width, text("Account"), text(""),
                     overview->error.empty() ? faint("   Connecting to Lichess")
                                             : text("   " + overview->error) | color(loss_color()),
                     "Backspace replaces the token");
      const auto shade{[](const int value) { return value < 0 ? loss_color() : value > 0 ? win_color() : faint_color(); }};
      Elements rows{};
      const auto add{[&rows](const std::string &label, const std::string &value, const Color &value_color)
                     {
                       rows.push_back(hbox({text("   " + label + "  "), filler(),
                                            text(value.empty() ? "-" : value) | bold | color(value_color) |
                                              xflex_shrink,
                                            text("   ")}));
                     }};
      for (const auto &rating : user->ratings)
        rows.push_back(hbox({
          text("   " + capitalise(rating.name)),
          filler(),
          rating.games == 0 ? faint("-") : text(std::format("{}{}", rating.value, rating.provisional ? "?" : "")) | bold,
          text(rating.progress == 0 ? std::string(6, ' ') : std::format("{:>+6}", rating.progress)) |
            color(shade(rating.progress)),
          faint(std::format("{:>7}", rating.games)),
          text("   "),
        }));
      rows.push_back(text(""));
      const std::chrono::sys_time<std::chrono::milliseconds> created{std::chrono::milliseconds{user->created_at}};
      add("Member since",
          user->created_at == 0 ? "" : std::format("{:%d/%m/%Y}", std::chrono::floor<std::chrono::days>(created)),
          text_color());
      add("Time played", format_duration(std::chrono::seconds{user->seconds_played}), text_color());
      add("Rated games", std::to_string(user->rated_count), text_color());

      // Everything in the panel other than the ratings.
      constexpr int other_rows{18};
      const auto is_roomy{Terminal::Size().dimy >= other_rows + static_cast<int>(user->ratings.size())};
      if (is_roomy) rows.push_back(text(""));
      rows.push_back(hbox({text("   "), vbox({ftxui::separator()}) | color(faint_color()) | flex, text("   ")}));
      if (is_roomy) rows.push_back(text(""));

      const auto speeds{played_speeds()};
      const auto speed{shown_speed()};
      if (speeds.empty())
        rows.push_back(faint("   No games yet"));
      else
      {
        const auto position{std::ranges::find(speeds, speed) - speeds.begin() + 1};
        rows.push_back(hbox({text("   " + capitalise(speed)) | bold | color(accent_color()), filler(),
                             faint(speeds.size() > 1 ? std::format("{} of {}", position, speeds.size()) : ""),
                             text("   ")}));
        const auto found{std::ranges::find(overview->statistics, speed, &lichess::statistics::speed)};
        const auto is_known{found != overview->statistics.end()};
        const auto statistics{is_known ? *found : lichess::statistics{}};
        const auto streak{statistics.current_streak};
        add("Best win", statistics.best_win.rating == 0 ? "" : format_player(statistics.best_win), text_color());
        add("Average opponent", statistics.average_opponent == 0 ? "" : std::to_string(statistics.average_opponent),
            text_color());
        add("Current streak", !is_known ? "" : streak == 0 ? "0" : std::format("{:+}", streak), shade(streak));
        add("Longest win streak", is_known ? std::to_string(statistics.longest_win_streak) : "", text_color());
      }

      const auto result_count{user->wins + user->draws + user->losses};
      return popup(width, text(user->username),
                   hbox({text(result_count == 0 ? "" : std::format("{:.1f}%  ", 100.0 * user->wins / result_count)),
                         text(std::format("{}W ", user->wins)) | color(win_color()),
                         faint(std::format("{}D ", user->draws)),
                         text(std::format("{}L", user->losses)) | color(loss_color())}),
                   vbox(std::move(rows)),
                   std::string{speeds.size() > 1 ? "Enter changes speed   " : ""} +
                     "Backspace replaces the token");
    }

    static int list_height() { return std::clamp(Terminal::Size().dimy - 12, 4, 24); }

    Element render_games() const
    {
      // There can be thousands of games, so only the rows that fit are made.
      const auto ongoing_count{overview->ongoing.size()};
      const auto finished_count{overview->finished->size()};
      // With both kinds of games there is a title above each and an empty row in between.
      const std::size_t past_start{ongoing_count == 0 ? 0 : ongoing_count + 3};
      const std::string note{!overview->has_all_finished ? "   Loading" : finished_count == 0 ? "   No games yet" : ""};
      const auto total{past_start + finished_count + (note.empty() ? 0 : 1)};
      const auto height{std::min(static_cast<std::size_t>(list_height()), total)};
      const auto selected_row{ongoing_count == 0         ? selected
                              : selected < ongoing_count ? selected + 1
                                                         : selected - ongoing_count + past_start};
      const auto first{total <= height ? 0
                                       : std::min(selected_row < height / 2 ? 0 : selected_row - height / 2,
                                                  total - height)};
      Elements rows{};
      for (auto index{first}; index < std::min(first + height, total); ++index)
      {
        if (index == past_start + finished_count)
          rows.push_back(faint(note));
        else if (index >= past_start)
          rows.push_back(render_game(index - past_start + ongoing_count));
        else if (index == 0 || index + 1 == past_start)
          rows.push_back(faint(index == 0 ? "   Being played" : "   Past"));
        else if (index <= ongoing_count)
          rows.push_back(render_game(index - 1));
        else
          rows.push_back(text(""));
      }
      const auto count{overview->account
                         ? std::max(static_cast<std::size_t>(overview->account->game_count), game_count())
                         : game_count()};
      return popup(67, text("Games"), faint(std::format("{} of {}", game_count() == 0 ? 0 : selected + 1, count)),
                   vbox(std::move(rows)) | ftxui::size(HEIGHT, EQUAL, static_cast<int>(height)),
                   hbox({faint("Enter opens   "), render_copy_hint("Backspace copies a link", is_game_link_copied)}));
    }

    Element render_game(const std::size_t index) const
    {
      const auto &item{*listed_game(index)};
      const auto is_ongoing{item.result == lichess::outcome::ongoing};
      const auto [symbol, shade]{is_ongoing                               ? std::pair{"▸", accent_color()}
                                 : item.result == lichess::outcome::win  ? std::pair{"W", win_color()}
                                 : item.result == lichess::outcome::loss ? std::pair{"L", loss_color()}
                                                                         : std::pair{"D", faint_color()}};
      const auto detail{!is_ongoing         ? format_age(item.created_at)
                        : item.is_user_turn ? std::string{"your move"}
                                            : std::string{"their move"}};
      auto row{hbox({
        text(std::format("   {}  ", symbol)) | color(shade),
        // What the user played as.
        faint(item.user_is_white ? "White  " : "Black  "),
        text(format_player(item.opponent())) | xflex_shrink,
        filler(),
        faint(std::format("  {}{:>11}   ", item.speed, detail)),
      })};
      return index == selected ? row | bgcolor(selection_color()) : row;
    }

    // Something that is changed with the left and right arrows.
    static Element render_choice(const std::string &value, const bool is_selected)
    { return hbox({faint(is_selected ? "‹ " : ""), text(value) | bold, faint(is_selected ? " ›" : "")}); }

    Element render_practice() const
    {
      const auto computer{computer_games.snapshot()};
      if (computer.is_busy)
        return popup(46, text("Computer"), text(""), faint("   Waiting for Lichess"), "");
      const auto row{[this](const int index, const std::string &label, const std::string &value)
                     {
                       const auto is_selected{index == practice_selected};
                       auto element{
                         hbox({text("   " + label), filler(), render_choice(value, is_selected), text("   ")})};
                       return is_selected ? element | bgcolor(selection_color()) : element;
                     }};
      const auto &elo{practice_elos.at(practice_elo)};
      return popup(46, text("Computer"), text(""),
                   with_error({
                     row(opponent_row, "Opponent", is_practice_on_lichess ? "Lichess" : "Built-in Stockfish"),
                     is_practice_on_lichess
                       ? row(strength_row, "Level", std::to_string(practice_level))
                       : row(strength_row, "Elo", elo ? std::to_string(*elo) : "Full strength"),
                     row(side_row, "Your side",
                         practice_side == side::random  ? "Random"
                         : practice_side == side::white ? "White"
                                                        : "Black"),
                   }, is_practice_on_lichess ? computer.error : ""),
                   "Enter starts a game");
    }

    Element render_review() const
    {
      constexpr int width{64};
      constexpr int column_width{21};
      const auto state{game_reviewer.snapshot()};
      const auto show{[](const std::string &detail, Element content, const std::string &hint)
                      { return popup(width, text("Analysis"), faint(detail), std::move(content), hint); }};
      if (is_choosing_review)
      {
        if (const auto obstacle{review_obstacle()}; !obstacle.empty()) return show("", faint("   " + obstacle), "");
        const auto time{review_times.at(review_time)};
        const auto total{std::chrono::ceil<std::chrono::seconds>(time * main_line().size())};
        return show("",
                    vbox({
                      hbox({text("   Time per move"), filler(),
                            render_choice(std::format("{}s", static_cast<double>(time.count()) / 1000.0), true),
                            text("   ")}) |
                        bgcolor(selection_color()),
                      faint(std::format("   Takes up to {} for {} moves",
                                        format_duration(total), main_line().size() - 1)),
                    }),
                    "Enter starts the analysis");
      }
      if (state.has_failed)
        return show("", text("   Stockfish cannot analyse this game") | color(loss_color()),
                    "Enter tries again");
      if (!state.summary)
      {
        const auto total{state.positions ? state.positions->size() : 1};
        return show(std::format("{}%", state.evaluated * 100 / total),
                    hbox({text("   "), gauge(static_cast<float>(state.evaluated) / static_cast<float>(total)) |
                                         color(accent_color()) | flex, text("   ")}),
                    "Backspace stops   Esc continues in the background");
      }

      const auto row{[](const std::string &label, Element white, Element black)
                     {
                       const auto column{[](Element content)
                                         {
                                           return hbox({filler(), std::move(content)}) |
                                                  ftxui::size(WIDTH, EQUAL, column_width);
                                         }};
                       return hbox({faint("   " + label), filler(), column(std::move(white)), column(std::move(black)),
                                    text("   ")});
                     }};
      const auto percentage{[](const std::optional<double> &value)
                            { return value ? text(std::format("{}%", std::lround(*value))) | bold : faint("-"); }};
      const auto count{[](const int value, const Color &shade)
                       { return value == 0 ? faint("0") : text(std::to_string(value)) | bold | color(shade); }};
      const auto loss{[](const std::optional<int> &value)
                      { return value ? text(std::to_string(*value)) | bold : faint("-"); }};
      const auto name{[](const lichess::player &player, const std::string &side)
                      { return text(player.name.empty() ? side : player.name) | bold; }};
      const auto &white{state.summary->white};
      const auto &black{state.summary->black};
      Elements rows{
        row("", name(game.white, "White"), name(game.black, "Black")),
        text(""),
        row("Accuracy", percentage(white.accuracy), percentage(black.accuracy)),
        row("Centipawn loss", loss(white.centipawn_loss), loss(black.centipawn_loss)),
        text(""),
        row("Inaccuracies", count(white.inaccuracies, inaccuracy_color()),
            count(black.inaccuracies, inaccuracy_color())),
        row("Mistakes", count(white.mistakes, mistake_color()), count(black.mistakes, mistake_color())),
        row("Blunders", count(white.blunders, blunder_color()), count(black.blunders, blunder_color())),
        text(""),
      };
      const std::array<std::string, 3> phases{"Opening", "Middlegame", "Endgame"};
      for (std::size_t index{}; index < phases.size(); ++index)
        rows.push_back(row(phases.at(index), percentage(white.phase_accuracies.at(index)),
                           percentage(black.phase_accuracies.at(index))));
      return show(std::format("{} moves, {}s per move", state.positions->size() - 1,
                              static_cast<double>(state.time.count()) / 1000.0), vbox(std::move(rows)),
                  "Enter analyses again");
    }

    static constexpr int talk_width{60};

    // Everything in the chat, followed by what has yet to appear in it.
    Elements talk_rows() const
    {
      constexpr int indentation{2};
      const auto state{talks.snapshot()};
      Elements rows{};
      const auto add{[&rows](const std::string &name, const Color &name_color, const std::string &content,
                             const Color &content_color)
                     {
                       const auto prefix{name.empty() ? std::string{} : name + ": "};
                       auto parts{wrap(prefix + content, talk_width - 6 - indentation)};
                       for (std::size_t index{}; index < parts.size(); ++index)
                       {
                         const auto &part{parts.at(index)};
                         if (index > 0)
                           rows.push_back(text(std::string(3 + indentation, ' ') + part) | color(content_color));
                         else
                         {
                           const auto split{std::min(prefix.size(), part.size())};
                           rows.push_back(hbox({text("   "), text(part.substr(0, split)) | bold | color(name_color),
                                                text(part.substr(split)) | color(content_color)}));
                         }
                       }
                     }};
      for (const auto &line : state.lines)
        if (line.user == "lichess")
          add("", faint_color(), line.text, faint_color());
        else
          add(speaker_name(line), is_from_opponent(line) ? accent_color() : text_color(), line.text, text_color());
      for (const auto &content : state.outgoing) add(overview->account->username, faint_color(), content, faint_color());
      return rows;
    }

    Element render_talk() const
    {
      const auto state{talks.snapshot()};
      auto lines{talk_rows()};
      const auto height{talk_height()};
      const auto count{static_cast<int>(lines.size())};
      const auto last{count - std::clamp(talk_scroll, 0, std::max(count - height, 0))};
      Elements rows{};
      if (lines.empty()) rows.push_back(faint(state.is_loaded ? "   No messages yet" : "   Loading"));
      for (auto index{std::max(last - height, 0)}; index < last; ++index)
        rows.push_back(std::move(lines.at(static_cast<std::size_t>(index))));
      while (static_cast<int>(rows.size()) < height) rows.push_back(text(""));
      rows.push_back(text(""));
      if (game.opponent().is_anonymous)
      {
        rows.push_back(faint("   Lichess does not show apps what anonymous players write."));
        rows.push_back(text(""));
      }
      for (const auto &part : wrap(talk_text + "_", talk_width - 6))
        rows.push_back(hbox({text("   " + part) | bold, filler()}) | bgcolor(selection_color()));
      const auto size{message_size(talk_text)};
      return popup(talk_width, text("Talk"), faint(format_player(game.opponent())),
                   with_error(std::move(rows), state.send_error.empty() ? state.fetch_error : state.send_error),
                   std::string{"Enter sends"} +
                     (size + 20 > longest_message ? std::format("   {} left", longest_message - size) : ""));
    }

    Element render_token() const
    {
      constexpr int width{60};
      constexpr std::size_t visible{24};
      const auto state{tokens.snapshot()};
      if (state.is_checking)
        return popup(width, text("Connect to Lichess"), text(""), faint("   Checking the token"), "");
      std::string dots{};
      for (std::size_t index{}; index < std::min(token_text.size(), visible); ++index) dots += "•";
      return popup(width, text("Connect to Lichess"), text(""),
                   with_error({
                     text("   Games and puzzles need an access token, which is like a"),
                     text("   password for only this program. Lichess creates it on a"),
                     text("   page that Enter opens. Copy it, and paste it here."),
                     text(""),
                     hbox({text("   Token"), filler(), token_text.empty() ? faint("paste it here") : text(dots) | bold,
                           text("   ")}) |
                       bgcolor(selection_color()),
                   }, form_error.empty() ? state.error : form_error),
                   std::string{token_text.empty() ? "Enter opens the page" : "Enter connects"} +
                     (needs_token ? "   Esc continues without" : ""));
    }

    Element render_puzzle() const
    {
      const auto state{puzzles.snapshot()};
      if (is_puzzle_wanted && state.is_loading)
        return popup(46, text("Puzzle"), text(""), faint("   Waiting for Lichess"), "");
      const auto row{[this](const int index, const std::string &label, const std::string &value)
                     {
                       const auto is_selected{index == puzzle_selected};
                       auto element{
                         hbox({text("   " + label), filler(), render_choice(value, is_selected), text("   ")})};
                       return is_selected ? element | bgcolor(selection_color()) : element;
                     }};
      return popup(46, text("Puzzle"), text(""),
                   with_error({
                     row(theme_row, "Theme", puzzle_themes().at(theme_index).name),
                     row(difficulty_row, "Difficulty", puzzle_difficulties().at(difficulty_index).name),
                     row(puzzle_mode_row, "Mode", wants_rated_puzzles ? "Rated" : "Casual"),
                   }, state.error),
                   "Enter starts a puzzle");
    }

    Element render_form_row(const int index, const std::string &label, Element value) const
    {
      auto row{hbox({text("   " + label), filler(), std::move(value), text("   ")})};
      return index == form_selected ? row | bgcolor(selection_color()) : row;
    }

    Element render_live() const
    {
      constexpr int width{60};
      const auto show{[](const std::string &detail, Element content, const std::string &hint)
                      { return popup(width, text("Live"), faint(detail), std::move(content), hint); }};
      const auto notice{[](const std::string &content) { return text("   " + content) | color(accent_color()); }};
      const auto [is_seeking, seek_error]{seeks.snapshot()};
      const auto invite{invites.snapshot()};
      if (is_seeking)
        return show(time_text + (is_rated ? " rated" : " casual"), notice("Finding an opponent"), "Esc stops looking");
      if (invite.is_busy) return show("", faint("   Waiting for Lichess"), "");
      if (!invite.url.empty())
        return popup(width, text("Live"), faint(describe_seek(invite.options)),
                     vbox({
                       text("   " + invite.url) | bold,
                       text(""),
                       render_qr_code(invite.url),
                       text(""),
                       notice(is_link_copied ? "Copied, now send it to your friend or let them scan it."
                                             : "Send this to your friend or let them scan it."),
                       // Only those for a rematch come with a side.
                       faint(invite.options.color.empty() ? "   It starts when they open it, even with this closed."
                                                          : "   They are anonymous, so only a link can reach them."),
                     }),
                     hbox({render_copy_hint("Enter copies again", is_link_copied_again),
                           faint("   Backspace withdraws")}));
      if (!invite.challenged.empty())
        return show(describe_seek(invite.options),
                    vbox({
                      notice("Waiting for " + invite.challenged + " to accept"),
                      faint("   It starts when they do, even with this closed."),
                    }),
                    "Backspace withdraws");
      if (!invite.id.empty())
        return show("", notice("Joined, waiting for the game to start"), "Backspace stops waiting");

      const auto is_mode{form_selected == mode_row};
      const auto is_joining{form_selected == join_row};
      const auto is_naming{form_selected == user_row};
      // The end of a link is what differs, so that is the part to keep in sight.
      constexpr std::size_t visible{34};
      const auto link{link_text.size() > visible ? "…" + link_text.substr(link_text.size() - visible) : link_text};
      const auto &error{!form_error.empty() ? form_error : !seek_error.empty() ? seek_error : invite.error};
      Elements rows{
        render_form_row(time_row, "Time control",
                        text(time_text + (form_selected == time_row ? "_" : "")) | bold),
        render_form_row(mode_row, "Mode", render_choice(is_rated ? "Rated" : "Casual", is_mode)),
        text(""),
        render_form_row(find_row, "Find a random opponent", text("")),
        render_form_row(invite_row, "Create an invite link and QR code", faint("single use")),
        render_form_row(reusable_row, "Copy a reusable link",
                        is_reusable_copied ? text("copied") | color(accent_color())
                                           : faint("they challenge you")),
        render_form_row(join_row, "Use an existing link",
                        link_text.empty() && !is_joining ? faint("paste it here")
                                                         : text(link + (is_joining ? "_" : "")) | bold),
        render_form_row(user_row, "Challenge a user",
                        username_text.empty() && !is_naming
                          ? faint("type their name")
                          : text(username_text + (is_naming ? "_" : "")) | bold),
      };
      add_challenges(rows);
      return show("",
                  with_error(std::move(rows), error),
                  std::string{find_selected_challenge() ? "Enter accepts   Backspace declines"
                              : is_joining && parse_reusable_link(link_text) ? "Enter sends the challenge"
                              : is_joining                  ? "Enter joins the game"
                              : is_naming                   ? "Enter sends the challenge"
                              : form_selected == invite_row || form_selected == reusable_row ? "Enter copies a link"
                                                            : "Enter finds a match"});
    }

    static Element render_qr_code(const std::string &content)
    {
      // Everything else in the panel.
      constexpr std::size_t other_rows{11};
      const auto drawn{draw_qr_code(content)};
      if (drawn.size() + other_rows > static_cast<std::size_t>(Terminal::Size().dimy))
        return faint("   Make the window taller to see the QR code.");
      Elements rows{};
      for (const auto &row : drawn) rows.push_back(text(row));
      return vbox(std::move(rows)) | color(Color::RGB(0, 0, 0)) | bgcolor(Color::RGB(255, 255, 255)) | hcenter;
    }

    // Lists the challenges to the user, as many as fit around the one that is selected.
    void add_challenges(Elements &rows) const
    {
      constexpr int most_shown{5};
      if (challenges.empty()) return;
      const auto count{static_cast<int>(challenges.size())};
      const auto shown_count{std::min(count, most_shown)};
      const auto first{std::clamp(form_selected - form_row_count - most_shown / 2, 0, count - shown_count)};
      rows.push_back(text(""));
      rows.push_back(hbox({faint("   Challenges"), filler(),
                           faint(count > shown_count ? std::format("{} in total", count) : ""), text("   ")}));
      for (int index{first}; index < first + shown_count; ++index)
      {
        const auto &challenge{challenges.at(index)};
        const auto description{describe_challenge(challenge)};
        rows.push_back(render_form_row(form_row_count + index, format_player(challenge.challenger),
                                       is_playable(challenge) ? text(description) : faint(description)));
      }
    }

    source shown{source::analysis};
    // The game that is shown, which is empty for the analysis board.
    lichess::game game{};
    history moves{};
    board_view board{};
    move_input input{};
    bool is_flipped{};
    bool is_engine_enabled{};
    // Shown until the next key press.
    announcement message{};
    announcement previous_message{};
    clock::time_point refused_at{};

    panel opened{panel::none};
    std::shared_ptr<const session::overview> overview{std::make_shared<session::overview>()};
    // Everything is fetched when starting.
    clock::time_point refreshed_at{clock::now()};
    std::size_t selected{};
    std::string selected_id{};
    // What the account panel shows the statistics of, or empty if that was not changed yet.
    std::string chosen_speed{};
    // Whether copying a link to the selected game worked, which is only there until the next key press.
    std::optional<bool> is_game_link_copied{};

    int form_selected{};
    std::string time_text{"10+5"};
    // Whether typing replaces the time, which is the case each time that the panel opens.
    bool is_time_untouched{true};
    bool is_rated{true};
    // Whether the time and mode are still those of the last game that was played, instead of what was last chosen here.
    bool is_form_untouched{true};
    std::string link_text{};
    std::string username_text{};
    bool is_reusable_copied{};
    // Those to the user that they have not answered, from oldest to newest.
    std::vector<lichess::challenge> challenges{};
    // The last error that was seen, to notice new ones.
    std::string invite_error{};
    std::string computer_error{};
    // The game that a rematch was asked for from here, until it starts or is withdrawn or declined.
    std::optional<lichess::game> rematched{};
    std::string form_error{};
    std::string copied_link{};
    bool is_link_copied{};
    // Whether copying it once more worked, which is only there until the next key press.
    std::optional<bool> is_link_copied_again{};

    std::size_t practice_elo{2};
    side practice_side{side::random};
    int practice_selected{};
    // The computer of Lichess, as opposed to the Stockfish of this program.
    bool is_practice_on_lichess{true};
    int practice_level{5};
    // The strength in the game that is being played, as opposed to in the panel.
    std::optional<int> active_elo{};

    std::size_t review_time{1};
    // Whether the panel is about the next analysis, as opposed to the current one.
    bool is_choosing_review{};

    // Whether there is no access token that works.
    bool needs_token{};
    std::string token_text{};

    int puzzle_selected{};
    std::size_t theme_index{};
    std::size_t difficulty_index{2};
    bool wants_rated_puzzles{true};
    // Whether a puzzle that is being fetched should be shown.
    bool is_puzzle_wanted{};
    lichess::puzzle puzzle{};
    std::string puzzle_theme{};
    bool is_puzzle_rated{};
    bool is_puzzle_failed{};
    bool is_puzzle_over{};
    // How many moves of the solution are on the board, including replies.
    std::size_t solved_moves{};
    std::optional<clock::time_point> reply_at{};

    // The game whose chat is followed, or empty if the one on the board has none.
    std::string talk_id{};
    std::string talk_text{};
    // How many rows are below those that are shown.
    int talk_scroll{};
    // How many lines of the chat have been read, and have been shown outside of it.
    struct talk_position
    {
      std::size_t read{};
      std::size_t announced{};
    };
    std::map<std::string, talk_position> talk_progress{};
    bool has_unread{};
    // How many messages the game had reported when the chat was last fetched because of that.
    int known_chat_count{};
    std::string talk_notice{};
    std::optional<clock::time_point> talk_notice_until{};

    session::live_game::status live_status{};
    // A move that has been sent, but not yet confirmed by Lichess, and the number of moves that came before it.
    std::optional<position> pending_move{};
    std::size_t pending_after{};
    clock::time_point resign_requested_at{};

    // Everything below the screen has a thread that posts events to it, so those must be destroyed first.
    lichess::client client;
    ScreenInteractive screen;
    // Stockfish reports in bursts, which must not queue up in front of the keyboard.
    std::atomic<bool> is_redrawing{};
    std::function<void()> redraw;
    analyzer engine;
    practice_engine practice;
    reviewer game_reviewer;
    session::authenticator tokens;
    session::synchronizer account;
    session::event_listener events;
    session::seeker seeks;
    session::inviter invites;
    session::inviter computer_games;
    session::puzzler puzzles;
    session::live_game live;
    session::talker talks;
    session::action_sender actions;
    ticker ticks;
  };
}

void run_dashboard(const std::string &token) { dashboard{token}.run(); }
