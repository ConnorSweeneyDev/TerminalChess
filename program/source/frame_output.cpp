#include "frame_output.hpp"

#include <cstddef>
#include <format>
#include <iostream>
#include <iterator>
#include <streambuf>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <timeapi.h>
#endif

namespace
{
  // FTXUI starts every frame by hiding the cursor.
  constexpr std::string_view frame_start{"\x1b[?25l"};
  constexpr std::string_view row_end{"\r\n"};
  constexpr std::string_view begin_update{"\x1b[?2026h"};
  constexpr std::string_view end_update{"\x1b[?2026l"};

  // The length of what comes before the first row, which moves the cursor back to the top. Rows only have sequences that
  // end in m, for their style.
  std::size_t preamble_length(const std::string_view frame)
  {
    std::size_t length{};
    while (length < frame.size())
    {
      if (frame.at(length) == '\r')
      {
        ++length;
        continue;
      }
      if (!frame.substr(length).starts_with("\x1b[")) break;
      const auto last{frame.find_first_not_of("0123456789;?", length + 2)};
      if (last == std::string_view::npos || frame.at(last) == 'm') break;
      length = last + 1;
    }
    return length;
  }

  std::vector<std::string> split_rows(std::string_view frame)
  {
    std::vector<std::string> rows{};
    while (true)
    {
      const auto end{frame.find(row_end)};
      rows.emplace_back(frame.substr(0, end));
      if (end == std::string_view::npos) return rows;
      frame.remove_prefix(end + row_end.size());
    }
  }
}

frame_output::frame_output()
{
#ifdef _WIN32
  // FTXUI sleeps between frames, which Windows otherwise rounds up to its default timer of about 16 milliseconds.
  timeBeginPeriod(1);
#endif
  std::cout.flush();
  original = std::cout.rdbuf(this);
}

frame_output::~frame_output()
{
  sync();
  std::cout.rdbuf(original);
#ifdef _WIN32
  timeEndPeriod(1);
#endif
}

frame_output::int_type frame_output::overflow(const int_type character)
{
  if (!traits_type::eq_int_type(character, traits_type::eof())) pending += traits_type::to_char_type(character);
  return traits_type::not_eof(character);
}

std::streamsize frame_output::xsputn(const char *characters, const std::streamsize count)
{
  pending.append(characters, static_cast<std::size_t>(count));
  return count;
}

int frame_output::sync()
{
  // FTXUI ends everything it writes with a null character, which terminals ignore.
  std::erase(pending, '\0');
  const auto written{std::exchange(pending, {})};
  if (written.empty()) return 0;
  if (written.starts_with(frame_start)) return write(changes_in(written)) ? 0 : -1;
  // Anything else could change what is on the screen, so the next frame is written in full.
  rows.clear();
  return write(written) ? 0 : -1;
}

std::string frame_output::changes_in(const std::string_view frame)
{
  const auto preamble{preamble_length(frame)};
  auto next{split_rows(frame.substr(preamble))};
  // FTXUI erases every row after the terminal has been resized.
  const auto is_full{next.size() != rows.size() || frame.substr(0, preamble).find("\x1b[2K") != std::string_view::npos};

  std::string output{};
  for (std::size_t index{}; index < next.size(); ++index)
    if (is_full || next.at(index) != rows.at(index))
      std::format_to(std::back_inserter(output), "\x1b[{};1H{}", index + 1, next.at(index));
  rows = std::move(next);
  if (output.empty()) return output;
  return std::format("{}{}{}{}{}", begin_update, frame_start, is_full ? "\x1b[2J" : "", output, end_update);
}

bool frame_output::write(const std::string_view output)
{
  if (output.empty()) return true;
#ifdef _WIN32
  // The C++ streams would divide this into small parts.
  auto *const console{GetStdHandle(STD_OUTPUT_HANDLE)};
  for (std::size_t offset{}; offset < output.size();)
  {
    DWORD written{};
    const auto remaining{static_cast<DWORD>(output.size() - offset)};
    if (WriteFile(console, output.data() + offset, remaining, &written, nullptr) == 0 || written == 0) return false;
    offset += written;
  }
  return true;
#else
  const auto size{static_cast<std::streamsize>(output.size())};
  return original->sputn(output.data(), size) == size && original->pubsync() == 0;
#endif
}
