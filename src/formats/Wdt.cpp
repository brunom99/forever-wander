#include "formats/Wdt.hpp"

#include "formats/Chunk.hpp"

namespace wow {

int Wdt::tileCount() const {
    int count = 0;
    for (const auto& t : tiles) count += t.present ? 1 : 0;
    return count;
}

std::optional<Wdt> parseWdt(std::span<const uint8_t> bytes) {
    Wdt wdt;
    bool hasMain = false;
    ChunkReader reader(bytes);
    Chunk chunk;
    while (reader.next(chunk)) {
        switch (chunk.id) {
        case fourcc("MPHD"):
            wdt.flags = readAt<uint32_t>(chunk.data, 0);
            break;
        case fourcc("MAIN"):
            // 4096 entrées { uint32 flags; uint32 asyncId; }, bit 0 = la tuile existe.
            hasMain = true;
            for (size_t i = 0; i < wdt.tiles.size(); ++i)
                wdt.tiles[i].present = (readAt<uint32_t>(chunk.data, i * 8) & 1) != 0;
            break;
        case fourcc("MAID"):
            // 4096 entrées de 8 FileDataIDs.
            wdt.hasFileDataIds = true;
            for (size_t i = 0; i < wdt.tiles.size(); ++i) {
                auto& t = wdt.tiles[i];
                size_t o = i * 32;
                t.rootAdt = readAt<uint32_t>(chunk.data, o + 0);
                t.obj0 = readAt<uint32_t>(chunk.data, o + 4);
                t.obj1 = readAt<uint32_t>(chunk.data, o + 8);
                t.tex0 = readAt<uint32_t>(chunk.data, o + 12);
                t.lod = readAt<uint32_t>(chunk.data, o + 16);
                t.mapTexture = readAt<uint32_t>(chunk.data, o + 20);
                t.mapTextureN = readAt<uint32_t>(chunk.data, o + 24);
                t.minimapTexture = readAt<uint32_t>(chunk.data, o + 28);
            }
            break;
        case fourcc("MODF"):
            if (auto list = parseModf(chunk.data); !list.empty()) {
                wdt.globalWmo = list.front();
                wdt.globalWmo->global = true;
            }
            break;
        default:
            break;
        }
    }
    if (!hasMain) return std::nullopt;
    return wdt;
}

} // namespace wow
