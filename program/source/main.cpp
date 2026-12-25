#include <cstdlib>
#include <exception>
#include <iostream>

#include "access_token.hpp"
#include "dashboard.hpp"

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
