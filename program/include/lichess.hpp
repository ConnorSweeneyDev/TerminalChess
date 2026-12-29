#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace lichess
{
  struct rating
  {
    std::string name{};
    int value{};
    int games{};
    int progress{};
    bool provisional{};

    // Puzzles have a rating as well, but no games.
    bool is_played() const { return name != "puzzle" && games > 0; }
  };

  struct account
  {
    std::string username{};
    std::vector<rating> ratings{};
    int wins{};
    int draws{};
    int losses{};
    int game_count{};
    int rated_count{};
    // Milliseconds since the Unix epoch.
    std::int64_t created_at{};
    std::int64_t seconds_played{};
  };

  struct player
  {
    std::string name{};
    int rating{};
    // The level of the computer of Lichess, or zero for anyone else.
    int level{};
    // Whether they played without an account, in which case the name is only a placeholder.
    bool is_anonymous{};
  };

  // What Lichess knows about the games of the user at one speed.
  struct statistics
  {
    // The same as that of the rating.
    std::string speed{};
    // The opponent with the highest rating that was beaten in a rated game, who has no rating if there is none.
    player best_win{};
    // Zero if there is none.
    int average_opponent{};
    // How many games in a row were won (positive) or lost (negative) most recently.
    int current_streak{};
    int longest_win_streak{};
  };

  enum class outcome { ongoing, win, draw, loss };

  struct game
  {
    std::string id{};
    std::string speed{};
    std::string variant{};
    std::string status{};
    std::string opening{};
    player white{};
    player black{};
    bool user_is_white{true};
    outcome result{outcome::ongoing};
    // Milliseconds since the Unix epoch.
    std::int64_t created_at{};
    // Seconds, which are only there if the game has a clock. Listed ongoing games lack these and the next two until they
    // are streamed.
    std::optional<int> limit{};
    int increment{};
    // How long each move can take without a clock, or zero if that is unlimited.
    int days{};
    bool is_rated{};
    // Finished games have an initial position and moves in SAN; ongoing games only have their current position.
    std::string fen{};
    std::vector<std::string> moves{};
    std::string last_move{};
    bool is_user_turn{};

    const player &opponent() const { return user_is_white ? black : white; }
  };

  // The changing part of a game that is being played.
  struct game_state
  {
    // In UCI notation, from the initial position of the game.
    std::vector<std::string> moves{};
    std::int64_t white_milliseconds{};
    std::int64_t black_milliseconds{};
    std::string status{"started"};
    std::string winner{};
    bool white_offers_draw{};
    bool black_offers_draw{};

    bool is_running() const { return status == "started" || status == "created"; }
  };

  // One message from the stream of a game; only the parts that it contained are set.
  struct game_update
  {
    std::optional<game> details{};
    std::optional<game_state> state{};
    // Seconds until victory can be claimed from an absent opponent, or -1 if they have returned.
    std::optional<int> claim_seconds{};
    // Whether something was written in the chat of the players.
    bool has_chat{};
  };

  struct chat_line
  {
    // The username in lower case, which is "lichess" for messages that nobody wrote.
    std::string user{};
    std::string text{};

    bool operator==(const chat_line &) const = default;
  };

  struct seek
  {
    // Seconds, which are only there if the game has a clock.
    std::optional<int> limit{};
    int increment{};
    bool is_rated{};
    // What to play as, "white" or "black", or empty for either. Seeks for a random opponent ignore this and what follows.
    std::string color{};
    // How long each move can take without a clock, or zero if that is unlimited.
    int days{};
    // Where to start from, or empty for the usual position.
    std::string fen{};
  };

  // An invitation that anyone with its link can accept.
  struct invite
  {
    // Also the ID of the game once it starts.
    std::string id{};
    std::string url{};
  };

  // A game that one user has asked another for.
  struct challenge
  {
    // Also the ID of the game once it starts.
    std::string id{};
    player challenger{};
    // The username of whoever is challenged, or empty if that can be anyone.
    std::string recipient{};
    std::string variant{};
    std::string speed{};
    // What the challenger chose to play as: "white", "black" or "random".
    std::string color{};
    // Seconds, which are only there if the game has a clock.
    std::optional<int> limit{};
    int increment{};
    bool is_rated{};
    // The ID of the game that this is a rematch of, if Lichess knows it as one.
    std::string rematch_of{};
  };

  struct puzzle
  {
    std::string id{};
    int rating{};
    // The game that leads up to it, in SAN from the usual initial position.
    std::vector<std::string> moves{};
    // In UCI notation, starting with a move of the user and followed by the replies to them.
    std::vector<std::string> solution{};
  };

  // What an attempt has done to the puzzle rating of the user.
  struct puzzle_result
  {
    int rating{};
    int change{};
  };

  // Thrown when Lichess asks us to slow down, after which no request should be made for a full minute.
  struct rate_limited : std::runtime_error
  {
    rate_limited() : std::runtime_error{"Rate limited by Lichess, wait a minute"} {}
  };

  // Thrown when the access token is wrong or missing, or has been revoked.
  struct token_rejected : std::runtime_error
  {
    using std::runtime_error::runtime_error;
  };

  // Every function blocks until its request ends or is cancelled.
  class client
  {
  public:
    explicit client(std::string access_token);

    // Used by every request from then on.
    void set_token(const std::string &access_token);

    account fetch_account(const std::atomic<bool> &cancelled) const;
    // Makes a request for each speed that the account has games in.
    std::vector<statistics> fetch_statistics(const account &user, const std::atomic<bool> &cancelled) const;
    std::vector<game> fetch_ongoing(const std::string &username, const std::atomic<bool> &cancelled) const;
    // Fetches the most recent games that started no later than a time in milliseconds, or than now if it is zero.
    std::vector<game> fetch_finished(const std::string &username, const int count, const std::int64_t until,
                                     const std::atomic<bool> &cancelled) const;

    // Reports the ID of each game that starts (true) or finishes (false), and each challenge that is made (true) or
    // withdrawn or declined (false) by or to the user. This includes any that are already there.
    void stream_events(const std::function<void(const std::string &, bool)> &on_game,
                       const std::function<void(const challenge &, bool)> &on_challenge,
                       const std::atomic<bool> &cancelled) const;
    // Fetches the challenges by and to the user that can still be answered, from oldest to newest in both cases.
    std::vector<challenge> fetch_challenges(const std::atomic<bool> &cancelled) const;
    void stream_game(const std::string &id, const std::string &username,
                     const std::function<void(const game_update &)> &on_update,
                     const std::atomic<bool> &cancelled) const;
    // Looks for an opponent until one is found, the seek expires, or it is cancelled.
    void stream_seek(const seek &options, const std::atomic<bool> &cancelled) const;

    // Creates an invite without taking a side in it.
    invite create_invite(const seek &options, const std::atomic<bool> &cancelled) const;
    // Joins an invite, as "white" or "black" or whatever is left if the color is empty. The game starts once both
    // players have done so.
    void join_invite(const std::string &id, const std::string &color, const std::atomic<bool> &cancelled) const;
    // Starts a casual game against the computer of Lichess, which has levels from 1 to 8, and returns its ID.
    std::string start_computer_game(const int level, const seek &options,
                                    const std::atomic<bool> &cancelled) const;
    void cancel_invite(const std::string &id, const std::atomic<bool> &cancelled) const;
    // Challenges a user and waits for their answer, which is "accepted", "declined" or "canceled", or empty if the wait
    // ended without one. The challenge expires soon after that. Its ID is reported as soon as it is known.
    std::string challenge_user(const std::string &username, const seek &options,
                               const std::function<void(const std::string &)> &on_created,
                               const std::atomic<bool> &cancelled) const;
    void decline_challenge(const std::string &id, const std::atomic<bool> &cancelled) const;

    // Fetches a puzzle that the user has not seen before. The difficulty is relative to their rating, from "easiest" to
    // "hardest".
    puzzle fetch_puzzle(const std::string &theme, const std::string &difficulty,
                        const std::atomic<bool> &cancelled) const;
    puzzle_result submit_puzzle(const std::string &theme, const std::string &id, const bool is_solved,
                                const bool is_rated, const std::atomic<bool> &cancelled) const;

    // Fetches what the players of a game have written to each other, from oldest to newest. Lichess leaves out whatever
    // comes from players without an account.
    std::vector<chat_line> fetch_chat(const std::string &id, const std::atomic<bool> &cancelled) const;
    // Lichess also reports success for messages that it drops, such as those that look like spam.
    void send_chat(const std::string &id, const std::string &text, const std::atomic<bool> &cancelled) const;

    // Performs an action such as "move/e2e4" or "resign" in a game.
    void act(const std::string &id, const std::string &action, const std::atomic<bool> &cancelled) const;

  private:
    std::string send(const std::string &path, const std::string &accept, const std::atomic<bool> &cancelled,
                     const std::optional<std::string> &form = {},
                     const std::function<void(const std::string &)> &on_line = {},
                     const std::string &form_type = "application/x-www-form-urlencoded") const;

    mutable std::mutex mutex{};
    std::string token{};
  };
}
