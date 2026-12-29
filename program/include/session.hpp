#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "lichess.hpp"

// Each class here owns a thread that talks to Lichess, so that the interface never waits for the network. They call
// their callback from that thread whenever there is something new to show.
namespace session
{
  struct overview
  {
    std::optional<lichess::account> account{};
    // One for each speed that has been played, which are fetched after everything else.
    std::vector<lichess::statistics> statistics{};
    std::vector<lichess::game> ongoing{};
    // From newest to oldest, growing as more are asked for.
    std::shared_ptr<const std::vector<lichess::game>> finished{std::make_shared<std::vector<lichess::game>>()};
    bool has_all_finished{};
    // False until ongoing games have been fetched, and again whenever fetching them fails.
    bool is_ongoing_known{};
    bool is_token_rejected{};
    std::string error{};
  };

  // Keeps an overview of the account up to date.
  class synchronizer
  {
  public:
    synchronizer(const lichess::client &lichess_client, std::function<void()> on_change_callback);
    ~synchronizer();
    synchronizer(const synchronizer &) = delete;
    synchronizer &operator=(const synchronizer &) = delete;
    synchronizer(synchronizer &&) = delete;
    synchronizer &operator=(synchronizer &&) = delete;

    // Fetches everything again.
    void refresh();
    // As above, but without waiting any longer after an error.
    void retry();
    // Fetches the ongoing games without waiting for the next time that would happen anyway.
    void check_ongoing();
    // Fetches the finished games before the oldest one that is known.
    void load_more();
    std::shared_ptr<const overview> snapshot() const;

  private:
    void work();
    void synchronize();
    void load_page(overview &next, const bool is_newest) const;
    void load_statistics(overview &next) const;
    void publish(const overview &next);

    const lichess::client &client;
    std::function<void()> on_change{};
    std::atomic<bool> stopping{};
    mutable std::mutex mutex{};
    std::condition_variable wake{};
    std::shared_ptr<const overview> state{std::make_shared<overview>()};
    bool wants_everything{true};
    bool is_retrying{};
    bool wants_ongoing{};
    bool wants_more{};
    std::thread worker{};
  };

  // Finds out whether an access token works.
  class authenticator
  {
  public:
    struct status
    {
      bool is_checking{};
      std::string error{};
    };

    explicit authenticator(std::function<void()> on_change_callback);
    ~authenticator();
    authenticator(const authenticator &) = delete;
    authenticator &operator=(const authenticator &) = delete;
    authenticator(authenticator &&) = delete;
    authenticator &operator=(authenticator &&) = delete;

    void check(const std::string &token);
    // The token that was accepted, once.
    std::optional<std::string> take_accepted();
    status snapshot() const;

  private:
    void work();

    std::function<void()> on_change{};
    std::atomic<bool> stopping{};
    mutable std::mutex mutex{};
    std::condition_variable wake{};
    std::optional<std::string> wanted{};
    std::optional<std::string> accepted{};
    status state{};
    std::thread worker{};
  };

  // Listens for games starting and finishing anywhere on the account, and for challenges.
  class event_listener
  {
  public:
    event_listener(const lichess::client &lichess_client, std::function<void()> on_change_callback);
    ~event_listener();
    event_listener(const event_listener &) = delete;
    event_listener &operator=(const event_listener &) = delete;
    event_listener(event_listener &&) = delete;
    event_listener &operator=(event_listener &&) = delete;

    // Listens again, which is needed after the access token has changed.
    void restart();
    // The games that have started (true) or finished (false) since this was last called.
    std::vector<std::pair<std::string, bool>> take();
    // The challenges by and to the user that have not been answered, from oldest to newest.
    std::vector<lichess::challenge> challenges() const;
    // Forgets a challenge, without waiting for Lichess to confirm that it has been answered.
    void dismiss(const std::string &id);

  private:
    void work();
    // Lichess does not report challenges that expire because the challenger left, or that return along with them, so this
    // regularly fetches those that are open.
    void check();

    const lichess::client &client;
    std::function<void()> on_change{};
    std::atomic<bool> stopping{};
    // Ends the current stream, but not the thread.
    std::atomic<bool> cancelled{};
    mutable std::mutex mutex{};
    std::condition_variable wake{};
    std::vector<std::pair<std::string, bool>> events{};
    std::vector<lichess::challenge> open_challenges{};
    // Increases whenever the challenges change, after which a list that was requested earlier is out of date.
    std::uint64_t revision{};
    std::thread worker{};
    std::thread checker{};
  };

  // Looks for an opponent.
  class seeker
  {
  public:
    struct status
    {
      // Remains true after an opponent is found until the game is known to have started.
      bool is_active{};
      std::string error{};
    };

    seeker(const lichess::client &lichess_client, std::function<void()> on_change_callback);
    ~seeker();
    seeker(const seeker &) = delete;
    seeker &operator=(const seeker &) = delete;
    seeker(seeker &&) = delete;
    seeker &operator=(seeker &&) = delete;

    void start(const lichess::seek &options);
    // Also used once the game has started.
    void stop();
    status snapshot() const;

  private:
    void work();

    const lichess::client &client;
    std::function<void()> on_change{};
    std::atomic<bool> cancelled{};
    bool stopping{};
    mutable std::mutex mutex{};
    std::condition_variable wake{};
    std::optional<lichess::seek> wanted{};
    status state{};
    std::thread worker{};
  };

  // Creates invites for other players or joins theirs, challenges users or answers them, and starts games against the computer of Lichess.
  class inviter
  {
  public:
    struct status
    {
      // The invite whose game is being waited for, which is not known yet while one is being created.
      std::string id{};
      // Only set for invites that were created here.
      std::string url{};
      // Whether Lichess has yet to confirm the last request.
      bool is_busy{};
      std::string error{};
      // Whether the game does not have to be waited for, since the computer is always ready.
      bool has_started{};
      // The user who has yet to answer a challenge that was sent from here.
      std::string challenged{};
      // What an invite or a challenge that was created here is for.
      lichess::seek options{};
      // Whether the error is only that a user did not accept a challenge.
      bool is_turned_down{};

      bool is_waiting() const { return !id.empty() && !is_busy; }
    };

    inviter(const lichess::client &lichess_client, std::function<void()> on_change_callback);
    // Withdraws a challenge that has not been answered, unless that takes too long.
    ~inviter();
    inviter(const inviter &) = delete;
    inviter &operator=(const inviter &) = delete;
    inviter(inviter &&) = delete;
    inviter &operator=(inviter &&) = delete;

    // These do nothing while another request is busy.
    void create(const lichess::seek &options);
    // Also accepts a challenge.
    void join(const std::string &id, const std::string &color);
    void challenge(const std::string &username, const lichess::seek &options);
    void decline(const std::string &id);
    void play_computer(const int level, const lichess::seek &options);
    // Withdraws an invite or a challenge that was created here, or stops waiting for one that was joined.
    void cancel();
    // Withdraws an invite or a challenge that was created here, and accepts another challenge in its place. If the first
    // one turns out to have been accepted already, that is the one that counts.
    void exchange_for(const std::string &id);
    // Has to be called once the game has started.
    void finish();
    status snapshot() const;

  private:
    // Returns the state to end up in.
    using request = std::function<status()>;
    void begin(const std::string &id, request next);
    status await_answer(const std::string &username, const lichess::seek &options);
    void work();

    const lichess::client &client;
    std::function<void()> on_change{};
    std::atomic<bool> stopping{};
    // Stops waiting for the answer to a challenge.
    std::atomic<bool> cancelled{};
    bool is_withdrawing{};
    // Whether the request that is wanted takes the place of the challenge that is being withdrawn.
    bool is_exchanging{};
    // Whether the thread is done, and whether it has used up the time that it had for that.
    bool has_stopped{};
    std::atomic<bool> is_overdue{};
    // Increases with each request and once a game has started, after which earlier requests have no say in the state.
    std::uint64_t generation{};
    std::uint64_t wanted_generation{};
    std::uint64_t running_generation{};
    mutable std::mutex mutex{};
    std::condition_variable wake{};
    request wanted{};
    status state{};
    std::thread worker{};
  };

  // Fetches puzzles and submits the results.
  class puzzler
  {
  public:
    struct status
    {
      bool is_loading{};
      std::string error{};
      // The last puzzle that was submitted, and what came of it.
      std::string submitted_id{};
      lichess::puzzle_result result{};
    };

    puzzler(const lichess::client &lichess_client, std::function<void()> on_change_callback);
    ~puzzler();
    puzzler(const puzzler &) = delete;
    puzzler &operator=(const puzzler &) = delete;
    puzzler(puzzler &&) = delete;
    puzzler &operator=(puzzler &&) = delete;

    // Does nothing if a puzzle is already being fetched.
    void fetch(const std::string &theme, const std::string &difficulty);
    void submit(const std::string &theme, const std::string &id, const bool is_solved, const bool is_rated);
    // The puzzle that was fetched, once.
    std::optional<lichess::puzzle> take();
    status snapshot() const;

  private:
    void enqueue(std::function<void()> request);
    void work();

    const lichess::client &client;
    std::function<void()> on_change{};
    std::atomic<bool> stopping{};
    mutable std::mutex mutex{};
    std::condition_variable wake{};
    // In order, so that the next puzzle suits the rating after the last one.
    std::deque<std::function<void()>> queue{};
    std::optional<lichess::puzzle> found{};
    status state{};
    std::thread worker{};
  };

  // Follows a single ongoing game.
  class live_game
  {
  public:
    struct status
    {
      std::string id{};
      std::optional<lichess::game> details{};
      lichess::game_state state{};
      std::chrono::steady_clock::time_point received_at{};
      // When victory can be claimed because the opponent has left.
      std::optional<std::chrono::steady_clock::time_point> claim_at{};
      // How many messages have arrived since it was opened.
      int chat_count{};
      std::string error{};
    };

    live_game(const lichess::client &lichess_client, std::function<void()> on_change_callback);
    ~live_game();
    live_game(const live_game &) = delete;
    live_game &operator=(const live_game &) = delete;
    live_game(live_game &&) = delete;
    live_game &operator=(live_game &&) = delete;

    void open(const std::string &id, const std::string &username);
    status snapshot() const;

  private:
    void work();
    void receive(const std::string &id, const lichess::game_update &update);

    const lichess::client &client;
    std::function<void()> on_change{};
    std::atomic<bool> cancelled{};
    bool stopping{};
    mutable std::mutex mutex{};
    std::condition_variable wake{};
    std::optional<std::string> wanted{};
    std::string user{};
    status state{};
    std::thread worker{};
  };

  // Follows the chat of a single game, whether or not it is still being played.
  class talker
  {
  public:
    struct status
    {
      std::string id{};
      std::vector<lichess::chat_line> lines{};
      bool is_loaded{};
      // Messages from here that have not appeared in the chat yet.
      std::deque<std::string> outgoing{};
      // Why the last message was not sent, and why the chat could not be fetched.
      std::string send_error{};
      std::string fetch_error{};
    };

    talker(const lichess::client &lichess_client, std::function<void()> on_change_callback);
    ~talker();
    talker(const talker &) = delete;
    talker &operator=(const talker &) = delete;
    talker(talker &&) = delete;
    talker &operator=(talker &&) = delete;

    // Does nothing if the game is already open. An empty ID closes the chat. New messages have to be looked for more often
    // if nothing reports them.
    void open(const std::string &id, const std::string &username, const bool is_reported);
    // Fetches the chat without waiting for the next time that would happen anyway.
    void check();
    void send(const std::string &text);
    status snapshot() const;

  private:
    // A message that Lichess has received, but that might have been dropped.
    struct unconfirmed
    {
      std::string id{};
      std::ptrdiff_t previous_count{};
      int attempts{};
    };
    void work();
    // How many of the lines are from the user.
    std::ptrdiff_t count_own(const std::vector<lichess::chat_line> &lines) const;
    // Has to be called with the mutex held.
    void confirm(std::optional<unconfirmed> &sent);

    const lichess::client &client;
    std::function<void()> on_change{};
    std::atomic<bool> stopping{};
    mutable std::mutex mutex{};
    std::condition_variable wake{};
    bool is_wanted{};
    bool has_reports{};
    std::chrono::steady_clock::time_point active_at{};
    std::string user{};
    status state{};
    std::thread worker{};
  };

  // Sends moves and other actions in order.
  class action_sender
  {
  public:
    struct failure
    {
      std::string action{};
      std::string error{};
    };

    action_sender(const lichess::client &lichess_client, std::function<void()> on_change_callback);
    ~action_sender();
    action_sender(const action_sender &) = delete;
    action_sender &operator=(const action_sender &) = delete;
    action_sender(action_sender &&) = delete;
    action_sender &operator=(action_sender &&) = delete;

    void send(const std::string &id, const std::string &action);
    // The latest failure since this was last called.
    std::optional<failure> take_failure();

  private:
    void work();

    const lichess::client &client;
    std::function<void()> on_change{};
    std::atomic<bool> stopping{};
    std::mutex mutex{};
    std::condition_variable wake{};
    std::deque<std::pair<std::string, std::string>> queue{};
    std::optional<failure> latest_failure{};
    std::thread worker{};
  };
}
