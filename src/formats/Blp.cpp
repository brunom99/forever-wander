#include "formats/Blp.hpp"

#include <algorithm>
#include <cstring>

#include "formats/Chunk.hpp"

namespace wow {
namespace {

// En-tête BLP2 :
//   char magic[4]; uint32 version; uint8 colorEncoding, alphaSize, alphaEncoding, hasMips;
//   uint32 width, height; uint32 mipOffsets[16]; uint32 mipSizes[16]; uint32 palette[256];
constexpr size_t kHeaderSize = 20 + 64 + 64 + 1024;
constexpr uint8_t kEncodingPalette = 1;
constexpr uint8_t kEncodingDxt = 2;
constexpr uint8_t kEncodingArgb = 3;

std::vector<uint8_t> decodePalette(std::span<const uint8_t> mip, uint32_t w, uint32_t h, const uint32_t* palette,
                                   uint8_t alphaSize) {
    const size_t pixels = size_t(w) * h;
    std::vector<uint8_t> rgba(pixels * 4, 255);
    const uint8_t* alpha = mip.data() + pixels;
    const size_t alphaBytes = mip.size() > pixels ? mip.size() - pixels : 0;
    for (size_t i = 0; i < pixels && i < mip.size(); ++i) {
        const uint32_t c = palette[mip[i]];  // BGRA
        rgba[i * 4 + 0] = uint8_t(c >> 16);
        rgba[i * 4 + 1] = uint8_t(c >> 8);
        rgba[i * 4 + 2] = uint8_t(c);
        uint8_t a = 255;
        if (alphaSize == 8 && i < alphaBytes) a = alpha[i];
        else if (alphaSize == 4 && i / 2 < alphaBytes) a = uint8_t(((alpha[i / 2] >> ((i % 2) * 4)) & 0xF) * 17);
        else if (alphaSize == 1 && i / 8 < alphaBytes) a = ((alpha[i / 8] >> (i % 8)) & 1) ? 255 : 0;
        rgba[i * 4 + 3] = a;
    }
    return rgba;
}

} // namespace

std::optional<BlpImage> parseBlp(std::span<const uint8_t> bytes) {
    if (bytes.size() < kHeaderSize || std::memcmp(bytes.data(), "BLP2", 4) != 0) return std::nullopt;
    const uint8_t colorEncoding = bytes[8];
    const uint8_t alphaSize = bytes[9] & 0x3F;
    const uint8_t alphaEncoding = bytes[10];
    const uint8_t hasMips = bytes[11];
    const uint32_t width = readAt<uint32_t>(bytes, 12);
    const uint32_t height = readAt<uint32_t>(bytes, 16);
    if (width == 0 || height == 0 || width > 8192 || height > 8192) return std::nullopt;
    uint32_t palette[256];
    std::memcpy(palette, bytes.data() + 148, sizeof(palette));

    BlpImage image;
    image.distanceAlpha = (bytes[9] & 0x40) != 0;
    switch (colorEncoding) {
    case kEncodingDxt:
        image.format = alphaSize == 0 || alphaEncoding == 0 ? BlpFormat::Bc1
                       : alphaEncoding == 1                  ? BlpFormat::Bc2
                                                             : BlpFormat::Bc3;
        break;
    case kEncodingPalette:
    case kEncodingArgb:
    case 4:
        image.format = BlpFormat::Rgba8;
        break;
    default:
        return std::nullopt;
    }

    uint32_t w = width, h = height;
    for (int level = 0; level < 16; ++level) {
        const uint32_t offset = readAt<uint32_t>(bytes, 20 + size_t(level) * 4);
        const uint32_t size = readAt<uint32_t>(bytes, 84 + size_t(level) * 4);
        if (offset == 0 || size == 0 || size_t(offset) + size > bytes.size()) break;
        auto mip = bytes.subspan(offset, size);

        BlpMip out{w, h, {}};
        if (colorEncoding == kEncodingPalette) {
            out.data = decodePalette(mip, w, h, palette, alphaSize);
        } else if (colorEncoding == kEncodingDxt) {
            out.data.assign(mip.begin(), mip.end());
        } else {  // ARGB8888 stocké en BGRA
            out.data.resize(size_t(w) * h * 4);
            for (size_t i = 0; i < size_t(w) * h && i * 4 + 3 < mip.size(); ++i) {
                out.data[i * 4 + 0] = mip[i * 4 + 2];
                out.data[i * 4 + 1] = mip[i * 4 + 1];
                out.data[i * 4 + 2] = mip[i * 4 + 0];
                out.data[i * 4 + 3] = mip[i * 4 + 3];
            }
        }
        image.mips.push_back(std::move(out));

        if (!hasMips || (w == 1 && h == 1)) break;
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    if (image.mips.empty()) return std::nullopt;
    return image;
}

} // namespace wow
