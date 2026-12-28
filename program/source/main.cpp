#include <cstdlib>
#include <exception>
#include <iostream>

#include "access_token.hpp"
#include "dashboard.hpp"

#ifdef _MSC_VER
// Stockfish's search can need more than the 1 MB of stack that Windows gives threads by default.
#pragma comment(linker, "/STACK:8388608")
#endif

int main()
{
  try
  {
    run_dashboard(find_access_token());
    return EXIT_SUCCESS;
  }
  catch (const std::exception &exception)
  {
    std::cerr << exception.what() << '\n';
    return EXIT_FAILURE;
  }
}
