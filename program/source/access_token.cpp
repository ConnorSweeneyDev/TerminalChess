#include "access_token.hpp"

#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <system_error>

#include "terminal.hpp"

const std::string token_creation_page{"https://lichess.org/account/oauth/token/create?scopes[]=challenge:read"
                                      "&scopes[]=challenge:write&scopes[]=puzzle:read&scopes[]=puzzle:write"
                                      "&scopes[]=tournament:read&scopes[]=tournament:write&scopes[]=board:play"
                                      "&scopes[]=engine:read&scopes[]=engine:write&description=Terminal+chess"};

namespace
{
  std::filesystem::path saved_file()
  {
    const auto directory{settings_directory()};
    return directory.empty() ? directory : directory / "token";
  }
}

std::string find_access_token()
{
  const auto file{saved_file()};
  if (file.empty()) return {};
  std::ifstream stream{file};
  std::string token{};
  stream >> token;
  return token;
}

bool save_access_token(const std::string &token)
{
  const auto file{saved_file()};
  if (file.empty()) return false;
  std::error_code error{};
  std::filesystem::create_directories(file.parent_path(), error);
  std::ofstream stream{file, std::ios::trunc};
  // Nobody else should be able to read it. The profiles of Windows already take care of that.
  std::filesystem::permissions(
    file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, error);
  stream << token << '\n';
  stream.close();
  return !stream.fail();
}
