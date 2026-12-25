#include "terminal.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <shellapi.h>

interrupt_blocker::interrupt_blocker()
{
  auto *const console{GetStdHandle(STD_INPUT_HANDLE)};
  if (GetConsoleMode(console, &original_mode) == 0) return;
  is_changed = SetConsoleMode(console, original_mode & ~static_cast<DWORD>(ENABLE_PROCESSED_INPUT)) != 0;
}

interrupt_blocker::~interrupt_blocker()
{
  if (is_changed) SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), original_mode);
}

bool open_in_browser(const std::string &url)
{
  // Everything above 32 means that it worked.
  return reinterpret_cast<INT_PTR>(ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

std::filesystem::path settings_directory()
{
  std::wstring value(32767, L'\0');
  const auto length{GetEnvironmentVariableW(L"APPDATA", value.data(), static_cast<DWORD>(value.size()))};
  if (length == 0 || length >= value.size()) return {};
  value.resize(length);
  return std::filesystem::path{value} / "terminal-chess";
}

bool copy_to_clipboard(const std::string &text)
{
  if (OpenClipboard(nullptr) == 0) return false;
  bool is_copied{};
  if (auto *const memory{GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))})
  {
    if (auto *const content{static_cast<wchar_t *>(GlobalLock(memory))})
    {
      *std::ranges::copy(text, content).out = L'\0';
      GlobalUnlock(memory);
      is_copied = EmptyClipboard() != 0 && SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
    }
    // Windows owns the memory once it has been accepted.
    if (!is_copied) GlobalFree(memory);
  }
  CloseClipboard();
  return is_copied;
}
#else
// FTXUI already takes care of this everywhere else.
interrupt_blocker::interrupt_blocker() = default;
interrupt_blocker::~interrupt_blocker() = default;

bool open_in_browser(const std::string &) { return false; }

std::filesystem::path settings_directory()
{
  if (const auto *const settings{std::getenv("XDG_CONFIG_HOME")}; settings && *settings)
    return std::filesystem::path{settings} / "terminal-chess";
  const auto *const home{std::getenv("HOME")};
  return home && *home ? std::filesystem::path{home} / ".config" / "terminal-chess" : std::filesystem::path{};
}

bool copy_to_clipboard(const std::string &) { return false; }
#endif
