#pragma once

#include <string>

// Shows the interface until the user quits. Without an access token, it asks for one.
void run_dashboard(const std::string &token);
