#include "world/LiquidTextures.hpp"

#include <algorithm>
#include <utility>

#include "casc/CascStorage.hpp"
#include "formats/Db2.hpp"

namespace wow {
namespace {

constexpr uint32_t kLiquidTypeXTextureDb2 = 2261065;
// LiquidTypeXTexture (layout 7BEECC7F) : FileDataID, OrderIndex, Type ; LiquidTypeID en relation.
enum Field : uint32_t { kFileDataId = 0, kOrder = 1, kType = 2 };
constexpr uint32_t kHardcodedTexture = 0xFF;  // Type = -1 : image de l'animation (les autres sont procéduraux)
// LiquidType des liquides de base : 1 eau, 2 océan, 3 magma, 4 slime (ordre de LiquidKind).
constexpr uint32_t kBaseTypes[4] = {1, 2, 3, 4};

} // namespace

LiquidFrames loadLiquidFrames(const CascStorage& storage) {
    LiquidFrames frames;
    auto bytes = storage.read(kLiquidTypeXTextureDb2);
    if (!bytes) return frames;
    auto db = Db2::parse(std::move(*bytes));
    if (!db) return frames;
    std::array<std::vector<std::pair<uint32_t, uint32_t>>, 4> ordered;  // (ordre, fdid)
    for (const auto& row : db->rows()) {
        if ((db->get(row, kType) & 0xFF) != kHardcodedTexture) continue;
        const uint32_t type = db->relation(row);
        for (size_t k = 0; k < 4; ++k)
            if (type == kBaseTypes[k]) ordered[k].emplace_back(db->get(row, kOrder), db->get(row, kFileDataId));
    }
    for (size_t k = 0; k < 4; ++k) {
        std::sort(ordered[k].begin(), ordered[k].end());
        for (const auto& [order, fdid] : ordered[k])
            if (fdid) frames[k].push_back(fdid);
    }
    return frames;
}

} // namespace wow
