#include "lichess.hpp"

#include <atomic>
#include <cctype>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "http.hpp"

namespace
{
  using nlohmann::json;

  // Unlike json::value, these also fall back when the key exists but holds null or another type.
  std::string get_string(const json &object, const char *key, const std::string &fallback = {})
  {
    const auto item{object.find(key)};
    return item != object.end() && item->is_string() ? item->get<std::string>() : fallback;
  }
  int get_integer(const json &object, const char *key)
  {
    const auto item{object.find(key)};
    return item != object.end() && item->is_number() ? item->get<int>() : 0;
  }
  bool get_boolean(const json &object, const char *key)
  {
    const auto item{object.find(key)};
    return item != object.end() && item->is_boolean() && item->get<bool>();
  }
  json get_object(const json &object, const char *key)
  {
    const auto item{object.find(key)};
    return item != object.end() && item->is_object() ? *item : json::object();
  }

  std::int64_t get_long(const json &object, const char *key)
  {
    const auto item{object.find(key)};
    return item != object.end() && item->is_number() ? item->get<std::int64_t>() : 0;
  }

  std::vector<std::string> split_words(const std::string &input)
  {
    std::istringstream stream{input};
    std::vector<std::string> words{};
    for (std::string word{}; stream >> word;) words.push_back(word);
    return words;
  }

  lichess::player parse_player(const json &object)
  {
    const auto level{get_integer(object, "aiLevel")};
    const auto fallback{level > 0 ? "Stockfish level " + std::to_string(level) : std::string{"Anonymous"}};
    const auto name{get_string(get_object(object, "user"), "name", fallback)};
    return {name, get_integer(object, "rating"), level, level == 0 && !object.contains("user")};
  }

  lichess::player parse_streamed_player(const json &object)
  {
    const auto level{get_integer(object, "aiLevel")};
    const auto fallback{level > 0 ? "Stockfish level " + std::to_string(level) : std::string{"Anonymous"}};
    return {get_string(object, "name", fallback), get_integer(object, "rating"), level,
            level == 0 && get_string(object, "id").empty()};
  }

  lichess::challenge parse_challenge(const json &object)
  {
    const auto challenger{get_object(object, "challenger")};
    const auto time_control{get_object(object, "timeControl")};
    lichess::challenge result{};
    result.id = get_string(object, "id");
    result.challenger = {get_string(challenger, "name", "Anonymous"), get_integer(challenger, "rating")};
    result.recipient = get_string(get_object(object, "destUser"), "name");
    result.variant = get_string(get_object(object, "variant"), "key", "standard");
    result.speed = get_string(object, "speed");
    result.color = get_string(object, "color", "random");
    if (get_string(time_control, "type") == "clock") result.limit = get_integer(time_control, "limit");
    result.increment = get_integer(time_control, "increment");
    result.is_rated = get_boolean(object, "rated");
    result.rematch_of = get_string(object, "rematchOf");
    return result;
  }

  // Everything but the color, which is not sent in the same way everywhere.
  std::string format_options(const lichess::seek &options)
  {
    std::string result{"rated=" + std::string{options.is_rated ? "true" : "false"}};
    if (options.limit)
      result += "&clock.limit=" + std::to_string(*options.limit) +
                "&clock.increment=" + std::to_string(options.increment);
    else if (options.days > 0)
      result += "&days=" + std::to_string(options.days);
    if (options.fen.empty()) return result;
    result += "&variant=fromPosition&fen=";
    // Nothing else in a FEN has a meaning in forms.
    for (const auto character : options.fen) result += character == ' ' ? std::string{"%20"} : std::string{character};
    return result;
  }

  std::string encode(const std::string &text)
  {
    std::string result{};
    for (const auto character : text)
    {
      const auto byte{static_cast<unsigned char>(character)};
      result += byte < 0x80 && std::isalnum(byte) != 0 ? std::string{character} : std::format("%{:02X}", byte);
    }
    return result;
  }

  lichess::game_state parse_state(const json &object)
  {
    return {split_words(get_string(object, "moves")), get_long(object, "wtime"),       get_long(object, "btime"),
            get_string(object, "status", "started"),  get_string(object, "winner"),    get_boolean(object, "wdraw"),
            get_boolean(object, "bdraw")};
  }
}

namespace lichess
{
  client::client(std::string access_token) : token{std::move(access_token)} {}

  void client::set_token(const std::string &access_token)
  {
    const std::scoped_lock lock{mutex};
    token = access_token;
  }

  account client::fetch_account(const std::atomic<bool> &cancelled) const
  {
    const auto data{json::parse(send("/api/account", "application/json", cancelled))};
    account result{};
    result.username = get_string(data, "username");
    const auto performances{get_object(data, "perfs")};
    for (const auto *name : {"bullet", "blitz", "rapid", "classical", "correspondence", "puzzle"})
    {
      const auto performance{get_object(performances, name)};
      if (performance.empty()) continue;
      result.ratings.push_back({name, get_integer(performance, "rating"), get_integer(performance, "games"),
                                get_integer(performance, "prog"), get_boolean(performance, "prov")});
    }
    const auto count{get_object(data, "count")};
    result.wins = get_integer(count, "win");
    result.draws = get_integer(count, "draw");
    result.losses = get_integer(count, "loss");
    result.game_count = get_integer(count, "all");
    result.rated_count = get_integer(count, "rated");
    result.created_at = get_long(data, "createdAt");
    result.seconds_played = get_long(get_object(data, "playTime"), "total");
    return result;
  }

  std::vector<statistics> client::fetch_statistics(const account &user, const std::atomic<bool> &cancelled) const
  {
    std::vector<statistics> results{};
    for (const auto &rating : user.ratings)
    {
      if (!rating.is_played()) continue;
      const auto data{
        json::parse(send("/api/user/" + user.username + "/perf/" + rating.name, "application/json", cancelled))};
      const auto stat{get_object(data, "stat")};
      statistics result{};
      result.speed = rating.name;
      const auto wins{get_object(stat, "bestWins")};
      if (const auto items{wins.find("results")}; items != wins.end() && items->is_array())
        for (const auto &item : *items)
          if (const auto value{get_integer(item, "opRating")}; value > result.best_win.rating)
            result.best_win = {get_string(get_object(item, "opId"), "name", "Anonymous"), value};
      result.average_opponent = get_integer(get_object(stat, "count"), "opAvg");
      const auto streaks{get_object(stat, "resultStreak")};
      const auto win_streak{get_object(streaks, "win")};
      const auto won{get_integer(get_object(win_streak, "cur"), "v")};
      const auto lost{get_integer(get_object(get_object(streaks, "loss"), "cur"), "v")};
      result.current_streak = won > 0 ? won : -lost;
      result.longest_win_streak = get_integer(get_object(win_streak, "max"), "v");
      results.push_back(std::move(result));
    }
    return results;
  }

  std::vector<game> client::fetch_ongoing(const std::string &username, const std::atomic<bool> &cancelled) const
  {
    const auto data{json::parse(send("/api/account/playing?nb=50", "application/json", cancelled))};
    std::vector<game> games{};
    for (const auto &item : data.at("nowPlaying"))
    {
      game result{};
      result.id = get_string(item, "gameId");
      result.speed = get_string(item, "speed");
      result.variant = get_string(get_object(item, "variant"), "key", "standard");
      result.user_is_white = get_string(item, "color") == "white";
      const auto opponent{get_object(item, "opponent")};
      (result.user_is_white ? result.white : result.black) = {username, 0};
      (result.user_is_white ? result.black : result.white) = {get_string(opponent, "username", "Anonymous"),
                                                              get_integer(opponent, "rating")};
      result.fen = get_string(item, "fen");
      result.last_move = get_string(item, "lastMove");
      result.is_user_turn = get_boolean(item, "isMyTurn");
      games.push_back(std::move(result));
    }
    return games;
  }

  std::vector<game> client::fetch_finished(const std::string &username, const int count,
                                           const std::int64_t until, const std::atomic<bool> &cancelled) const
  {
    std::istringstream lines{send("/api/games/user/" + username + "?max=" + std::to_string(count) +
                                    (until > 0 ? "&until=" + std::to_string(until) : "") +
                                    "&finished=true&ongoing=false&moves=true&opening=true",
                                  "application/x-ndjson", cancelled)};
    std::vector<game> games{};
    for (std::string line{}; std::getline(lines, line);)
    {
      if (line.empty()) continue;
      const auto item{json::parse(line)};
      game result{};
      result.id = get_string(item, "id");
      result.speed = get_string(item, "speed");
      result.variant = get_string(item, "variant", "standard");
      result.status = get_string(item, "status");
      result.opening = get_string(get_object(item, "opening"), "name");
      result.created_at = get_long(item, "createdAt");
      if (const auto time_control{get_object(item, "clock")}; !time_control.empty())
      {
        result.limit = get_integer(time_control, "initial");
        result.increment = get_integer(time_control, "increment");
      }
      result.days = get_integer(item, "daysPerTurn");
      result.is_rated = get_boolean(item, "rated");
      const auto players{get_object(item, "players")};
      result.white = parse_player(get_object(players, "white"));
      result.black = parse_player(get_object(players, "black"));
      result.user_is_white = result.white.name == username;
      const auto winner{get_string(item, "winner")};
      result.result = winner.empty()                                ? outcome::draw
                      : (winner == "white") == result.user_is_white ? outcome::win
                                                                    : outcome::loss;
      result.fen = get_string(item, "initialFen");
      result.moves = split_words(get_string(item, "moves"));
      games.push_back(std::move(result));
    }
    return games;
  }

  void client::stream_events(const std::function<void(const std::string &, bool)> &on_game,
                             const std::function<void(const challenge &, bool)> &on_challenge,
                             const std::atomic<bool> &cancelled) const
  {
    send("/api/stream/event", "application/x-ndjson", cancelled, {},
         [&on_game, &on_challenge](const std::string &line)
         {
           const auto event{json::parse(line)};
           const auto type{get_string(event, "type")};
           if (type == "gameStart" || type == "gameFinish")
             on_game(get_string(get_object(event, "game"), "gameId"), type == "gameStart");
           else if (type == "challenge" || type == "challengeCanceled" || type == "challengeDeclined")
             on_challenge(parse_challenge(get_object(event, "challenge")), type == "challenge");
         });
  }

  std::vector<challenge> client::fetch_challenges(const std::atomic<bool> &cancelled) const
  {
    const auto data{json::parse(send("/api/challenge", "application/json", cancelled))};
    std::vector<challenge> results{};
    for (const auto *const direction : {"in", "out"})
      for (const auto &item : data.at(direction)) results.push_back(parse_challenge(item));
    return results;
  }

  void client::stream_game(const std::string &id, const std::string &username,
                           const std::function<void(const game_update &)> &on_update,
                           const std::atomic<bool> &cancelled) const
  {
    send("/api/board/game/stream/" + id, "application/x-ndjson", cancelled, {},
         [&](const std::string &line)
         {
           const auto event{json::parse(line)};
           const auto type{get_string(event, "type")};
           game_update update{};
           if (type == "gameFull")
           {
             game details{};
             details.id = id;
             details.speed = get_string(event, "speed");
             details.variant = get_string(get_object(event, "variant"), "key", "standard");
             details.created_at = get_long(event, "createdAt");
             // Unlike everywhere else, these are in milliseconds.
             if (const auto time_control{get_object(event, "clock")}; !time_control.empty())
             {
               details.limit = get_integer(time_control, "initial") / 1000;
               details.increment = get_integer(time_control, "increment") / 1000;
             }
             details.days = get_integer(event, "daysPerTurn");
             details.is_rated = get_boolean(event, "rated");
             details.white = parse_streamed_player(get_object(event, "white"));
             details.black = parse_streamed_player(get_object(event, "black"));
             details.user_is_white = details.white.name == username;
             const auto initial{get_string(event, "initialFen")};
             details.fen = initial == "startpos" ? std::string{} : initial;
             update.details = std::move(details);
             update.state = parse_state(get_object(event, "state"));
           }
           else if (type == "gameState")
             update.state = parse_state(event);
           else if (type == "opponentGone")
             update.claim_seconds = get_boolean(event, "gone") ? get_integer(event, "claimWinInSeconds") : -1;
           else if (type == "chatLine" && get_string(event, "room") == "player")
             update.has_chat = true;
           else
             return;
           on_update(update);
         });
  }

  void client::stream_seek(const seek &options, const std::atomic<bool> &cancelled) const
  {
    send("/api/board/seek", "application/x-ndjson", cancelled,
         "rated=" + std::string{options.is_rated ? "true" : "false"} + "&time=" + std::to_string(options.limit.value_or(0) / 60) +
           "&increment=" + std::to_string(options.increment),
         [](const std::string &) {});
  }

  invite client::create_invite(const seek &options, const std::atomic<bool> &cancelled) const
  {
    const auto data{
      json::parse(send("/api/challenge/open", "application/json", cancelled, format_options(options)))};
    return {get_string(data, "id"), get_string(data, "url")};
  }

  void client::join_invite(const std::string &id, const std::string &color, const std::atomic<bool> &cancelled) const
  {
    send("/api/challenge/" + id + "/accept" + (color.empty() ? "" : "?color=" + color), "application/json", cancelled,
         "");
  }

  std::string client::start_computer_game(const int level, const seek &options,
                                          const std::atomic<bool> &cancelled) const
  {
    const auto data{json::parse(send("/api/challenge/ai", "application/json", cancelled,
                                     format_options(options) + "&level=" + std::to_string(level) +
                                       (options.color.empty() ? "" : "&color=" + options.color)))};
    return get_string(data, "id");
  }

  void client::cancel_invite(const std::string &id, const std::atomic<bool> &cancelled) const
  { send("/api/challenge/" + id + "/cancel", "application/json", cancelled, ""); }

  std::string client::challenge_user(const std::string &username, const seek &options,
                                     const std::function<void(const std::string &)> &on_created,
                                     const std::atomic<bool> &cancelled) const
  {
    std::string answer{};
    // Without the stream, the challenge would expire after 20 seconds.
    send("/api/challenge/" + username, "application/x-ndjson", cancelled,
         format_options(options) + "&keepAliveStream=true" +
           (options.color.empty() ? "" : "&color=" + options.color),
         [&](const std::string &line)
         {
           const auto data{json::parse(line)};
           if (const auto id{get_string(data, "id")}; !id.empty()) on_created(id);
           if (const auto done{get_string(data, "done")}; !done.empty()) answer = done;
         });
    return answer;
  }

  void client::decline_challenge(const std::string &id, const std::atomic<bool> &cancelled) const
  { send("/api/challenge/" + id + "/decline", "application/json", cancelled, "reason=generic"); }

  puzzle client::fetch_puzzle(const std::string &theme, const std::string &difficulty,
                              const std::atomic<bool> &cancelled) const
  {
    const auto data{json::parse(
      send("/api/puzzle/batch/" + theme + "?nb=1&difficulty=" + difficulty, "application/json", cancelled))};
    const auto &puzzles{data.at("puzzles")};
    if (puzzles.empty()) throw std::runtime_error("Lichess has no more puzzles like this");
    const auto details{get_object(puzzles.front(), "puzzle")};
    puzzle result{get_string(details, "id"), get_integer(details, "rating"),
                  split_words(get_string(get_object(puzzles.front(), "game"), "pgn")), {}};
    for (const auto &move : details.at("solution")) result.solution.push_back(move.get<std::string>());
    return result;
  }

  puzzle_result client::submit_puzzle(const std::string &theme, const std::string &id, const bool is_solved,
                                      const bool is_rated, const std::atomic<bool> &cancelled) const
  {
    const json solution{{"id", id}, {"win", is_solved}, {"rated", is_rated}};
    const json body{{"solutions", json::array({solution})}};
    const auto data{json::parse(send("/api/puzzle/batch/" + theme + "?nb=0", "application/json", cancelled, body.dump(),
                                     {}, "application/json"))};
    puzzle_result result{get_integer(get_object(data, "glicko"), "rating"), 0};
    if (const auto rounds{data.find("rounds")}; rounds != data.end() && rounds->is_array() && !rounds->empty())
      result.change = get_integer(rounds->front(), "ratingDiff");
    return result;
  }

  std::vector<chat_line> client::fetch_chat(const std::string &id, const std::atomic<bool> &cancelled) const
  {
    std::vector<chat_line> results{};
    for (const auto &item : json::parse(send("/api/board/game/" + id + "/chat", "application/json", cancelled)))
    {
      chat_line line{get_string(item, "user"), get_string(item, "text")};
      // Nobody else should be able to control the terminal.
      std::erase_if(line.text, [](const unsigned char character) { return character < 0x20 || character == 0x7F; });
      results.push_back(std::move(line));
    }
    return results;
  }

  void client::send_chat(const std::string &id, const std::string &text, const std::atomic<bool> &cancelled) const
  { send("/api/board/game/" + id + "/chat", "application/json", cancelled, "room=player&text=" + encode(text)); }

  void client::act(const std::string &id, const std::string &action, const std::atomic<bool> &cancelled) const
  { send("/api/board/game/" + id + "/" + action, "application/json", cancelled, ""); }

  std::string client::send(const std::string &path, const std::string &accept, const std::atomic<bool> &cancelled,
                           const std::optional<std::string> &form,
                           const std::function<void(const std::string &)> &on_line,
                           const std::string &form_type) const
  {
    std::vector<std::string> headers{"Accept: " + accept};
    {
      const std::scoped_lock lock{mutex};
      if (token.empty()) throw token_rejected{"No Lichess account is connected"};
      headers.push_back("Authorization: Bearer " + token);
    }
    if (form) headers.push_back("Content-Type: " + form_type);
    auto response{http_send({"https://lichess.org" + path, headers, form, on_line}, cancelled)};
    if (response.was_cancelled)
    {
      if (on_line) return {};
      throw std::runtime_error("Request cancelled");
    }
    if (response.status == 429) throw rate_limited{};
    if (response.status == 401) throw token_rejected{"Lichess rejected the access token"};
    if (response.status != 200 && response.status != 201)
    {
      auto message{"Lichess responded with status " + std::to_string(response.status)};
      try
      {
        if (const auto reason{get_string(json::parse(response.body), "error")}; !reason.empty()) message = reason;
      }
      catch (const std::exception &)
      {
        // The status alone will have to do.
      }
      throw std::runtime_error(message);
    }
    return std::move(response.body);
  }
}
