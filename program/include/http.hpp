#pragma once

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct http_request
{
  std::string url{};
  std::vector<std::string> headers{};
  // Makes the request a POST of URL encoded form data, which may be empty.
  std::optional<std::string> form{};
  // Makes the request last for as long as the server keeps it open, handing over each successful line as it arrives.
  std::function<void(const std::string &)> on_line{};
};

struct http_response
{
  long status{};
  std::string body{};
  bool was_cancelled{};
};

// Blocks until the request ends, or shortly after the cancelled flag becomes true. Connections are reused by each
// thread, which keeps consecutive requests fast.
http_response http_send(const http_request &request, const std::atomic<bool> &cancelled);
