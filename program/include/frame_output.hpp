#pragma once

#include <ios>
#include <streambuf>
#include <string>
#include <string_view>
#include <vector>

// Stands in for the buffer of std::cout while the interface is shown. FTXUI writes the whole screen for every frame,
// which is slow enough for the terminal to be seen drawing it. This only passes on the rows that have changed, all at
// once, and asks the terminal not to show them until the last one has arrived.
class frame_output : public std::streambuf
{
public:
  frame_output();
  ~frame_output() override;
  frame_output(const frame_output &) = delete;
  frame_output &operator=(const frame_output &) = delete;
  frame_output(frame_output &&) = delete;
  frame_output &operator=(frame_output &&) = delete;

protected:
  int_type overflow(int_type character) override;
  std::streamsize xsputn(const char *characters, std::streamsize count) override;
  int sync() override;

private:
  std::string changes_in(std::string_view frame);
  bool write(std::string_view output);

  std::streambuf *original{};
  std::string pending{};
  std::vector<std::string> rows{};
};
