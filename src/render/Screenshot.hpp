#pragma once
#include <cstdint>
#include <string>

namespace wow {

bool writePng(const std::string& path, int width, int height, const uint8_t* rgba);

} // namespace wow
