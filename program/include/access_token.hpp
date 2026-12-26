#pragma once

#include <string>

// The page of Lichess that creates access tokens, with the permissions of the program already ticked.
extern const std::string token_creation_page;

// The Lichess access token that was saved by an earlier launch, or empty.
std::string find_access_token();
// Saves a token for the current user, and returns whether it worked.
bool save_access_token(const std::string &token);
