#include "world/ColorGrading.hpp"

#include <algorithm>
#include <cmath>

#include "casc/CascStorage.hpp"
#include "formats/Blp.hpp"

namespace wow {

std::vector<uint8_t> ColorGrading::identity() {
    std::vector<uint8_t> out(kBytes);
    for (uint32_t b = 0; b < kSize; ++b)
        for (uint32_t g = 0; g < kSize; ++g)
            for (uint32_t r = 0; r < kSize; ++r) {
                uint8_t* t = &out[(size_t((b * kSize + g) * kSize + r)) * 4];
                t[0] = uint8_t(r * 255 / (kSize - 1));
                t[1] = uint8_t(g * 255 / (kSize - 1));
                t[2] = uint8_t(b * 255 / (kSize - 1));
                t[3] = 255;
            }
    return out;
}

const std::vector<uint8_t>& ColorGrading::table(uint32_t fileDataId) {
    auto [it, inserted] = tables_.try_emplace(fileDataId);
    if (!inserted) return it->second;
    auto bytes = storage_.read(fileDataId);
    auto blp = bytes ? parseBlp(*bytes) : std::nullopt;
    if (!blp || blp->format != BlpFormat::Rgba8 || blp->mips.empty()) return it->second;
    const BlpMip& mip = blp->mips[0];
    if (mip.width != kSize * kSize || mip.height != kSize || mip.data.size() < kBytes) return it->second;
    // Bande 1024 x 32 -> volume : pixel (b x 32 + r, g).
    std::vector<uint8_t> out(kBytes);
    for (uint32_t b = 0; b < kSize; ++b)
        for (uint32_t g = 0; g < kSize; ++g)
            for (uint32_t r = 0; r < kSize; ++r)
                std::copy_n(&mip.data[(size_t(g) * mip.width + b * kSize + r) * 4], 4,
                            &out[(size_t((b * kSize + g) * kSize + r)) * 4]);
    it->second = std::move(out);
    return it->second;
}

bool ColorGrading::build(const std::array<LightingState::Grading, 4>& grading, std::vector<uint8_t>& out) {
    // Tables lisibles et leurs poids ; reste à l'identité.
    std::array<LightingState::Grading, 4> used{};
    size_t n = 0;
    float total = 0.0f;
    for (const auto& g : grading) {
        if (g.fileDataId == 0 || g.weight <= 0.001f || table(g.fileDataId).empty()) continue;
        used[n++] = g;
        total += g.weight;
    }
    if (total > 1.0f)
        for (size_t i = 0; i < n; ++i) used[i].weight /= total;

    if (built_) {
        bool same = true;
        for (size_t i = 0; i < used.size() && same; ++i)
            same = used[i].fileDataId == last_[i].fileDataId && std::abs(used[i].weight - last_[i].weight) < 0.004f;
        if (same) return false;
    }
    built_ = true;
    last_ = used;

    out = identity();
    if (n == 0) return true;
    std::vector<float> mixed(kBytes, 0.0f);
    float rest = 1.0f;
    for (size_t i = 0; i < n; ++i) {
        const auto& t = table(used[i].fileDataId);
        for (size_t k = 0; k < kBytes; ++k) mixed[k] += float(t[k]) * used[i].weight;
        rest -= used[i].weight;
    }
    rest = std::max(rest, 0.0f);
    for (size_t k = 0; k < kBytes; ++k)
        out[k] = uint8_t(std::clamp(std::lround(mixed[k] + float(out[k]) * rest), 0l, 255l));
    return true;
}

} // namespace wow
