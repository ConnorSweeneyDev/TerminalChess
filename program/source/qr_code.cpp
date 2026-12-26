#include "qr_code.hpp"

#include <string>
#include <vector>

#include <qrcodegen.hpp>

std::vector<std::string> draw_qr_code(const std::string &content)
{
  constexpr int margin{2};
  // The least error correction makes for the smallest code, and nothing on a screen gets damaged.
  const auto code{qrcodegen::QrCode::encodeText(content.c_str(), qrcodegen::QrCode::Ecc::LOW)};
  const auto end{code.getSize() + margin};
  std::vector<std::string> rows{};
  for (int y{-margin}; y < end; y += 2)
  {
    std::string row{};
    for (int x{-margin}; x < end; ++x)
    {
      // Anything outside of the code counts as light.
      const auto is_upper_dark{code.getModule(x, y)};
      const auto is_lower_dark{code.getModule(x, y + 1)};
      row += is_upper_dark && is_lower_dark ? "█" : is_upper_dark ? "▀" : is_lower_dark ? "▄" : " ";
    }
    rows.push_back(row);
  }
  return rows;
}
