#pragma once

#include <filesystem>
#include <string>

// Makes Ctrl+C arrive as a key press for as long as it exists. Windows would otherwise turn it into an interrupt before
// the program sees it.
class interrupt_blocker
{
public:
  interrupt_blocker();
  ~interrupt_blocker();
  interrupt_blocker(const interrupt_blocker &) = delete;
  interrupt_blocker &operator=(const interrupt_blocker &) = delete;
  interrupt_blocker(interrupt_blocker &&) = delete;
  interrupt_blocker &operator=(interrupt_blocker &&) = delete;

private:
  unsigned long original_mode{};
  bool is_changed{};
};

// Returns whether it worked, which it only can on Windows.
bool open_in_browser(const std::string &url);
// Where the files of this program belong for the current user, which may not exist yet, or empty if that is unknown.
std::filesystem::path settings_directory();
// Returns whether it worked, which it only can on Windows. The text has to be ASCII.
bool copy_to_clipboard(const std::string &text);
