#include "session.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "lichess.hpp"

namespace
{
  constexpr int page_size{50};
  constexpr std::chrono::seconds poll_interval{10};
  constexpr std::chrono::seconds retry_interval{2};
  constexpr std::chrono::seconds rate_limit_interval{60};
  constexpr std::chrono::seconds pairing_time{15};
  constexpr std::chrono::seconds withdrawal_time{3};
  // How often to look for messages, depending on whether there could be any soon that nothing else reports.
  constexpr std::chrono::seconds active_chat_interval{3};
  constexpr std::chrono::seconds idle_chat_interval{30};
  constexpr std::chrono::minutes chat_active_time{5};
  // Messages take a moment to appear after they are sent.
  constexpr std::chrono::milliseconds confirmation_interval{700};
  constexpr int confirmation_attempts{6};
  // Lichess forgets the oldest messages beyond this many.
  constexpr std::size_t longest_chat{150};

  bool contains(const std::vector<lichess::game> &games, const std::string &id)
  { return std::ranges::find(games, id, &lichess::game::id) != games.end(); }
}

namespace session
{
  synchronizer::synchronizer(const lichess::client &lichess_client, std::function<void()> on_change_callback)
    : client{lichess_client}, on_change{std::move(on_change_callback)}
  {
    worker = std::thread{[this] { work(); }};
  }

  synchronizer::~synchronizer()
  {
    {
      const std::scoped_lock lock{mutex};
      stopping = true;
    }
    wake.notify_one();
    worker.join();
  }

  void synchronizer::refresh()
  {
    {
      const std::scoped_lock lock{mutex};
      wants_everything = true;
    }
    wake.notify_one();
  }

  void synchronizer::retry()
  {
    {
      const std::scoped_lock lock{mutex};
      wants_everything = true;
      is_retrying = true;
    }
    wake.notify_one();
  }

  void synchronizer::check_ongoing()
  {
    {
      const std::scoped_lock lock{mutex};
      wants_ongoing = true;
    }
    wake.notify_one();
  }

  void synchronizer::load_more()
  {
    {
      const std::scoped_lock lock{mutex};
      if (wants_more || state->has_all_finished) return;
      wants_more = true;
    }
    wake.notify_one();
  }

  std::shared_ptr<const overview> synchronizer::snapshot() const
  {
    const std::scoped_lock lock{mutex};
    return state;
  }

  void synchronizer::work()
  {
    while (!stopping)
    {
      std::string error{};
      bool is_rate_limited{};
      bool is_token_rejected{};
      try
      {
        synchronize();
      }
      catch (const lichess::rate_limited &exception)
      {
        error = exception.what();
        is_rate_limited = true;
      }
      catch (const lichess::token_rejected &exception)
      {
        error = exception.what();
        is_token_rejected = true;
      }
      catch (const std::exception &exception)
      {
        error = exception.what();
      }
      if (!error.empty())
      {
        auto next{*snapshot()};
        next.error = error;
        next.is_ongoing_known = false;
        next.is_token_rejected = is_token_rejected;
        publish(next);
      }

      std::unique_lock lock{mutex};
      if (is_rate_limited)
        wake.wait_for(lock, rate_limit_interval, [this] { return stopping || is_retrying; });
      else
        wake.wait_for(
          lock, poll_interval, [&]
          { return stopping || is_retrying || (error.empty() && (wants_everything || wants_ongoing || wants_more)); });
      is_retrying = false;
    }
  }

  void synchronizer::synchronize()
  {
    auto next{*snapshot()};
    bool is_everything{};
    bool is_more{};
    {
      const std::scoped_lock lock{mutex};
      is_everything = std::exchange(wants_everything, false);
      is_more = wants_more;
      wants_ongoing = false;
    }
    try
    {
      if (!next.account || is_everything)
      {
        auto latest{client.fetch_account(stopping)};
        // A new token can belong to another account, which shares nothing with the previous one.
        if (next.account && next.account->username != latest.username) next = {};
        next.account = std::move(latest);
      }
      const auto previous{std::move(next.ongoing)};
      next.ongoing = client.fetch_ongoing(next.account->username, stopping);
      next.is_ongoing_known = true;
      next.is_token_rejected = false;
      next.error.clear();
      publish(next);

      const auto has_ended{std::ranges::any_of(previous, [&next](const auto &game)
                                               { return !contains(next.ongoing, game.id); })};
      if (is_everything || has_ended)
      {
        // A finished game also changes the ratings.
        if (!is_everything) next.account = client.fetch_account(stopping);
        load_page(next, true);
        publish(next);
      }
      if (is_more)
      {
        load_page(next, false);
        const std::scoped_lock lock{mutex};
        wants_more = false;
      }
      if (is_more) publish(next);
      if (is_everything || has_ended)
      {
        load_statistics(next);
        publish(next);
      }
    }
    catch (...)
    {
      // Whatever was not fetched is still needed.
      const std::scoped_lock lock{mutex};
      wants_everything = true;
      throw;
    }
  }

  void synchronizer::load_page(overview &next, const bool is_newest) const
  {
    const auto &known{*next.finished};
    // Several games can start at the same time, so the oldest known game is fetched again rather than excluded.
    const auto until{is_newest || known.empty() ? std::int64_t{} : known.back().created_at};
    const auto page{client.fetch_finished(next.account->username, page_size, until, stopping)};
    auto games{std::make_shared<std::vector<lichess::game>>()};
    std::vector<lichess::game> added{};
    std::ranges::copy_if(page, std::back_inserter(added),
                         [&known](const auto &game) { return !contains(known, game.id); });
    const auto is_last_page{page.size() < static_cast<std::size_t>(page_size)};

    if (!is_newest)
    {
      *games = known;
      games->insert(games->end(), added.begin(), added.end());
      next.has_all_finished = is_last_page || added.empty();
    }
    else if (added.size() == page.size())
    {
      // Nothing overlaps, so there may be a gap between this page and the known games.
      *games = page;
      next.has_all_finished = is_last_page;
    }
    else
    {
      *games = added;
      games->insert(games->end(), known.begin(), known.end());
    }
    next.finished = std::move(games);
  }

  void synchronizer::load_statistics(overview &next) const
  {
    try
    {
      next.statistics = client.fetch_statistics(*next.account, stopping);
    }
    catch (const lichess::rate_limited &)
    {
      throw;
    }
    catch (const lichess::token_rejected &)
    {
      throw;
    }
    catch (const std::exception &)
    {
      // Nothing else depends on these, so the previous ones are good enough until the next refresh.
    }
  }

  void synchronizer::publish(const overview &next)
  {
    {
      const std::scoped_lock lock{mutex};
      state = std::make_shared<overview>(next);
    }
    on_change();
  }

  authenticator::authenticator(std::function<void()> on_change_callback) : on_change{std::move(on_change_callback)}
  {
    worker = std::thread{[this] { work(); }};
  }

  authenticator::~authenticator()
  {
    {
      const std::scoped_lock lock{mutex};
      stopping = true;
    }
    wake.notify_one();
    worker.join();
  }

  void authenticator::check(const std::string &token)
  {
    {
      const std::scoped_lock lock{mutex};
      if (state.is_checking) return;
      wanted = token;
      state = {true, {}};
    }
    wake.notify_one();
  }

  std::optional<std::string> authenticator::take_accepted()
  {
    const std::scoped_lock lock{mutex};
    return std::exchange(accepted, {});
  }

  authenticator::status authenticator::snapshot() const
  {
    const std::scoped_lock lock{mutex};
    return state;
  }

  void authenticator::work()
  {
    while (true)
    {
      std::string token{};
      {
        std::unique_lock lock{mutex};
        wake.wait(lock, [this] { return stopping || wanted; });
        if (stopping) return;
        token = *std::exchange(wanted, {});
      }
      std::string error{};
      try
      {
        lichess::client{token}.fetch_account(stopping);
      }
      catch (const std::exception &exception)
      {
        error = exception.what();
      }
      {
        const std::scoped_lock lock{mutex};
        if (error.empty()) accepted = token;
        state = {false, error};
      }
      on_change();
    }
  }

  event_listener::event_listener(const lichess::client &lichess_client, std::function<void()> on_change_callback)
    : client{lichess_client}, on_change{std::move(on_change_callback)}
  {
    worker = std::thread{[this] { work(); }};
    checker = std::thread{[this] { check(); }};
  }

  event_listener::~event_listener()
  {
    {
      const std::scoped_lock lock{mutex};
      stopping = true;
      cancelled = true;
    }
    wake.notify_all();
    worker.join();
    checker.join();
  }

  void event_listener::restart()
  {
    {
      const std::scoped_lock lock{mutex};
      cancelled = true;
      ++revision;
    }
    wake.notify_all();
  }

  std::vector<std::pair<std::string, bool>> event_listener::take()
  {
    const std::scoped_lock lock{mutex};
    return std::exchange(events, {});
  }

  std::vector<lichess::challenge> event_listener::challenges() const
  {
    const std::scoped_lock lock{mutex};
    return open_challenges;
  }

  void event_listener::dismiss(const std::string &id)
  {
    const std::scoped_lock lock{mutex};
    std::erase_if(open_challenges, [&id](const auto &challenge) { return challenge.id == id; });
    ++revision;
  }

  void event_listener::check()
  {
    std::chrono::seconds delay{poll_interval};
    while (true)
    {
      std::uint64_t requested_revision{};
      {
        std::unique_lock lock{mutex};
        if (wake.wait_for(lock, delay, [this] { return stopping.load(); })) return;
        requested_revision = revision;
      }
      delay = poll_interval;
      try
      {
        auto latest{client.fetch_challenges(stopping)};
        {
          const std::scoped_lock lock{mutex};
          if (revision != requested_revision ||
              std::ranges::equal(latest, open_challenges, {}, &lichess::challenge::id, &lichess::challenge::id))
            continue;
          open_challenges = std::move(latest);
        }
        on_change();
      }
      catch (const lichess::rate_limited &)
      {
        delay = rate_limit_interval;
      }
      catch (const std::exception &)
      {
        // What is known is good enough until the next time.
      }
    }
  }

  void event_listener::work()
  {
    while (true)
    {
      {
        const std::scoped_lock lock{mutex};
        if (stopping) return;
        cancelled = false;
        // Lichess repeats those that are still open.
        open_challenges.clear();
        ++revision;
      }
      std::chrono::seconds delay{retry_interval};
      try
      {
        client.stream_events(
          [this](const std::string &id, const bool is_start)
          {
            {
              const std::scoped_lock lock{mutex};
              events.emplace_back(id, is_start);
              std::erase_if(open_challenges, [&id](const auto &challenge) { return challenge.id == id; });
              ++revision;
            }
            on_change();
          },
          [this](const lichess::challenge &challenge, const bool is_open)
          {
            {
              const std::scoped_lock lock{mutex};
              std::erase_if(open_challenges, [&challenge](const auto &other) { return other.id == challenge.id; });
              if (is_open) open_challenges.push_back(challenge);
              ++revision;
            }
            on_change();
          },
          cancelled);
      }
      catch (const lichess::rate_limited &)
      {
        delay = rate_limit_interval;
      }
      catch (const std::exception &)
      {
        // The synchronizer reports connection problems, and notices games by itself in the meantime.
        delay = poll_interval;
      }
      std::unique_lock lock{mutex};
      wake.wait_for(lock, delay, [this] { return cancelled.load(); });
    }
  }

  seeker::seeker(const lichess::client &lichess_client, std::function<void()> on_change_callback)
    : client{lichess_client}, on_change{std::move(on_change_callback)}
  {
    worker = std::thread{[this] { work(); }};
  }

  seeker::~seeker()
  {
    {
      const std::scoped_lock lock{mutex};
      stopping = true;
      cancelled = true;
    }
    wake.notify_one();
    worker.join();
  }

  void seeker::start(const lichess::seek &options)
  {
    {
      const std::scoped_lock lock{mutex};
      if (state.is_active) return;
      wanted = options;
      cancelled = false;
      state = {true, {}};
    }
    wake.notify_one();
  }

  void seeker::stop()
  {
    {
      const std::scoped_lock lock{mutex};
      cancelled = true;
    }
    wake.notify_one();
  }

  seeker::status seeker::snapshot() const
  {
    const std::scoped_lock lock{mutex};
    return state;
  }

  void seeker::work()
  {
    while (true)
    {
      lichess::seek options{};
      {
        std::unique_lock lock{mutex};
        wake.wait(lock, [this] { return stopping || wanted; });
        if (stopping) return;
        options = *std::exchange(wanted, {});
      }
      std::string error{};
      try
      {
        client.stream_seek(options, cancelled);
      }
      catch (const std::exception &exception)
      {
        error = exception.what();
      }
      {
        // The connection closes both when an opponent is found and when the seek expires, and only the former is
        // followed by a game.
        std::unique_lock lock{mutex};
        if (error.empty() && !wake.wait_for(lock, pairing_time, [this] { return cancelled.load(); }))
          error = "No opponent was found";
        state = {false, cancelled ? std::string{} : error};
      }
      on_change();
    }
  }

  inviter::inviter(const lichess::client &lichess_client, std::function<void()> on_change_callback)
    : client{lichess_client}, on_change{std::move(on_change_callback)}
  {
    worker = std::thread{[this] { work(); }};
  }

  inviter::~inviter()
  {
    {
      std::unique_lock lock{mutex};
      stopping = true;
      cancelled = true;
      wake.notify_all();
      wake.wait_for(lock, withdrawal_time, [this] { return has_stopped; });
      is_overdue = true;
    }
    worker.join();
  }

  void inviter::create(const lichess::seek &options)
  {
    begin({},
          [this, options]
          {
            const auto invite{client.create_invite(options, stopping)};
            // An invite needs two players, and this is one of them.
            client.join_invite(invite.id, options.color, stopping);
            return status{invite.id, invite.url, false, {}, false, {}, options};
          });
  }

  void inviter::join(const std::string &id, const std::string &color)
  {
    // The game can start before Lichess responds, so its ID has to be known from the beginning.
    begin(id,
          [this, id, color]
          {
            client.join_invite(id, color, stopping);
            return status{id, {}, false, {}, false, {}};
          });
  }

  void inviter::challenge(const std::string &username, const lichess::seek &options)
  { begin({}, [this, username, options] { return await_answer(username, options); }); }

  void inviter::decline(const std::string &id)
  {
    begin({},
          [this, id]
          {
            client.decline_challenge(id, stopping);
            return status{};
          });
  }

  inviter::status inviter::await_answer(const std::string &username, const lichess::seek &options)
  {
    std::string id{};
    const auto answer{client.challenge_user(
      username, options,
      [&](const std::string &created_id)
      {
        id = created_id;
        {
          const std::scoped_lock lock{mutex};
          if (generation == running_generation) state = {id, {}, false, {}, false, username, options};
        }
        on_change();
      },
      cancelled)};
    bool is_withdrawn{};
    {
      const std::scoped_lock lock{mutex};
      // Once its game has started, this would abort it.
      const auto is_quitting{stopping && generation == running_generation};
      is_withdrawn = std::exchange(is_withdrawing, false) || is_quitting;
    }
    if (is_withdrawn && answer.empty() && !id.empty())
    {
      client.cancel_invite(id, is_overdue);
      return {};
    }
    // The game starts by itself from here.
    if (answer == "accepted") return {id, {}, false, {}, false, {}};
    if (is_withdrawn || cancelled) return {};
    return {{}, {}, false, username + (answer == "declined" ? " declined the challenge" : " did not answer"), false, {}, {},
            true};
  }

  void inviter::play_computer(const int level, const lichess::seek &options)
  {
    begin({}, [this, level, options]
          { return status{client.start_computer_game(level, options, stopping), {}, false, {}, true, {}}; });
  }

  void inviter::cancel()
  {
    const auto current{snapshot()};
    if (current.is_busy) return;
    if (!current.challenged.empty())
    {
      // The request that is waiting for the answer also withdraws the challenge.
      const std::scoped_lock lock{mutex};
      if (state.challenged.empty()) return;
      state.is_busy = true;
      is_withdrawing = true;
      cancelled = true;
      return;
    }
    if (current.url.empty())
      finish();
    else
      begin(current.id,
            [this, id = current.id]
            {
              client.cancel_invite(id, stopping);
              return status{};
            });
  }

  void inviter::exchange_for(const std::string &id)
  {
    const auto current{snapshot()};
    if (!current.is_waiting()) return;
    const auto accept{[this, id]
                      {
                        client.join_invite(id, {}, stopping);
                        return status{id, {}, false, {}, false, {}};
                      }};
    if (!current.url.empty())
    {
      begin(id,
            [this, accept, previous_id = current.id]
            {
              client.cancel_invite(previous_id, stopping);
              return accept();
            });
      return;
    }
    // The request that is waiting for the answer has to withdraw the challenge before this one can begin.
    const std::scoped_lock lock{mutex};
    if (state.challenged.empty() || wanted) return;
    wanted = accept;
    wanted_generation = ++generation;
    state = {id, {}, true, {}, false, {}};
    is_exchanging = true;
    is_withdrawing = true;
    cancelled = true;
  }

  void inviter::finish()
  {
    const std::scoped_lock lock{mutex};
    state = {};
    is_exchanging = false;
    ++generation;
    // Withdrawing a challenge after it was accepted would abort the game.
    is_withdrawing = false;
    cancelled = true;
  }

  inviter::status inviter::snapshot() const
  {
    const std::scoped_lock lock{mutex};
    return state;
  }

  void inviter::begin(const std::string &id, request next)
  {
    {
      const std::scoped_lock lock{mutex};
      if (state.is_busy || wanted) return;
      wanted = std::move(next);
      wanted_generation = ++generation;
      state = {id, {}, true, {}, false, {}};
    }
    wake.notify_one();
  }

  void inviter::work()
  {
    while (true)
    {
      request next{};
      {
        std::unique_lock lock{mutex};
        wake.wait(lock, [this] { return stopping || wanted; });
        if (stopping)
        {
          has_stopped = true;
          wake.notify_all();
          return;
        }
        next = std::exchange(wanted, {});
        running_generation = wanted_generation;
        is_withdrawing = false;
        is_exchanging = false;
        cancelled = false;
      }
      status result{};
      try
      {
        result = next();
      }
      catch (const std::exception &exception)
      {
        result.error = exception.what();
      }
      {
        const std::scoped_lock lock{mutex};
        // Otherwise the game has already started.
        if (generation == running_generation) state = result;
        // The challenge was accepted before it could be withdrawn, and one game is enough.
        else if (is_exchanging && !result.id.empty())
        {
          wanted = {};
          is_exchanging = false;
          state = result;
        }
      }
      on_change();
    }
  }

  puzzler::puzzler(const lichess::client &lichess_client, std::function<void()> on_change_callback)
    : client{lichess_client}, on_change{std::move(on_change_callback)}
  {
    worker = std::thread{[this] { work(); }};
  }

  puzzler::~puzzler()
  {
    {
      const std::scoped_lock lock{mutex};
      stopping = true;
    }
    wake.notify_one();
    worker.join();
  }

  void puzzler::fetch(const std::string &theme, const std::string &difficulty)
  {
    {
      const std::scoped_lock lock{mutex};
      if (state.is_loading) return;
      state.is_loading = true;
      state.error.clear();
      found.reset();
    }
    enqueue(
      [this, theme, difficulty]
      {
        const auto puzzle{client.fetch_puzzle(theme, difficulty, stopping)};
        const std::scoped_lock lock{mutex};
        found = puzzle;
        state.is_loading = false;
      });
  }

  void puzzler::submit(const std::string &theme, const std::string &id, const bool is_solved, const bool is_rated)
  {
    enqueue(
      [this, theme, id, is_solved, is_rated]
      {
        const auto result{client.submit_puzzle(theme, id, is_solved, is_rated, stopping)};
        const std::scoped_lock lock{mutex};
        state.submitted_id = id;
        state.result = result;
      });
  }

  std::optional<lichess::puzzle> puzzler::take()
  {
    const std::scoped_lock lock{mutex};
    return std::exchange(found, {});
  }

  puzzler::status puzzler::snapshot() const
  {
    const std::scoped_lock lock{mutex};
    return state;
  }

  void puzzler::enqueue(std::function<void()> request)
  {
    {
      const std::scoped_lock lock{mutex};
      queue.push_back(std::move(request));
    }
    wake.notify_one();
  }

  void puzzler::work()
  {
    while (true)
    {
      std::function<void()> next{};
      {
        std::unique_lock lock{mutex};
        wake.wait(lock, [this] { return stopping || !queue.empty(); });
        if (stopping) return;
        next = std::move(queue.front());
        queue.pop_front();
      }
      try
      {
        next();
      }
      catch (const std::exception &exception)
      {
        const std::scoped_lock lock{mutex};
        state.error = exception.what();
        // A puzzle can still be waiting to be fetched when submitting the last one fails.
        if (queue.empty()) state.is_loading = false;
      }
      on_change();
    }
  }

  live_game::live_game(const lichess::client &lichess_client, std::function<void()> on_change_callback)
    : client{lichess_client}, on_change{std::move(on_change_callback)}
  {
    worker = std::thread{[this] { work(); }};
  }

  live_game::~live_game()
  {
    {
      const std::scoped_lock lock{mutex};
      stopping = true;
      cancelled = true;
    }
    wake.notify_one();
    worker.join();
  }

  void live_game::open(const std::string &id, const std::string &username)
  {
    {
      const std::scoped_lock lock{mutex};
      if (state.id == id) return;
      state = {};
      state.id = id;
      user = username;
      wanted = id;
      cancelled = true;
    }
    wake.notify_one();
  }

  live_game::status live_game::snapshot() const
  {
    const std::scoped_lock lock{mutex};
    return state;
  }

  void live_game::work()
  {
    while (true)
    {
      std::string id{};
      std::string username{};
      {
        std::unique_lock lock{mutex};
        wake.wait(lock, [this] { return stopping || wanted; });
        if (stopping) return;
        id = *wanted;
        username = user;
        cancelled = false;
      }
      std::string error{};
      std::chrono::seconds delay{retry_interval};
      try
      {
        client.stream_game(id, username, [&](const lichess::game_update &update) { receive(id, update); }, cancelled);
      }
      catch (const lichess::rate_limited &exception)
      {
        error = exception.what();
        delay = rate_limit_interval;
      }
      catch (const std::exception &exception)
      {
        error = exception.what();
      }

      std::unique_lock lock{mutex};
      if (stopping) return;
      if (wanted != id) continue;
      if (state.details && !state.state.is_running())
      {
        wanted.reset();
        continue;
      }
      state.error = error.empty() ? "Reconnecting to the game" : error;
      lock.unlock();
      on_change();
      lock.lock();
      wake.wait_for(lock, delay, [this, &id] { return stopping || wanted != id; });
    }
  }

  void live_game::receive(const std::string &id, const lichess::game_update &update)
  {
    {
      const std::scoped_lock lock{mutex};
      if (state.id != id) return;
      const auto now{std::chrono::steady_clock::now()};
      state.error.clear();
      if (update.details) state.details = update.details;
      if (update.state)
      {
        state.state = *update.state;
        state.received_at = now;
      }
      if (update.has_chat) ++state.chat_count;
      if (update.claim_seconds)
      {
        state.claim_at.reset();
        if (*update.claim_seconds >= 0) state.claim_at = now + std::chrono::seconds{*update.claim_seconds};
      }
    }
    on_change();
  }

  talker::talker(const lichess::client &lichess_client, std::function<void()> on_change_callback)
    : client{lichess_client}, on_change{std::move(on_change_callback)}
  {
    worker = std::thread{[this] { work(); }};
  }

  talker::~talker()
  {
    {
      const std::scoped_lock lock{mutex};
      stopping = true;
    }
    wake.notify_one();
    worker.join();
  }

  void talker::open(const std::string &id, const std::string &username, const bool is_reported)
  {
    {
      const std::scoped_lock lock{mutex};
      if (state.id == id && has_reports == is_reported) return;
      if (state.id != id)
      {
        state = {};
        state.id = id;
        user = username;
        std::ranges::transform(user, user.begin(), [](const unsigned char character)
                               { return static_cast<char>(std::tolower(character)); });
      }
      has_reports = is_reported;
      active_at = std::chrono::steady_clock::now();
      is_wanted = true;
    }
    wake.notify_one();
  }

  void talker::check()
  {
    {
      const std::scoped_lock lock{mutex};
      is_wanted = true;
    }
    wake.notify_one();
  }

  void talker::send(const std::string &text)
  {
    {
      const std::scoped_lock lock{mutex};
      if (state.id.empty()) return;
      state.outgoing.push_back(text);
      state.send_error.clear();
      active_at = std::chrono::steady_clock::now();
    }
    wake.notify_one();
  }

  talker::status talker::snapshot() const
  {
    const std::scoped_lock lock{mutex};
    return state;
  }

  std::ptrdiff_t talker::count_own(const std::vector<lichess::chat_line> &lines) const
  { return std::ranges::count(lines, user, &lichess::chat_line::user); }

  void talker::confirm(std::optional<unconfirmed> &sent)
  {
    const auto has_appeared{count_own(state.lines) > sent->previous_count || state.lines.size() >= longest_chat};
    if (!has_appeared && ++sent->attempts < confirmation_attempts) return;
    if (!has_appeared) state.send_error = "Lichess did not accept the message";
    state.outgoing.pop_front();
    sent.reset();
  }

  void talker::work()
  {
    std::optional<unconfirmed> sent{};
    std::chrono::milliseconds delay{};
    while (true)
    {
      std::string id{};
      std::optional<std::string> text{};
      {
        std::unique_lock lock{mutex};
        // One at a time and only once the previous messages are known, as nothing else tells which of them are new.
        const auto can_send{[&] { return !sent && state.is_loaded && !state.outgoing.empty(); }};
        const auto is_due{[&] { return stopping || is_wanted || can_send(); }};
        if (state.id.empty())
          wake.wait(lock, is_due);
        else
          wake.wait_for(lock, delay, is_due);
        if (stopping) return;
        is_wanted = false;
        id = state.id;
        if (sent && sent->id != id) sent.reset();
        if (id.empty()) continue;
        if (can_send()) text = state.outgoing.front();
      }
      std::string error{};
      auto is_rate_limited{false};
      std::vector<lichess::chat_line> lines{};
      try
      {
        if (text)
          client.send_chat(id, *text, stopping);
        else
          lines = client.fetch_chat(id, stopping);
      }
      catch (const lichess::rate_limited &exception)
      {
        error = exception.what();
        is_rate_limited = true;
      }
      catch (const std::exception &exception)
      {
        error = exception.what();
      }
      {
        const std::scoped_lock lock{mutex};
        // Another chat has been opened in the meantime.
        if (state.id != id) continue;
        if (text && error.empty())
          sent = unconfirmed{id, count_own(state.lines), 0};
        else if (text)
        {
          state.send_error = error;
          state.outgoing.pop_front();
        }
        else
        {
          state.fetch_error = error;
          if (error.empty())
          {
            if (lines != state.lines) active_at = std::chrono::steady_clock::now();
            state.lines = std::move(lines);
            state.is_loaded = true;
            if (sent) confirm(sent);
          }
        }
        const auto is_active{!has_reports && std::chrono::steady_clock::now() - active_at < chat_active_time};
        delay = is_rate_limited          ? std::chrono::milliseconds{rate_limit_interval}
                : sent && error.empty() ? confirmation_interval
                : is_active             ? std::chrono::milliseconds{active_chat_interval}
                                        : std::chrono::milliseconds{idle_chat_interval};
      }
      on_change();
    }
  }

  action_sender::action_sender(const lichess::client &lichess_client, std::function<void()> on_change_callback)
    : client{lichess_client}, on_change{std::move(on_change_callback)}
  {
    worker = std::thread{[this] { work(); }};
  }

  action_sender::~action_sender()
  {
    {
      const std::scoped_lock lock{mutex};
      stopping = true;
    }
    wake.notify_one();
    worker.join();
  }

  void action_sender::send(const std::string &id, const std::string &action)
  {
    {
      const std::scoped_lock lock{mutex};
      queue.emplace_back(id, action);
    }
    wake.notify_one();
  }

  std::optional<action_sender::failure> action_sender::take_failure()
  {
    const std::scoped_lock lock{mutex};
    return std::exchange(latest_failure, {});
  }

  void action_sender::work()
  {
    while (true)
    {
      std::pair<std::string, std::string> next{};
      {
        std::unique_lock lock{mutex};
        wake.wait(lock, [this] { return stopping || !queue.empty(); });
        if (stopping) return;
        next = queue.front();
        queue.pop_front();
      }
      try
      {
        client.act(next.first, next.second, stopping);
      }
      catch (const std::exception &exception)
      {
        {
          const std::scoped_lock lock{mutex};
          latest_failure = failure{next.second, exception.what()};
        }
        on_change();
      }
    }
  }
}
