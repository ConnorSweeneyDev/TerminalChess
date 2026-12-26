#pragma once

#include <string>
#include <vector>

// A QR code as rows of block characters, each showing two rows of modules. They have to be drawn in black on white, and
// include enough of a margin for cameras to find it.
std::vector<std::string> draw_qr_code(const std::string &content);
