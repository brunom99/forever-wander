#include "render/Screenshot.hpp"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace wow {

bool writePng(const std::string& path, int width, int height, const uint8_t* rgba) {
    return stbi_write_png(path.c_str(), width, height, 4, rgba, width * 4) != 0;
}

} // namespace wow
