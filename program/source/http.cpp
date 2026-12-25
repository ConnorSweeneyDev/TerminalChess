#include "http.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include <curl/curl.h>

namespace
{
  // Lichess sends a single empty line every 7 to 10 seconds to show that a stream is still alive. That is too little for
  // the speed limits of curl, which would end every stream.
  constexpr std::chrono::seconds longest_silence{35};

  struct transfer
  {
    CURL *handle{};
    const http_request &request;
    http_response &response;
    const std::atomic<bool> &cancelled;
    std::string line{};
    std::exception_ptr error{};
    std::chrono::steady_clock::time_point last_received{std::chrono::steady_clock::now()};
    bool is_silent{};
  };

  std::size_t receive(const char *data, const std::size_t size, const std::size_t count, void *user)
  {
    auto &current{*static_cast<transfer *>(user)};
    const auto length{size * count};
    current.last_received = std::chrono::steady_clock::now();
    curl_easy_getinfo(current.handle, CURLINFO_RESPONSE_CODE, &current.response.status);
    if (!current.request.on_line || current.response.status != 200)
    {
      current.response.body.append(data, length);
      return length;
    }
    try
    {
      for (std::size_t index{}; index < length; ++index)
        if (data[index] != '\n')
          current.line.push_back(data[index]);
        else
        {
          if (current.line.find_first_not_of(" \r") != std::string::npos) current.request.on_line(current.line);
          current.line.clear();
        }
    }
    catch (...)
    {
      // Exceptions cannot pass through curl, so end the transfer and rethrow afterwards.
      current.error = std::current_exception();
      return CURL_WRITEFUNC_ERROR;
    }
    return length;
  }

  // Called by curl at least once per second. Returning anything but zero ends the transfer.
  int check_progress(void *user, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
  {
    auto &current{*static_cast<transfer *>(user)};
    if (current.cancelled) return 1;
    current.is_silent =
      current.request.on_line && std::chrono::steady_clock::now() - current.last_received > longest_silence;
    return current.is_silent ? 1 : 0;
  }
}

http_response http_send(const http_request &request, const std::atomic<bool> &cancelled)
{
  static std::once_flag initialized{};
  std::call_once(initialized, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });

  thread_local const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> owner{curl_easy_init(), &curl_easy_cleanup};
  auto *const handle{owner.get()};
  if (!handle) throw std::runtime_error("Failed to create an HTTP request");
  curl_easy_reset(handle);

  curl_slist *list{};
  for (const auto &header : request.headers) list = curl_slist_append(list, header.c_str());
  const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> header_list{list, &curl_slist_free_all};

  http_response response{};
  transfer current{handle, request, response, cancelled};
  curl_easy_setopt(handle, CURLOPT_URL, request.url.c_str());
  curl_easy_setopt(handle, CURLOPT_HTTPHEADER, header_list.get());
  curl_easy_setopt(handle, CURLOPT_USERAGENT, "terminal-chess-client");
  curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, &receive);
  curl_easy_setopt(handle, CURLOPT_WRITEDATA, &current);
  curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, &check_progress);
  curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &current);
  if (request.form)
  {
    curl_easy_setopt(handle, CURLOPT_POSTFIELDSIZE, static_cast<long>(request.form->size()));
    curl_easy_setopt(handle, CURLOPT_COPYPOSTFIELDS, request.form->c_str());
  }
  if (!request.on_line) curl_easy_setopt(handle, CURLOPT_TIMEOUT, 30L);

  const auto code{curl_easy_perform(handle)};
  if (current.error) std::rethrow_exception(current.error);
  if (current.is_silent) throw std::runtime_error("Network error: Lichess stopped responding");
  if (code == CURLE_ABORTED_BY_CALLBACK)
    response.was_cancelled = true;
  else if (code != CURLE_OK)
    throw std::runtime_error(std::string{"Network error: "} + curl_easy_strerror(code));
  curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &response.status);
  return response;
}
