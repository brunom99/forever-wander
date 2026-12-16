// Outil de diagnostic : vérifie la lecture du stockage CASC et des cartes.
//   wowcli [--wow <dossier>] [--product <code>] info
//   wowcli ... maps                   cartes du catalogue (Map.db2) et leur point de départ
//   wowcli ... map <carte>            grille des tuiles d'une carte (ID de Map.db2 ou dossier)
//   wowcli ... adt <carte> <x> <y>    détails d'une tuile
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <tuple>
#include <span>
#include <string>
#include <vector>

#include "casc/CascStorage.hpp"
#include "casc/GameLocator.hpp"
#include "formats/Adt.hpp"
#include "formats/Blp.hpp"
#include "formats/Chunk.hpp"
#include "formats/Db2.hpp"
#include "formats/M2.hpp"
#include "formats/Wmo.hpp"
#include "render/ParticleSystem.hpp"
#include "world/Lighting.hpp"
#include "world/RiverFlow.hpp"
#include "world/ZoneSounds.hpp"
#include "audio/AudioDecoder.hpp"
#include "world/Maps.hpp"
#include "world/Creatures.hpp"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

using namespace wow;

// Décodage CPU d'une mip BLP en RGBA 8 bits (diagnostic).
static std::vector<uint8_t> decodeBlpMip(wow::BlpFormat format, const wow::BlpMip& mip) {
    using wow::BlpFormat;
    const uint32_t w = mip.width, h = mip.height;
    std::vector<uint8_t> out(size_t(w) * h * 4, 0);
    if (format == BlpFormat::Rgba8) {
        std::memcpy(out.data(), mip.data.data(), std::min(out.size(), mip.data.size()));
        return out;
    }
    const size_t blockBytes = format == BlpFormat::Bc1 ? 8 : 16;
    size_t o = 0;
    for (uint32_t by = 0; by < (h + 3) / 4; ++by)
        for (uint32_t bx = 0; bx < (w + 3) / 4; ++bx, o += blockBytes) {
            if (o + blockBytes > mip.data.size()) return out;
            const uint8_t* b = mip.data.data() + o;
            const uint8_t* c = format == BlpFormat::Bc1 ? b : b + 8;
            auto rgb = [](uint16_t v) {
                return std::array<int, 3>{(v >> 11) * 255 / 31, ((v >> 5) & 63) * 255 / 63, (v & 31) * 255 / 31};
            };
            const uint16_t c0 = uint16_t(c[0] | c[1] << 8), c1 = uint16_t(c[2] | c[3] << 8);
            std::array<std::array<int, 4>, 4> pal;
            auto a = rgb(c0), bcol = rgb(c1);
            pal[0] = {a[0], a[1], a[2], 255};
            pal[1] = {bcol[0], bcol[1], bcol[2], 255};
            if (c0 > c1 || format != BlpFormat::Bc1) {
                for (int k = 0; k < 3; ++k) {
                    pal[2][k] = (2 * a[k] + bcol[k]) / 3;
                    pal[3][k] = (a[k] + 2 * bcol[k]) / 3;
                }
                pal[2][3] = pal[3][3] = 255;
            } else {
                for (int k = 0; k < 3; ++k) pal[2][k] = (a[k] + bcol[k]) / 2;
                pal[2][3] = 255;
                pal[3] = {0, 0, 0, 0};
            }
            const uint32_t bits = uint32_t(c[4] | c[5] << 8 | c[6] << 16 | uint32_t(c[7]) << 24);
            int alpha[16];
            for (int i = 0; i < 16; ++i) alpha[i] = 255;
            if (format == BlpFormat::Bc2) {
                for (int i = 0; i < 16; ++i) alpha[i] = ((b[i / 2] >> ((i & 1) * 4)) & 15) * 17;
            } else if (format == BlpFormat::Bc3) {
                int ap[8] = {b[0], b[1]};
                if (b[0] > b[1]) for (int k = 1; k < 7; ++k) ap[k + 1] = ((7 - k) * b[0] + k * b[1]) / 7;
                else {
                    for (int k = 1; k < 5; ++k) ap[k + 1] = ((5 - k) * b[0] + k * b[1]) / 5;
                    ap[6] = 0;
                    ap[7] = 255;
                }
                uint64_t abits = 0;
                for (int k = 0; k < 6; ++k) abits |= uint64_t(b[2 + k]) << (8 * k);
                for (int i = 0; i < 16; ++i) alpha[i] = ap[(abits >> (3 * i)) & 7];
            }
            for (int i = 0; i < 16; ++i) {
                const uint32_t x = bx * 4 + uint32_t(i % 4), y = by * 4 + uint32_t(i / 4);
                if (x >= w || y >= h) continue;
                const auto& p = pal[(bits >> (2 * i)) & 3];
                uint8_t* d = &out[(size_t(y) * w + x) * 4];
                d[0] = uint8_t(p[0]); d[1] = uint8_t(p[1]); d[2] = uint8_t(p[2]);
                d[3] = uint8_t(format == BlpFormat::Bc1 ? p[3] : alpha[i]);
            }
        }
    return out;
}

int main(int argc, char** argv) {
    std::string installPath;  // vide : détection automatique
    std::string product;
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--wow") && i + 1 < argc) installPath = argv[++i];
        else if (!std::strcmp(argv[i], "--product") && i + 1 < argc) product = argv[++i];
        else args.emplace_back(argv[i]);
    }
    if (args.empty()) args.emplace_back("info");

    // locate : installations trouvées sur la machine, sans ouvrir le stockage.
    if (args[0] == "locate") {
        const auto installs = findGameInstalls();
        if (installs.empty()) std::printf("aucune installation trouvée\n");
        for (const auto& g : installs) std::printf("%s : %s %s\n", g.path.c_str(), g.product.c_str(), g.version.c_str());
        return 0;
    }
    {
        std::string error;
        const auto game = locateGame(installPath, product, error);
        if (!game) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        installPath = game->path;
        product = game->product;
    }

    try {
        CascStorage storage(installPath, product);
        std::printf("Stockage ouvert : %s (%s), %llu fichiers\n", installPath.c_str(), product.c_str(),
                    (unsigned long long)storage.fileCount());

        const auto maps = loadMapCatalog(storage);
        // db2 <fdid> [lignes] [premier id] : stockage des champs et premières lignes.
        if (args[0] == "db2" && args.size() >= 2) {
            auto bytes = storage.read(uint32_t(std::stoul(args[1])));
            if (!bytes) { std::printf("illisible\n"); return 1; }
            auto db = Db2::parse(std::move(*bytes));
            if (!db) { std::printf("format non géré\n"); return 1; }
            std::printf("%zu lignes, %u champs\n", db->rows().size(), db->fieldCount());
            for (uint32_t f = 0; f < db->fieldCount(); ++f) {
                const auto& i = db->fieldInfo(f);
                std::printf("  champ %2u : bits %u+%u, stockage %u, taille %u, extra %u, v=(%u %u %u)\n", f, i.offsetBits,
                            i.sizeBits, i.storageType, i.byteSize, i.additionalDataSize, i.value1, i.value2, i.value3);
            }
            const size_t count = args.size() > 2 ? std::stoul(args[2]) : 3;
            const uint32_t firstId = args.size() > 3 ? uint32_t(std::stoul(args[3])) : 0;
            size_t shown = 0;
            for (const auto& row : db->rows()) {
                if (row.id < firstId) continue;
                if (shown++ >= count) break;
                std::printf("id %u (rel %u) :", row.id, db->relation(row));
                for (uint32_t f = 0; f < db->fieldCount(); ++f) {
                    const uint32_t v = db->get(row, f);
                    const float fv = db->getFloat(row, f);
                    if (std::abs(fv) > 1e-3f && std::abs(fv) < 1e6f) std::printf(" [%u]%g", f, fv);
                    else std::printf(" [%u]%u", f, v);
                }
                std::printf("\n");
            }
            return 0;
        }
        // mapdb : lignes brutes de Map.db2 (dossier, nom, champs numériques).
        if (args[0] == "mapdb") {
            auto bytes = storage.read(1349477u);
            auto db = bytes ? Db2::parse(std::move(*bytes)) : std::nullopt;
            if (!db) { std::printf("Map.db2 illisible\n"); return 1; }
            for (const auto& row : db->rows()) {
                std::printf("%4u %-28s %-34s", row.id, db->getString(row, 0).c_str(), db->getString(row, 1).c_str());
                for (uint32_t f = 7; f < db->fieldCount(); ++f) std::printf(" [%u]%d", f, int(db->get(row, f)));
                std::printf("\n");
            }
            return 0;
        }
        // wmofx <fdid> : doodads du bâtiment qui ont des effets ou des batches ignorés.
        if (args[0] == "wmofx" && args.size() >= 2) {
            auto wmo = loadWmo(uint32_t(std::stoul(args[1])), [&](uint32_t f) { return storage.read(f); });
            if (!wmo) { std::printf("WMO illisible\n"); return 1; }
            std::map<uint32_t, int> ids;
            for (const auto& d : wmo->doodads) ++ids[d.fileDataId];
            for (const auto& [id, count] : ids) {
                auto model = loadM2(id, [&](uint32_t f) { return storage.read(f); });
                if (!model || (model->effects.empty() && model->skippedBatches == 0)) continue;
                std::printf("M2 %u x%d : %zu effets, %u ignorés :", id, count, model->effects.size(), model->skippedBatches);
                for (const auto& fx : model->effects)
                    std::printf(" [mode %u, %u tri, rgb=%.2f %.2f %.2f a=%.2f]", fx.blend, fx.indexCount / 3, fx.color.r,
                                fx.color.g, fx.color.b, fx.color.a);
                std::printf("\n");
            }
            return 0;
        }
        // light <mapId> <x> <y> <z> <heures> : éclairage échantillonné par le viewer (couleurs gamma 0-255).
        if (args[0] == "light" && args.size() >= 6) {
            auto lighting = Lighting::load(storage);
            if (!lighting) { std::printf("Light / LightData illisibles\n"); return 1; }
            const LightingState s = lighting->sample(uint32_t(std::stoul(args[1])),
                                                     {std::stof(args[2]), std::stof(args[3]), std::stof(args[4])},
                                                     std::stof(args[5]));
            auto g = [](const glm::vec3& c) {
                return std::tuple(int(std::pow(c.r, 1 / 2.2f) * 255 + 0.5f), int(std::pow(c.g, 1 / 2.2f) * 255 + 0.5f),
                                  int(std::pow(c.b, 1 / 2.2f) * 255 + 0.5f));
            };
            auto [dr, dg, db] = g(s.direct);
            auto [ar, ag, ab] = g(s.ambient);
            auto [fr, fg, fb] = g(s.skyFog);
            std::printf("direct %d %d %d  ambient %d %d %d  fog %d %d %d  fogEnd %.0f\n", dr, dg, db, ar, ag, ab, fr, fg,
                        fb, s.fogEnd);
            return 0;
        }
        // m2raw <fdid>... : séquences, os animés, émetteurs de particules (sondage du format).
        if (args[0] == "m2raw" && args.size() >= 2) {
            // m2raw wmo <fdid> : tous les doodads d'un bâtiment ayant des émetteurs de particules.
            if (args[1] == "wmo" && args.size() >= 3) {
                auto model = loadWmo(uint32_t(std::stoul(args[2])), [&](uint32_t f) { return storage.read(f); });
                if (!model) return 1;
                std::vector<std::string> ids{"m2raw"};
                std::map<uint32_t, int> seen;
                for (const auto& d : model->doodads) ++seen[d.fileDataId];
                for (auto [id, n] : seen) {
                    auto bytes = storage.read(id);
                    if (!bytes) continue;
                    for (size_t o = 0; o + 8 <= bytes->size();) {
                        const uint32_t tagId = readAt<uint32_t>(*bytes, o), size = readAt<uint32_t>(*bytes, o + 4);
                        if (tagId == 0x3132444D && size > 0x130 && readAt<uint32_t>(*bytes, o + 8 + 0x128) > 0)
                            std::printf("%u x%d : %u émetteurs\n", id, n, readAt<uint32_t>(*bytes, o + 8 + 0x128));
                        o += 8 + size;
                    }
                }
                return 0;
            }
            for (size_t a = 1; a < args.size(); ++a) {
                auto bytes = storage.read(uint32_t(std::stoul(args[a])));
                if (!bytes) continue;
                std::span<const uint8_t> md20;
                size_t afid = 0;
                for (size_t o = 0; o + 8 <= bytes->size();) {
                    const uint32_t id = readAt<uint32_t>(*bytes, o), size = readAt<uint32_t>(*bytes, o + 4);
                    if (id == 0x3132444D) md20 = std::span<const uint8_t>(*bytes).subspan(o + 8, size);  // MD21
                    if (id == 0x44494641) afid = size / 8;                                               // AFID
                    o += 8 + size;
                }
                if (md20.size() < 0x130) continue;
                auto arr = [&](size_t o) { return std::pair(readAt<uint32_t>(md20, o), readAt<uint32_t>(md20, o + 4)); };
                auto [nGlobal, oGlobal] = arr(0x14);
                auto [nSeq, oSeq] = arr(0x1C);
                auto [nBones, oBones] = arr(0x2C);
                auto [nPart, oPart] = arr(0x128);
                std::printf("M2 %s : %u séquences, %u globales, %u os, %u émetteurs, AFID %zu\n", args[a].c_str(), nSeq,
                            nGlobal, nBones, nPart, afid);
                for (uint32_t i = 0; i < std::min<uint32_t>(nSeq, std::getenv("WOWCLI_ALLSEQ") ? 512u : 6u); ++i) {
                    const size_t o = oSeq + size_t(i) * 64;
                    std::printf("  séq %u : id %u var %u durée %u flags 0x%x alias %u boîte z %.2f..%.2f\n", i, readAt<uint16_t>(md20, o),
                                readAt<uint16_t>(md20, o + 2), readAt<uint32_t>(md20, o + 4), readAt<uint32_t>(md20, o + 12),
                                readAt<uint16_t>(md20, o + 62), readAt<float>(md20, o + 40), readAt<float>(md20, o + 52));
                }
                for (uint32_t i = 0; i < std::min<uint32_t>(nGlobal, 4); ++i)
                    std::printf("  globale %u : %u ms\n", i, readAt<uint32_t>(md20, oGlobal + i * 4));
                int animated = 0;
                for (uint32_t b = 0; b < nBones; ++b)
                    for (size_t t : {16u, 36u, 56u}) {
                        const size_t o = oBones + size_t(b) * 88 + t;
                        if (readAt<uint32_t>(md20, o + 12) > 0) { ++animated; break; }
                    }
                std::printf("  os avec pistes : %d\n", animated);
                // Événements ($xxx) : identifiant, donnée, nombre d'instants par séquence (non nuls).
                auto [nEv, oEv] = arr(0x100);
                for (uint32_t e = 0; e < std::min<uint32_t>(nEv, 64); ++e) {
                    const size_t o = oEv + size_t(e) * 36;
                    std::printf("  événement %.4s donnée %u os %u :", reinterpret_cast<const char*>(&md20[o]),
                                readAt<uint32_t>(md20, o + 4), readAt<uint32_t>(md20, o + 8));
                    const uint32_t nT = readAt<uint32_t>(md20, o + 28), oT = readAt<uint32_t>(md20, o + 32);
                    for (uint32_t q = 0; q < nT && q < nSeq; ++q) {
                        const uint32_t c = readAt<uint32_t>(md20, oT + q * 8);
                        if (c) std::printf(" %u/%u:%u", readAt<uint16_t>(md20, oSeq + size_t(q) * 64),
                                           readAt<uint16_t>(md20, oSeq + size_t(q) * 64 + 2), c);
                    }
                    std::printf("\n");
                }
                // WOWCLI_SEQBONES : par séquence, os ayant des clés de rotation dans cette séquence.
                if (std::getenv("WOWCLI_SEQBONES"))
                    for (uint32_t q = 0; q < nSeq; ++q) {
                        int keyed = 0;
                        for (uint32_t b = 0; b < nBones; ++b) {
                            const size_t track = oBones + size_t(b) * 88 + 36;  // rotation
                            const uint32_t nVals = readAt<uint32_t>(md20, track + 12), oVals = readAt<uint32_t>(md20, track + 16);
                            if (q < nVals && readAt<uint32_t>(md20, oVals + q * 8) > 0) ++keyed;
                        }
                        const size_t so = oSeq + size_t(q) * 64;
                        std::printf("  séq %u (id %u var %u, flags 0x%x, alias %u) : %d os à rotation\n", q, readAt<uint16_t>(md20, so),
                                    readAt<uint16_t>(md20, so + 2), readAt<uint32_t>(md20, so + 12), readAt<uint16_t>(md20, so + 62), keyed);
                    }
                // Matériaux (render flags, blend), couleurs et transparences : valeurs des pistes.
                auto [nMat, oMat] = arr(0x70);
                for (uint32_t i = 0; i < std::min<uint32_t>(nMat, 8); ++i)
                    std::printf("  matériau %u : flags 0x%x blend %u\n", i, readAt<uint16_t>(md20, oMat + i * 4),
                                readAt<uint16_t>(md20, oMat + i * 4 + 2));
                auto trackDump = [&](size_t track, size_t valueSize, bool fixed16) {
                    const auto [nTimes, oTimes] = arr(track + 4);
                    const auto [nVals, oVals] = arr(track + 12);
                    std::printf("glob %d interp %u :", readAt<int16_t>(md20, track + 2), readAt<uint16_t>(md20, track));
                    for (uint32_t q = 0; q < std::min<uint32_t>(nVals, 2); ++q) {
                        const auto [n, o] = arr(oVals + q * 8);
                        const auto [nt, ot] = arr(oTimes + q * 8);
                        std::printf(" [séq %u :", q);
                        for (uint32_t k = 0; k < std::min<uint32_t>(n, 6); ++k) {
                            const uint32_t t = k < nt ? readAt<uint32_t>(md20, ot + k * 4) : 0;
                            if (fixed16) std::printf(" %ums=%.2f", t, readAt<int16_t>(md20, o + k * valueSize) / 32767.0f);
                            else std::printf(" %ums=(%.2f %.2f %.2f)", t, readAt<float>(md20, o + k * 12), readAt<float>(md20, o + k * 12 + 4),
                                             readAt<float>(md20, o + k * 12 + 8));
                        }
                        std::printf("]");
                    }
                    (void)nTimes;
                    std::printf("\n");
                };
                auto [nCol, oCol] = arr(0x48);
                for (uint32_t i = 0; i < std::min<uint32_t>(nCol, 4); ++i) {
                    std::printf("  couleur %u rgb ", i); trackDump(oCol + i * 40, 12, false);
                    std::printf("  couleur %u alpha ", i); trackDump(oCol + i * 40 + 20, 2, true);
                }
                auto [nW, oW] = arr(0x58);
                for (uint32_t i = 0; i < std::min<uint32_t>(nW, 4); ++i) { std::printf("  poids %u ", i); trackDump(oW + i * 20, 2, true); }
                auto [nWl, oWl] = arr(0x90);
                std::printf("  combos de poids :");
                for (uint32_t i = 0; i < std::min<uint32_t>(nWl, 8); ++i) std::printf(" %u", readAt<uint16_t>(md20, oWl + i * 2));
                std::printf("\n");
                for (size_t stride : {476u, 492u}) {
                    std::printf("  émetteurs (pas %zu) :", stride);
                    for (uint32_t e = 0; e < std::min<uint32_t>(nPart, 4); ++e) {
                        const size_t o = oPart + e * stride;
                        if (o + stride > md20.size()) break;
                        std::printf(" [flags 0x%x os %u tex %u blend %u type %u rows %u cols %u]", readAt<uint32_t>(md20, o + 4),
                                    readAt<uint16_t>(md20, o + 20), readAt<uint16_t>(md20, o + 22), readAt<uint8_t>(md20, o + 40),
                                    readAt<uint8_t>(md20, o + 41), readAt<uint16_t>(md20, o + 48), readAt<uint16_t>(md20, o + 50));
                    }
                    std::printf("\n");
                }
            }
            return 0;
        }
        // lightdata <params> : images clés de LightData (heure, directe, ambiante, brouillard, ciel).
        if (args[0] == "lightdata" && args.size() >= 2) {
            auto bytes = storage.read(1375580u);
            auto db = bytes ? Db2::parse(std::move(*bytes)) : std::nullopt;
            if (!db) { std::printf("LightData.db2 illisible\n"); return 1; }
            const uint32_t params = args[1] == "stats" ? 0u : uint32_t(std::stoul(args[1]));
            if (args[1] == "stats") {  // lightdata stats : pour chaque champ 20+, valeurs non nulles et étendue
                for (uint32_t f = 20; f < db->fieldCount(); ++f) {
                    size_t nonzero = 0, rows = 0;
                    float lo = 1e30f, hi = -1e30f;
                    std::map<uint32_t, int> distinct;
                    for (const auto& row : db->rows()) {
                        ++rows;
                        const uint32_t v = db->get(row, f);
                        if (!v) continue;
                        ++nonzero;
                        ++distinct[v];
                        const float x = db->getFloat(row, f);
                        if (std::isfinite(x)) { lo = std::min(lo, x); hi = std::max(hi, x); }
                    }
                    std::printf("%u : %zu/%zu non nuls, %zu distincts, float %g..%g", f, nonzero, rows, distinct.size(), lo, hi);
                    int shown = 0;
                    std::vector<std::pair<int, uint32_t>> top;
                    for (auto [v, c] : distinct) top.push_back({c, v});
                    std::sort(top.rbegin(), top.rend());
                    for (auto [c, v] : top) { if (shown++ == 4) break; std::printf("  #%08x x%d", v, c); }
                    std::printf("\n");
                }
                return 0;
            }
            const bool all = args.size() >= 3 && args[2] == "all";  // champs 20+ bruts (brouillard...)
            for (const auto& row : db->rows()) {
                if ((db->get(row, 1) & 0xFFFF) != params) continue;
                const uint32_t t = db->get(row, 2) & 0xFFFF;
                if (all) {
                    std::printf("%02u:%02u", t / 120, (t % 120) / 2);
                    for (uint32_t f = 20; f < db->fieldCount(); ++f) {
                        const uint32_t v = db->get(row, f);
                        const float x = db->getFloat(row, f);
                        if (std::isfinite(x) && std::abs(x) > 1e-6f && std::abs(x) < 1e7f) std::printf(" %u=%g", f, x);
                        else std::printf(" %u=#%06x", f, v);
                    }
                    std::printf("\n");
                    continue;
                }
                std::printf("%02u:%02u direct=%06x ambient=%06x horizon=%06x ground=%06x shadow=%08x fog=%06x "
                            "skyTop=%06x fogEnd=%.0f scaler=%.2f grading=%u\n",
                            t / 120, (t % 120) / 2, db->get(row, 3), db->get(row, 4), db->get(row, 34),
                            db->get(row, 35), db->get(row, 20), db->get(row, 10), db->get(row, 5),
                            db->getFloat(row, 21), db->getFloat(row, 22), db->get(row, 32));
            }
            return 0;
        }
        // creature <fdid du modèle> : apparences (CreatureDisplayInfo) qui l'utilisent et leurs textures.
        if (args[0] == "creature" && args.size() >= 2) {
            auto modelBytes = storage.read(1365368u);    // CreatureModelData
            auto displayBytes = storage.read(1108759u);  // CreatureDisplayInfo
            auto models = modelBytes ? Db2::parse(std::move(*modelBytes)) : std::nullopt;
            auto displays = displayBytes ? Db2::parse(std::move(*displayBytes)) : std::nullopt;
            if (!models || !displays) { std::printf("CreatureModelData / CreatureDisplayInfo illisibles\n"); return 1; }
            const uint32_t fdid = uint32_t(std::stoul(args[1]));
            for (const auto& m : models->rows()) {
                if (models->get(m, 2) != fdid) continue;
                std::printf("modèle %u :\n", m.id);
                for (const auto& d : displays->rows()) {
                    if ((displays->get(d, 1) & 0xFFFF) != m.id) continue;
                    std::printf("  apparence %u : échelle %.2f textures %u %u %u %u\n", displays->get(d, 0),
                                displays->getFloat(d, 4), displays->get(d, 27, 0), displays->get(d, 27, 1),
                                displays->get(d, 27, 2), displays->get(d, 27, 3));
                }
            }
            return 0;
        }
        // creatures <carte> <wowX> <wowY> [rayon] [fichier] : spawns (data/creatures.bin) autour d'un point,
        // avec leur apparence résolue dans le client ; sans position : bilan des apparences de la carte.
        if (args[0] == "creatures" && args.size() >= 2) {
            std::string error;
            const auto path = args.size() > 5 ? std::filesystem::path(args[5])
                                              : CreatureSpawns::locate(std::filesystem::current_path(), "data");
            auto spawns = CreatureSpawns::load(path, error);
            auto displays = CreatureDisplays::load(storage);
            if (!spawns) { std::printf("%s\n", error.c_str()); return 1; }
            if (!displays) { std::printf("CreatureDisplayInfo / CreatureModelData illisibles\n"); return 1; }
            const uint32_t map = uint32_t(std::stoul(args[1]));
            if (args.size() < 4) {
                int total = 0, missing = 0, extended = 0, models = 0;
                std::set<uint32_t> files;
                for (const auto& s : spawns->spawns()) {
                    if (s.map != map) continue;
                    ++total;
                    const CreatureDisplay* d = displays->find(s.display);
                    if (!d) ++missing;
                    else if (d->extended) ++extended;
                    else { ++models; files.insert(d->model); }
                }
                std::printf("carte %u : %d spawns, %d créatures (%zu modèles), %d PNJ humanoïdes, %d apparences inconnues"
                            " (%zu apparences dans le client)\n",
                            map, total, models, files.size(), extended, missing, displays->size());
                return 0;
            }
            const glm::vec2 center(std::stof(args[2]), std::stof(args[3]));
            const float radius = args.size() > 4 ? std::stof(args[4]) : 60.0f;
            for (const auto& s : spawns->spawns()) {
                if (s.map != map || glm::distance(glm::vec2(s.position), center) > radius) continue;
                const CreatureTemplate* t = spawns->findTemplate(s.entry);
                const CreatureDisplay* d = displays->find(s.display);
                std::printf("%-28s niv %2u  (%8.1f %8.1f %6.1f) o=%.2f  apparence %5u -> ", t ? t->name : "?",
                            t ? t->levelMin : 0, s.position.x, s.position.y, s.position.z, s.orientation, s.display);
                if (!d) std::printf("inconnue");
                else if (d->extended) std::printf("humanoïde (extra %u)", d->extended);
                else std::printf("modèle %u x%.2f textures %u %u %u", d->model, d->scale * s.scale, d->skins[0],
                                 d->skins[1], d->skins[2]);
                std::printf("  mouvement %u errance %.0f chemin %u\n", s.movement, s.wander, s.waypointCount);
            }
            return 0;
        }
        // npc <apparence> : PNJ humanoïde (CreatureDisplayInfo -> CreatureDisplayInfoExtra) résolu : modèle,
        // texture cuite, choix de personnalisation, équipement, géosets et textures retenus.
        if (args[0] == "npc" && args.size() >= 2) {
            auto displays = CreatureDisplays::load(storage);
            auto npcs = displays ? NpcAppearances::load(storage, *displays) : std::nullopt;
            if (!npcs) { std::printf("tables illisibles\n"); return 1; }
            const CreatureDisplay* d = displays->find(uint32_t(std::stoul(args[1])));
            if (!d || !d->extended) { std::printf("pas un PNJ humanoïde\n"); return 1; }
            auto npc = npcs->resolve(d->extended);
            if (!npc) { std::printf("extra %u : non résolu\n", d->extended); return 1; }
            std::printf("extra %u : race %u sexe %u modèle %u x%.2f textures cuites %u (HD %u)\n", d->extended, npc->race,
                        npc->sex, npc->model, npc->scale, npc->bake, npc->hdBake);
            std::printf("choix :");
            for (uint32_t c : npc->choices) std::printf(" %u", c);
            std::printf("\néquipement :");
            for (auto [item, slot] : npc->items) std::printf(" %u@%u", item, slot);
            std::printf("\ngéosets retenus :");
            for (uint16_t g : npc->look->geosets) std::printf(" %u", g);
            std::printf("\ntextures :");
            for (uint32_t k = 0; k < CharacterLook::kTextureTypes; ++k)
                if (npc->look->textures[k]) std::printf(" type %u=%u", k, npc->look->textures[k]);
            std::printf("\nattaches :");
            for (const auto& a : npc->attachments) std::printf(" point %u = modèle %u texture %u ;", a.attachment, a.model, a.texture);
            if (auto m = loadM2(npc->model, [&](uint32_t f) { return storage.read(f); })) {
                std::printf("\nmodèle, points d'attache :");
                for (const auto& a : m->attachments) std::printf(" %u", a.id);
                std::printf("\nmodèle, géosets :");
                for (uint16_t g : m->geosetIds) std::printf(" %u", g);
                std::printf("\nmodèle, types de texture :");
                for (uint32_t k : m->textureTypes) std::printf(" %u", k);
            }
            std::printf("\n");
            return 0;
        }
        // lights <carte> : zones de lumière d'une carte (Light.db2).
        if (args[0] == "lights" && args.size() >= 2) {
            auto bytes = storage.read(1375579u);
            auto db = bytes ? Db2::parse(std::move(*bytes)) : std::nullopt;
            if (!db) { std::printf("Light.db2 illisible\n"); return 1; }
            const uint32_t map = uint32_t(std::stoul(args[1]));
            for (const auto& row : db->rows()) {
                if ((db->get(row, 3) & 0xFFFF) != map) continue;
                std::printf("light %u : (%.0f %.0f %.0f) r=%.0f-%.0f params=%u\n", row.id, db->getFloat(row, 0, 0),
                            db->getFloat(row, 0, 1), db->getFloat(row, 0, 2), db->getFloat(row, 1), db->getFloat(row, 2),
                            db->get(row, 4, 0) & 0xFFFF);
            }
            return 0;
        }
        // dump <fdid> [octets] : début d'un fichier en hexadécimal.
        if (args[0] == "dump" && args.size() >= 2) {
            auto bytes = storage.read(uint32_t(std::stoul(args[1])));
            if (!bytes) { std::printf("illisible : %s\n", storage.diagnose(uint32_t(std::stoul(args[1]))).c_str()); return 1; }
            const size_t n = std::min(bytes->size(), args.size() > 2 ? size_t(std::stoul(args[2])) : size_t(256));
            std::printf("%zu octets\n", bytes->size());
            for (size_t i = 0; i < n; i += 16) {
                std::printf("%06zx ", i);
                for (size_t j = i; j < i + 16 && j < n; ++j) std::printf(" %02x", (*bytes)[j]);
                std::printf("  ");
                for (size_t j = i; j < i + 16 && j < n; ++j) {
                    const char c = char((*bytes)[j]);
                    std::printf("%c", c >= 32 && c < 127 ? c : '.');
                }
                std::printf("\n");
            }
            return 0;
        }
        // wdt <chemin> : sonde une WDT par son nom (cartes d'instance : donjons, raids).
        if (args[0] == "wdt" && args.size() >= 2) {
            for (size_t a = 1; a < args.size(); ++a) {
                bool numeric = args[a].find_first_not_of("0123456789") == std::string::npos;
                auto bytes = numeric ? storage.read(uint32_t(std::stoul(args[a]))) : storage.read(args[a]);
                if (!bytes) { std::printf("%s : introuvable\n", args[a].c_str()); continue; }
                std::printf("%s : %zu octets\n", args[a].c_str(), bytes->size());
                ChunkReader reader(*bytes);
                Chunk c;
                while (reader.next(c)) {
                    char tag[5] = {char(c.id >> 24), char(c.id >> 16), char(c.id >> 8), char(c.id), 0};
                    std::printf("  %s %zu", tag, c.data.size());
                    if (c.id == fourcc("MPHD")) std::printf("  flags=0x%x", readAt<uint32_t>(c.data, 0));
                    if (c.id == fourcc("MAIN")) {
                        int tiles = 0;
                        for (size_t i = 0; i < 4096; ++i) tiles += readAt<uint32_t>(c.data, i * 8) & 1;
                        std::printf("  tuiles=%d", tiles);
                    }
                    if (c.id == fourcc("MODF")) {
                        for (size_t o = 0; o + 64 <= c.data.size(); o += 64) {
                            uint32_t id = readAt<uint32_t>(c.data, o);
                            auto wmo = storage.read(id);
                            std::printf("\n    WMO fdid=%u pos=(%.0f %.0f %.0f) -> %s", id,
                                        readAt<float>(c.data, o + 8), readAt<float>(c.data, o + 12),
                                        readAt<float>(c.data, o + 16),
                                        wmo ? "lisible" : "illisible");
                            if (wmo) {
                                ChunkReader wr(*wmo);
                                Chunk wc;
                                while (wr.next(wc)) {
                                    if (wc.id == fourcc("MOHD"))
                                        std::printf(" (%u groupes, %u doodads)", readAt<uint32_t>(wc.data, 4),
                                                    readAt<uint32_t>(wc.data, 20));
                                    if (wc.id == fourcc("GFID")) {
                                        auto g = storage.read(readAt<uint32_t>(wc.data, 0));
                                        std::printf(" groupe0=%s", g ? "lisible" : "illisible");
                                    }
                                }
                            }
                        }
                    }
                    std::printf("\n");
                }
            }
            return 0;
        }
        // wmo <fdid> : charge un bâtiment et vérifie ses textures.
        if (args[0] == "wmo" && args.size() >= 2) {
            const uint32_t id = uint32_t(std::stoul(args[1]));
            auto model = loadWmo(id, [&](uint32_t f) { return storage.read(f); });
            if (!model) { std::printf("WMO %u illisible\n", id); return 1; }
            std::printf("WMO %u : %u/%u groupes, %zu sommets, %zu triangles, %zu lots, ambiant=(%.2f %.2f %.2f)\n", id,
                        model->groupsLoaded, model->groupCount, model->vertices.size(), model->indices.size() / 3,
                        model->batches.size(), model->ambient.r, model->ambient.g, model->ambient.b);
            std::printf("  boîte (x, z, -y) : (%.0f %.0f %.0f) - (%.0f %.0f %.0f)\n", model->boundsMin.x,
                        model->boundsMin.y, model->boundsMin.z, model->boundsMax.x, model->boundsMax.y, model->boundsMax.z);
            std::printf("  liquides : %u groupes, %zu triangles\n", model->liquidGroups, model->liquid.indices.size() / 3);
            for (size_t v = 0; v < model->liquid.vertices.size(); v += std::max<size_t>(1, model->liquid.vertices.size() / 6)) {
                const auto& lv = model->liquid.vertices[v];
                std::printf("    sommet (x, z, -y) = (%.1f %.1f %.1f) profondeur %.1f type %u\n", lv.position.x, lv.position.y,
                            lv.position.z, lv.depth, lv.kind);
            }
            std::printf("  collisions : %zu triangles, boîte (%.0f %.0f %.0f) - (%.0f %.0f %.0f)\n", model->collision.triangleCount(),
                        model->collision.boundsMin().x, model->collision.boundsMin().y, model->collision.boundsMin().z,
                        model->collision.boundsMax().x, model->collision.boundsMax().y, model->collision.boundsMax().z);
            {
                size_t interior = 0, colored = 0, unlit = 0;
                for (const auto& v : model->vertices) {
                    interior += (v.flags & kWmoVertexInterior) ? 1 : 0;
                    colored += (v.flags & kWmoVertexHasColor) ? 1 : 0;
                    unlit += (v.flags & kWmoVertexUnlit) ? 1 : 0;
                }
                std::printf("  sommets : %zu intérieurs, %zu avec MOCV, %zu sans éclairage\n", interior, colored, unlit);
                size_t hist[8] = {};
                for (const auto& v : model->vertices)
                    if ((v.flags & kWmoVertexInterior) && (v.flags & kWmoVertexHasColor)) ++hist[(v.color >> 24) / 32];
                std::printf("  alpha MOCV des intérieurs (par 32) :");
                for (size_t h : hist) std::printf(" %zu", h);
                std::printf("\n");
            }
            int readable = 0, unreadable = 0;
            for (size_t m = 0; m < model->materials.size(); ++m) {
                const auto& mat = model->materials[m];
                auto bytes = storage.read(mat.texture1);
                auto blp = bytes ? parseBlp(*bytes) : std::nullopt;
                (blp ? readable : unreadable)++;
                if (m < 12)
                    std::printf("  mat %zu : flags=0x%x shader=%u blend=%u tex1=%u %s\n", m, mat.flags, mat.shader,
                                mat.blendMode, mat.texture1,
                                blp ? (std::to_string(blp->mips[0].width) + "x" + std::to_string(blp->mips[0].height)).c_str()
                                    : "illisible");
            }
            std::printf("  textures : %d lisibles, %d illisibles\n", readable, unreadable);
            int withId = 0;
            for (const auto& d : model->doodads) withId += d.fileDataId ? 1 : 0;
            std::printf("  doodads : %zu (%d avec FileDataID), %zu jeux\n", model->doodads.size(), withId,
                        model->doodadSets.size());
            for (size_t i = 0; i < model->doodads.size() && i < 4; ++i) {
                const auto& d = model->doodads[i];
                std::printf("    fdid=%u pos=(%.1f %.1f %.1f) quat=(%.2f %.2f %.2f %.2f) scale=%.2f color=%08x\n",
                            d.fileDataId, d.position.x, d.position.y, d.position.z, d.rotation.x, d.rotation.y,
                            d.rotation.z, d.rotation.w, d.scale, d.color);
            }
            return 0;
        }
        // blp <fdid> <sortie.png> : décode une texture (diagnostic) et donne ses moyennes.
        if (args[0] == "blp" && args.size() >= 3) {
            auto bytes = storage.read(uint32_t(std::stoul(args[1])));
            auto img = bytes ? parseBlp(*bytes) : std::nullopt;
            if (!img || img->mips.empty()) { std::printf("BLP illisible\n"); return 1; }
            const auto& mip = img->mips[0];
            auto rgba = decodeBlpMip(img->format, mip);
            double sum[4] = {0, 0, 0, 0};
            for (size_t i = 0; i < rgba.size(); ++i) sum[i % 4] += rgba[i];
            const double n = double(mip.width) * mip.height;
            std::printf("%ux%u format %d, moyenne RGBA (%.0f %.0f %.0f %.0f)\n", mip.width, mip.height, int(img->format),
                        sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n);
            stbi_write_png(args[2].c_str(), int(mip.width), int(mip.height), 4, rgba.data(), int(mip.width) * 4);
            return 0;
        }
        // particles <fdid> : simule 3 s des émetteurs du modèle (instance à l'origine), puis résume les sprites.
        if (args[0] == "particles" && args.size() >= 2) {
            auto model = loadM2(uint32_t(std::stoul(args[1])), [&](uint32_t f) { return storage.read(f); });
            if (!model || !model->animation || model->emitters.empty()) { std::printf("pas d'émetteur\n"); return 1; }
            ParticleSystems systems;
            std::vector<ParticleSprite> sprites(4096);
            std::vector<ParticleSystems::Batch> batches;
            for (int frame = 0; frame < 180; ++frame) {
                std::vector<ParticleSystems::Source> sources{{1, &model->emitters, model->animation.get(), nullptr, 0,
                                                              glm::mat4(1.0f), uint32_t(frame * 16), uint64_t(frame * 16), 1.0f}};
                systems.update(sources, 1.0f / 60.0f, sprites.data(), sprites.size(), batches);
            }
            size_t i = 0;
            for (const auto& b : batches) {
                glm::vec3 lo(1e9f), hi(-1e9f);
                float maxSize = 0, maxAlpha = 0;
                for (uint32_t k = 0; k < b.count; ++k, ++i) {
                    const auto& sp = sprites[b.first + k];
                    lo = glm::min(lo, sp.position);
                    hi = glm::max(hi, sp.position);
                    maxSize = std::max(maxSize, sp.size.x);
                    maxAlpha = std::max(maxAlpha, float(sp.color >> 24) / 255.0f);
                }
                std::printf("lot mode %u : %u sprites, positions (%.2f %.2f %.2f)-(%.2f %.2f %.2f), demi-taille max %.2f, alpha max %.2f\n",
                            b.blend, b.count, lo.x, lo.y, lo.z, hi.x, hi.y, hi.z, maxSize, maxAlpha);
            }
            return 0;
        }
        // chunks <fdid> : liste des chunks d'un fichier (et leur taille).
        if (args[0] == "chunks" && args.size() >= 2) {
            auto bytes = storage.read(uint32_t(std::stoul(args[1])));
            if (!bytes) return 1;
            ChunkReader r(*bytes);
            Chunk c;
            while (r.next(c)) {
                char id[5] = {char(c.id >> 24), char(c.id >> 16), char(c.id >> 8), char(c.id), 0};
                std::printf("%s %zu\n", id, c.data.size());
            }
            return 0;
        }
        // sound <fdid>... : décode entièrement des fichiers son (Ogg / MP3) et donne leur durée.
        if (args[0] == "sound" && args.size() >= 2) {
            for (size_t a = 1; a < args.size(); ++a) {
                const uint32_t id = uint32_t(std::stoul(args[a]));
                auto bytes = storage.read(id);
                auto dec = bytes ? AudioDecoder::open(std::move(*bytes)) : nullptr;
                if (!dec) { std::printf("son %u illisible\n", id); continue; }
                std::vector<float> buf(4096 * size_t(dec->channels()));
                size_t frames = 0, n;
                float peak = 0.0f;
                while ((n = dec->read(buf.data(), 4096)) > 0) {
                    frames += n;
                    for (size_t i = 0; i < n * size_t(dec->channels()); ++i) peak = std::max(peak, std::abs(buf[i]));
                }
                std::printf("son %u : %d canaux, %d Hz, %.1f s, crête %.2f\n", id, dec->channels(), dec->rate(),
                            double(frames) / dec->rate(), double(peak));
            }
            return 0;
        }
        // zone <areaId>... : musique et ambiance d'une zone (FileDataIDs, jour / nuit).
        if (args[0] == "zone" && args.size() >= 2) {
            auto table = ZoneSoundTable::load(storage);
            if (!table) { std::printf("tables des sons illisibles\n"); return 1; }
            for (size_t a = 1; a < args.size(); ++a) {
                const uint32_t area = uint32_t(std::stoul(args[a]));
                const ZoneSounds s = table->lookup(area);
                std::printf("zone %u (principale %u) : musique %u, ambiance %u\n", area, table->parentArea(area),
                            s.musicSet, s.ambienceSet);
                for (int i = 0; i < 2; ++i) {
                    std::printf("  %s : silence %u-%u ms, musique (vol %.2f)", i ? "nuit" : "jour", s.silenceMin[i],
                                s.silenceMax[i], s.musicVolume[i]);
                    for (uint32_t f : s.music[i]) std::printf(" %u", f);
                    std::printf("\n         ambiance (vol %.2f)", s.ambienceVolume[i]);
                    for (uint32_t f : s.ambience[i]) std::printf(" %u", f);
                    std::printf("\n");
                }
            }
            return 0;
        }
        // emitters <id de carte> <x> <y> <rayon> : émetteurs de son du monde proches d'un point (coordonnées du jeu).
        // kit <id>... : fichiers et portée de SoundKit.
        if ((args[0] == "emitters" && args.size() >= 5) || (args[0] == "kit" && args.size() >= 2)) {
            auto table = ZoneSoundTable::load(storage);
            if (!table) { std::printf("tables des sons illisibles\n"); return 1; }
            auto printKit = [&](uint32_t id) {
                const SoundKitInfo* k = table->kit(id);
                if (!k) { std::printf("    kit %u inconnu\n", id); return; }
                std::printf("    kit %u : type %u, vol %.2f, distance %.1f-%.1f, flags 0x%x, fichiers", id, k->soundType,
                            k->volume, k->minDistance, k->distanceCutoff, k->flags);
                for (uint32_t f : k->files) std::printf(" %u", f);
                std::printf("\n      intervalle %u-%u ms, délai %u-%u ms, heures %.2f-%.2f %.2f-%.2f\n", k->intervalMin,
                            k->intervalMax, k->delayMin, k->delayMax, k->hours[0] / 3.6e6, k->hours[1] / 3.6e6,
                            k->hours[2] / 3.6e6, k->hours[3] / 3.6e6);
            };
            if (args[0] == "kit") {
                for (size_t a = 1; a < args.size(); ++a) printKit(uint32_t(std::stoul(args[a])));
                return 0;
            }
            const uint32_t map = uint32_t(std::stoul(args[1]));
            const float x = std::stof(args[2]), y = std::stof(args[3]), r = std::stof(args[4]);
            std::printf("%zu émetteurs en tout\n", table->emitters().size());
            for (const auto& e : table->emitters()) {
                const float dx = e.position[0] - x, dy = e.position[1] - y;
                if (e.mapId != map || dx * dx + dy * dy > r * r) continue;
                std::printf("  émetteur %u en (%.1f %.1f %.1f)\n", e.id, e.position[0], e.position[1], e.position[2]);
                printKit(e.soundKit);
            }
            return 0;
        }
        // m2faces <fdid> : triangles opaques en double (mêmes positions, sens inverse ou identique) et
        // triangles dont l'ordre des sommets contredit les normales.
        if (args[0] == "m2faces" && args.size() >= 2) {
            auto model = loadM2(uint32_t(std::stoul(args[1])), [&](uint32_t f) { return storage.read(f); });
            if (!model) { std::printf("illisible\n"); return 1; }
            auto key = [&](uint32_t i) {
                const glm::vec3 p = glm::round(model->vertices[i].position * 1000.0f);
                return std::to_string(int(p.x)) + "," + std::to_string(int(p.y)) + "," + std::to_string(int(p.z));
            };
            std::map<std::string, int> seen;
            int twins = 0, reversed = 0;
            const uint32_t count = model->opaqueIndexCount / 3;
            for (uint32_t t = 0; t < count; ++t) {
                const uint32_t* tri = &model->indices[t * 3];
                std::array<std::string, 3> k{key(tri[0]), key(tri[1]), key(tri[2])};
                const glm::vec3 a = model->vertices[tri[0]].position, b = model->vertices[tri[1]].position,
                                c = model->vertices[tri[2]].position;
                const glm::vec3 n = model->vertices[tri[0]].normal + model->vertices[tri[1]].normal +
                                    model->vertices[tri[2]].normal;
                if (glm::dot(glm::cross(b - a, c - a), n) < 0.0f) ++reversed;
                std::sort(k.begin(), k.end());
                if (seen[k[0] + "|" + k[1] + "|" + k[2]]++) ++twins;
            }
            std::printf("%u triangles opaques : %d en double, %d à l'envers des normales\n", count, twins, reversed);
            return 0;
        }
        // m2 <fdid>... : charge des modèles M2 et résume leur contenu.
        if (args[0] == "m2" && args.size() >= 2) {
            for (size_t a = 1; a < args.size(); ++a) {
                const uint32_t id = uint32_t(std::stoul(args[a]));
                auto model = loadM2(id, [&](uint32_t f) { return storage.read(f); });
                if (!model) { std::printf("M2 %u illisible\n", id); continue; }
                int readable = 0;
                for (uint32_t t : model->textures) {
                    auto bytes = storage.read(t);
                    readable += (bytes && parseBlp(*bytes)) ? 1 : 0;
                }
                std::printf("M2 %u v%u : %zu sommets, %zu triangles, %u lots (%u ignorés), textures %d/%zu lisibles, "
                            "rayon %.1f, boîte (%.1f %.1f %.1f)-(%.1f %.1f %.1f)\n",
                            id, model->version, model->vertices.size(), model->indices.size() / 3, model->batchCount,
                            model->skippedBatches, readable, model->textures.size(), model->radius,
                            model->boundsMin.x, model->boundsMin.y, model->boundsMin.z, model->boundsMax.x,
                            model->boundsMax.y, model->boundsMax.z);
                for (const auto& e : model->effects)
                    std::printf("  effet : mode %u, %u triangles, couleur (%.2f %.2f %.2f) alpha %.2f, flags sommet 0x%x, texture %u\n",
                                e.blend, e.indexCount / 3, e.color.r, e.color.g, e.color.b, e.color.a,
                                model->vertices[model->indices[e.firstIndex]].flags & 0xFFFF,
                                model->textures[model->vertices[model->indices[e.firstIndex]].flags >> 16]);
                {
                    int billboards = 0;
                    for (const auto& v : model->vertices)
                        billboards += (v.flags & (kM2VertexBillboard | kM2VertexBillboardCylinder)) ? 1 : 0;
                    if (billboards) std::printf("  billboards : %d sommets\n", billboards);
                }
                std::printf("  textures :");
                for (uint32_t t : model->textures) std::printf(" %u", t);
                std::printf("\n");
                for (const auto& l : model->lights)
                    std::printf("  lumière type %u os %u en (%.2f %.2f %.2f) : diffuse (%.2f %.2f %.2f) ambiante (%.2f %.2f %.2f) "
                                "portée %.2f-%.2f\n", l.type, l.bone, l.position.x, l.position.y, l.position.z, l.color.r,
                                l.color.g, l.color.b, l.ambient.r, l.ambient.g, l.ambient.b, l.attenuationStart,
                                l.attenuationEnd);
                for (const auto& ev : model->sounds)
                {
                    std::printf("  son $%.3s : SoundKit %u en (%.2f %.2f %.2f), boucle %u ms, instants", ev.tag,
                                ev.soundKit, ev.position.x, ev.position.y, ev.position.z, ev.period);
                    for (uint32_t t : ev.times) std::printf(" %u", t);
                    std::printf("\n");
                }
                if (const auto& anim = model->animation) {
                    int tracks = 0;
                    for (const auto& b : anim->bones)
                        tracks += !b.translation.empty() + !b.rotation.empty() + !b.scale.empty();
                    std::printf("  animation : %zu os, %d pistes, séquence %u ms (%s), %zu globales\n", anim->bones.size(),
                                tracks, anim->duration, anim->sequenceTracks ? "utilisée" : "inutilisée",
                                anim->globalSequences.size());
                    for (size_t t = 0; t < anim->textureTransforms.size(); ++t) {
                        const auto& tt = anim->textureTransforms[t];
                        std::printf("  texture animée %zu : %zu clés de translation (globale %d)", t, tt.translation.times.size(),
                                    tt.translation.globalSequence);
                        if (!tt.translation.values.empty())
                            std::printf(", de (%.2f %.2f) à (%.2f %.2f) en %u ms", tt.translation.values.front().x,
                                        tt.translation.values.front().y, tt.translation.values.back().x,
                                        tt.translation.values.back().y, tt.translation.times.back());
                        std::printf(", %zu de rotation, %zu d'échelle\n", tt.rotation.times.size(), tt.scale.times.size());
                    }
                }
                for (const auto& e : model->emitters) {
                    auto first = [](const auto& track) { return track.values.empty() ? 0.0f : float(track.values[0]); };
                    const glm::vec3 g = e.gravity.values.empty() ? glm::vec3(0.0f) : e.gravity.values[0];
                    std::printf("  émetteur : flags 0x%08x type %u mode %u os %u texture %u atlas %ux%u pos (%.2f %.2f %.2f)\n"
                                "    vitesse %.2f (var %.2f) cône %.2f/%.2f vie %.2f (var %.2f) débit %.1f (var %.1f) "
                                "zone %.2fx%.2f zsrc %.2f gravité (%.2f %.2f %.2f) traînée %.2f\n",
                                e.flags, e.type, e.blend, e.bone, model->textures[e.texture], e.rows, e.cols,
                                e.position.x, e.position.y, e.position.z, first(e.speed), first(e.speedVariation),
                                first(e.verticalRange), first(e.horizontalRange), first(e.lifespan), e.lifespanVary,
                                first(e.rate), e.rateVary, first(e.areaLength), first(e.areaWidth), first(e.zSource),
                                g.x, g.y, g.z, e.drag);
                    std::printf("    couleurs");
                    for (size_t k = 0; k < e.color.values.size(); ++k)
                        std::printf(" %.2f:(%.2f %.2f %.2f)", e.color.times[k], e.color.values[k].r, e.color.values[k].g,
                                    e.color.values[k].b);
                    std::printf("  alpha");
                    for (size_t k = 0; k < e.alpha.values.size(); ++k) std::printf(" %.2f", e.alpha.values[k]);
                    std::printf("  taille");
                    for (size_t k = 0; k < e.scale.values.size(); ++k)
                        std::printf(" (%.2f %.2f)", e.scale.values[k].x, e.scale.values[k].y);
                    std::printf("  var (%.2f %.2f) cases", e.scaleVary.x, e.scaleVary.y);
                    for (size_t k = 0; k < e.headCell.values.size(); ++k) std::printf(" %.0f", e.headCell.values[k]);
                    std::printf("  rotation %.2f+-%.2f, %.2f+-%.2f/s, actif %d clés\n", e.baseSpin, e.baseSpinVary,
                                e.spin, e.spinVary, int(e.enabled.values.size()));
                    std::printf("    tête %d traînée %d (%.2f s, %zu clés) orienté %d modèle \"%s\" alias \"%s\"\n", (e.flags & 0x20000) ? 1 : 0, (e.flags & 0x40000) ? 1 : 0, e.tailLength, e.tailCell.values.size(), (e.flags & 0x4) ? 1 : 0, e.geometryModel.c_str(), e.recursionModel.c_str());
                    std::printf("    scintillement : %.2f %% à %.2f/s, taille %.2f-%.2f\n", e.twinklePercent * 100.0f, e.twinkleSpeed, e.twinkleMin, e.twinkleMax);
                    std::printf("    EXP2 : couleur x%.2f, alpha x%.2f, seuil", e.colorMult, e.alphaMult);
                    for (size_t k = 0; k < e.alphaCutoff.values.size(); ++k) std::printf(" %.2f", e.alphaCutoff.values[k]);
                    if (e.multiTexture)
                        std::printf("  multi-texture %u : %u %u, échelle (%.2f %.2f), défilement (%.2f %.2f)+-(%.2f %.2f) "
                                    "(%.2f %.2f)+-(%.2f %.2f)", e.multiTexture, model->textures[e.texture2],
                                    model->textures[e.texture3], e.texScale.x, e.texScale.y, e.texSpeed[0].x,
                                    e.texSpeed[0].y, e.texSpeedVary[0].x, e.texSpeedVary[0].y, e.texSpeed[1].x,
                                    e.texSpeed[1].y, e.texSpeedVary[1].x, e.texSpeedVary[1].y);
                    std::printf("\n");
                }
                std::printf("  collisions : %zu triangles, boîte (%.1f %.1f %.1f)-(%.1f %.1f %.1f)\n",
                            model->collision.triangleCount(), model->collision.boundsMin().x,
                            model->collision.boundsMin().y, model->collision.boundsMin().z,
                            model->collision.boundsMax().x, model->collision.boundsMax().y,
                            model->collision.boundsMax().z);
            }
            return 0;
        }
        if (args[0] == "info") {
            for (size_t i = 0; i < maps.size(); ++i) {
                auto wdt = loadWdt(storage, maps[i]);
                if (!wdt) { std::printf("[%u] %s : WDT introuvable\n", maps[i].mapId, maps[i].name.c_str()); continue; }
                std::printf("[%u] %s : %d tuiles, MAID=%s, flags=0x%x\n", maps[i].mapId, maps[i].name.c_str(), wdt->tileCount(),
                            wdt->hasFileDataIds ? "oui" : "non", wdt->flags);
            }
            return 0;
        }

        if (args[0] == "maps") {
            const auto sounds = ZoneSoundTable::load(storage);
            const MapKind* kind = nullptr;
            for (const MapInfo& m : maps) {
                if (!kind || *kind != m.kind) std::printf("-- %s\n", mapKindLabel(m.kind));
                kind = &m.kind;
                auto wdt = loadWdt(storage, m);
                const glm::vec3 p = wdt ? defaultStart(storage, m, *wdt) : glm::vec3(0.0f);
                std::printf("%5u  %-24s %-36s %4d tuiles%s  départ (%.1f, %.1f, %.1f)%s\n", m.mapId, m.directory.c_str(),
                            m.name.c_str(), wdt ? wdt->tileCount() : 0, wdt && wdt->globalWmo ? " + WMO" : "", p.x, p.y,
                            p.z, m.start ? "" : " calculé");
                if (sounds) {
                    const uint32_t area = sounds->mapArea(m.mapId);
                    const ZoneSounds z = sounds->lookup(area);
                    std::printf("       zone %u : musique %u (%zu morceaux), ambiance %u\n", area, z.musicSet,
                                z.music[0].size(), z.ambienceSet);
                }
                if (sounds && wdt && !wdt->globalWmo) {
                    // Zones des chunks de la tuile de départ (MCNK, champ AreaId).
                    const int tx = int((kMapHalfSize - p.y) / kTileSize), ty = int((kMapHalfSize - p.x) / kTileSize);
                    std::set<uint32_t> areas;
                    if (tx >= 0 && ty >= 0 && tx < kMapTiles && ty < kMapTiles)
                        if (auto bytes = storage.read(wdt->tile(tx, ty).rootAdt)) {
                            ChunkReader reader(*bytes);
                            Chunk chunk;
                            while (reader.next(chunk))
                                if (chunk.id == fourcc("MCNK")) areas.insert(readAt<uint32_t>(chunk.data, 0x34));
                        }
                    for (uint32_t a : areas) {
                        const ZoneSounds z = sounds->lookup(a);
                        std::printf("       tuile %d_%d, zone %u (principale %u) : musique %u\n", tx, ty, a,
                                    sounds->parentArea(a), z.musicSet);
                    }
                }
            }
            return 0;
        }
        const int found = findMap(maps, args.size() > 1 ? args[1] : "0");
        if (found < 0) { std::fprintf(stderr, "Carte inconnue\n"); return 1; }
        const size_t index = size_t(found);
        auto wdt = loadWdt(storage, maps[index]);
        if (!wdt) { std::fprintf(stderr, "WDT introuvable\n"); return 1; }

        if (args[0] == "map") {
            for (int y = 0; y < kMapTiles; ++y) {
                for (int x = 0; x < kMapTiles; ++x) std::putchar(wdt->tile(x, y).present ? '#' : '.');
                std::putchar('\n');
            }
            return 0;
        }

        // wmos <carte> x y : bâtiments placés par la tuile (_obj0.adt).
        // near <carte> x y <jeuX> <jeuY> <jeuZ> <rayon> : doodads des bâtiments de la tuile proches d'un point.
        if (args[0] == "near" && args.size() >= 8) {
            const WdtTile& tile = wdt->tile(std::stoi(args[2]), std::stoi(args[3]));
            auto bytes = storage.read(tile.obj0);
            if (!bytes) { std::fprintf(stderr, "obj0 illisible\n"); return 1; }
            const glm::vec3 target(std::stof(args[4]), std::stof(args[5]), std::stof(args[6]));
            const float radius = std::stof(args[7]);
            for (const auto& p : parseObj0Wmos(*bytes)) {
                auto model = loadWmo(p.fileDataId, [&](uint32_t f) { return storage.read(f); });
                if (!model) continue;
                const glm::mat4 m = wmoPlacementMatrix(p);
                for (const auto& d : model->doodads) {
                    const glm::vec3 w(wmoDoodadMatrix(m, d) * glm::vec4(0, 0, 0, 1));
                    const glm::vec3 game(kMapHalfSize - w.z, kMapHalfSize - w.x, w.y);
                    if (glm::distance(game, target) > radius) continue;
                    auto m2 = loadM2(d.fileDataId, [&](uint32_t f) { return storage.read(f); });
                    std::printf("M2 %u à (%.1f %.1f %.1f) : %zu effets, %u lots, %u ignorés\n", d.fileDataId, game.x,
                                game.y, game.z, m2 ? m2->effects.size() : 0, m2 ? m2->batchCount : 0,
                                m2 ? m2->skippedBatches : 0);
                }
            }
            return 0;
        }
        // m2fx <carte> x y : doodads de la tuile qui ont des effets (lueurs, halos), avec leurs modes.
        if (args[0] == "m2fx" && args.size() >= 4) {
            const WdtTile& tile = wdt->tile(std::stoi(args[2]), std::stoi(args[3]));
            auto bytes = storage.read(tile.obj0);
            if (!bytes) { std::fprintf(stderr, "obj0 illisible\n"); return 1; }
            std::map<uint32_t, std::pair<int, glm::vec3>> ids;
            for (const auto& d : parseObj0Doodads(*bytes)) {
                auto& e = ids[d.fileDataId];
                if (e.first++ == 0) e.second = d.position;
            }
            for (const auto& [id, e] : ids) {
                auto model = loadM2(id, [&](uint32_t f) { return storage.read(f); });
                if (!model || model->effects.empty()) continue;
                int billboards = 0;
                for (const auto& v : model->vertices)
                    billboards += (v.flags & (kM2VertexBillboard | kM2VertexBillboardCylinder)) ? 1 : 0;
                std::printf("M2 %u x%d (ex. jeu %.0f %.0f %.0f) : %zu effets, %d sommets billboard :", id, e.first,
                            kMapHalfSize - e.second.z, kMapHalfSize - e.second.x, e.second.y, model->effects.size(),
                            billboards);
                for (const auto& fx : model->effects)
                    std::printf(" [mode %u, %u tri, a=%.2f]", fx.blend, fx.indexCount / 3, fx.color.a);
                std::printf("\n");
            }
            return 0;
        }
        if (args[0] == "wmos" && args.size() >= 4) {
            const WdtTile& tile = wdt->tile(std::stoi(args[2]), std::stoi(args[3]));
            auto bytes = storage.read(tile.obj0);
            if (!bytes) { std::fprintf(stderr, "obj0 illisible\n"); return 1; }
            for (const auto& p : parseObj0Wmos(*bytes))
                std::printf("  wmo %u uid=%u pos=(%.1f %.1f %.1f) rot=(%.1f %.1f %.1f) scale=%.2f\n", p.fileDataId,
                            p.uniqueId, p.position.x, p.position.y, p.position.z, p.rotation.x, p.rotation.y,
                            p.rotation.z, p.scale);
            // wmos <carte> x y liquides : position (coordonnées du jeu) de quelques sommets de leurs liquides.
            if (args.size() > 4)
                for (const auto& p : parseObj0Wmos(*bytes)) {
                    auto model = loadWmo(p.fileDataId, [&](uint32_t f) { return storage.read(f); });
                    if (!model || model->liquid.vertices.empty()) continue;
                    const glm::mat4 m = wmoPlacementMatrix(p);
                    const auto& vs = model->liquid.vertices;
                    const auto& is = model->liquid.indices;
                    for (size_t k = 0; k < is.size(); k += std::max<size_t>(1, is.size() / 5)) {
                        const size_t v = is[k];
                        const glm::vec3 w(m * glm::vec4(vs[v].position, 1.0f));
                        std::printf("    liquide de %u : jeu (%.1f %.1f %.1f) type %u profondeur %.1f\n", p.fileDataId,
                                    kMapHalfSize - w.z, kMapHalfSize - w.x, w.y, vs[v].kind, vs[v].depth);
                    }
                }
            return 0;
        }
        // wmoray <carte> x y <uid> <jeuX> <jeuY> <jeuZ> : rayon vertical dans un bâtiment (collisions / affichage).
        if (args[0] == "wmoray" && args.size() >= 8) {
            const WdtTile& tile = wdt->tile(std::stoi(args[2]), std::stoi(args[3]));
            auto bytes = storage.read(tile.obj0);
            if (!bytes) return 1;
            for (const auto& p : parseObj0Wmos(*bytes)) {
                if (p.uniqueId != std::stoul(args[4])) continue;
                auto model = loadWmo(p.fileDataId, [&](uint32_t f) { return storage.read(f); });
                const glm::mat4 m = wmoPlacementMatrix(p), inv = glm::inverse(m);
                const glm::vec3 g(std::stof(args[5]), std::stof(args[6]), std::stof(args[7]));
                const glm::vec3 world(kMapHalfSize - g.y, g.z, kMapHalfSize - g.x);
                const glm::vec3 o(inv * glm::vec4(world, 1.0f)), d(inv * glm::vec4(0, -1, 0, 0));
                float t = 500.0f;
                glm::vec3 n;
                const bool hit = model->collision.raycast(o, d, t, n);
                std::printf("collisions : %s t=%.2f\n", hit ? "touché" : "rien", hit ? t : 0.0f);
                CollisionMesh render;
                for (const auto& v : model->vertices) render.vertices.push_back(v.position);
                render.indices = model->indices;
                render.build();
                t = 500.0f;
                const bool hit2 = render.raycast(o, d, t, n);
                std::printf("affichage : %s t=%.2f\n", hit2 ? "touché" : "rien", hit2 ? t : 0.0f);
                t = 500.0f;
                const bool hit3 = model->liquidCollision.raycast(o, d, t, n);
                std::printf("liquide : %s t=%.2f\n", hit3 ? "touché" : "rien", hit3 ? t : 0.0f);
            }
            return 0;
        }
        // wmogroups <carte> tx ty uid x y z : groupes du WMO dont la boîte contient le point (coordonnées du jeu) :
        // drapeaux, lots de transition / intérieurs / extérieurs, couleurs de sommets moyennes de chaque sorte.
        // wmofind <carte> <tx> <ty> <uid> <fdid> : positions (repère du jeu) des doodads d'un modèle dans un bâtiment.
        if (args[0] == "wmofind" && args.size() >= 6) {
            const WdtTile& tile = wdt->tile(std::stoi(args[2]), std::stoi(args[3]));
            auto bytes = storage.read(tile.obj0);
            if (!bytes) return 1;
            const uint32_t wanted = uint32_t(std::stoul(args[5]));
            for (const auto& p : parseObj0Wmos(*bytes)) {
                if (p.uniqueId != std::stoul(args[4])) continue;
                auto model = loadWmo(p.fileDataId, [&](uint32_t f) { return storage.read(f); });
                if (!model) return 1;
                const glm::mat4 placement = wmoPlacementMatrix(p);
                for (size_t i = 0; i < model->doodads.size(); ++i) {
                    const WmoDoodad& d = model->doodads[i];
                    if (d.fileDataId != wanted) continue;
                    const glm::vec3 w(wmoDoodadMatrix(placement, d)[3]);
                    std::printf("doodad %zu : jeu (%.1f %.1f %.1f)%s\n", i, kMapHalfSize - w.z, kMapHalfSize - w.x, w.y,
                                d.interior ? " intérieur" : "");
                }
            }
            return 0;
        }
        if (args[0] == "wmogroups" && args.size() >= 8) {
            const WdtTile& tile = wdt->tile(std::stoi(args[2]), std::stoi(args[3]));
            auto bytes = storage.read(tile.obj0);
            if (!bytes) return 1;
            for (const auto& p : parseObj0Wmos(*bytes)) {
                if (p.uniqueId != std::stoul(args[4])) continue;
                const glm::mat4 inv = glm::inverse(wmoPlacementMatrix(p));
                const glm::vec3 g(std::stof(args[5]), std::stof(args[6]), std::stof(args[7]));
                const glm::vec3 world(kMapHalfSize - g.y, g.z, kMapHalfSize - g.x);
                const glm::vec3 r(inv * glm::vec4(world, 1.0f));
                const glm::vec3 local(r.x, -r.z, r.y);  // repère brut du WMO
                auto root = storage.read(p.fileDataId);
                std::vector<uint32_t> groups;
                uint32_t groupCount = 0;
                ChunkReader top(*root);
                Chunk c;
                while (top.next(c)) {
                    if (c.id == fourcc("MOHD")) {
                        groupCount = readAt<uint32_t>(c.data, 4);
                        const uint32_t amb = readAt<uint32_t>(c.data, 28);
                        std::printf("MOHD : %u groupes, ambiante %08x, drapeaux 0x%x\n", groupCount, amb, readAt<uint16_t>(c.data, 60));
                    }
                    if (c.id == fourcc("GFID"))
                        for (size_t o = 0; o + 4 <= c.data.size(); o += 4) groups.push_back(readAt<uint32_t>(c.data, o));
                }
                std::printf("point local (%.1f %.1f %.1f)\n", local.x, local.y, local.z);
                for (uint32_t gi = 0; gi < groupCount && gi < groups.size(); ++gi) {
                    auto gb = storage.read(groups[gi]);
                    if (!gb) continue;
                    ChunkReader gr(*gb);
                    std::span<const uint8_t> mogp;
                    while (gr.next(c))
                        if (c.id == fourcc("MOGP")) mogp = c.data;
                    if (mogp.size() < 0x44) continue;
                    glm::vec3 lo(readAt<float>(mogp, 0x0C), readAt<float>(mogp, 0x10), readAt<float>(mogp, 0x14));
                    glm::vec3 hi(readAt<float>(mogp, 0x18), readAt<float>(mogp, 0x1C), readAt<float>(mogp, 0x20));
                    const float margin = args.size() > 8 ? std::stof(args[8]) : 2.0f;
                    if (glm::any(glm::lessThan(local, lo - margin)) || glm::any(glm::greaterThan(local, hi + margin))) continue;
                    const uint32_t flags = readAt<uint32_t>(mogp, 8);
                    const uint16_t nTrans = readAt<uint16_t>(mogp, 0x28), nInt = readAt<uint16_t>(mogp, 0x2A),
                                   nExt = readAt<uint16_t>(mogp, 0x2C);
                    std::vector<std::span<const uint8_t>> mocv;
                    std::span<const uint8_t> moba;
                    ChunkReader sub(mogp.subspan(0x44));
                    while (sub.next(c)) {
                        if (c.id == fourcc("MOCV")) mocv.push_back(c.data);
                        if (c.id == fourcc("MOBA") && moba.empty()) moba = c.data;
                    }
                    std::printf("groupe %u (fdid %u) : drapeaux 0x%08x, lots %u trans / %u int / %u ext (MOBA %zu), %zu MOCV, "
                                "boîte (%.0f %.0f %.0f)-(%.0f %.0f %.0f)\n", gi, groups[gi], flags, nTrans, nInt, nExt,
                                moba.size() / 24, mocv.size(), lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
                    if (mocv.empty()) continue;
                    for (int kind = 0; kind < 3; ++kind) {
                        const size_t first = kind == 0 ? 0 : kind == 1 ? nTrans : size_t(nTrans) + nInt;
                        const size_t count = kind == 0 ? nTrans : kind == 1 ? nInt : nExt;
                        double sum[4] = {0, 0, 0, 0};
                        size_t n = 0;
                        for (size_t b = first; b < first + count && (b + 1) * 24 <= moba.size(); ++b) {
                            const uint16_t vmin = readAt<uint16_t>(moba, b * 24 + 18), vmax = readAt<uint16_t>(moba, b * 24 + 20);
                            for (uint32_t v = vmin; v <= vmax && (v + 1) * 4 <= mocv[0].size(); ++v) {
                                for (int k = 0; k < 4; ++k) sum[k] += mocv[0][v * 4 + size_t(k)];
                                ++n;
                            }
                        }
                        if (n) std::printf("    %s : %zu sommets, MOCV moyen BGRA (%.0f %.0f %.0f %.0f)\n",
                                           kind == 0 ? "transition" : kind == 1 ? "intérieur " : "extérieur ", n,
                                           sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n);
                    }
                }
            }
            return 0;
        }
        // wmolights <carte> tx ty uid x y z rayon : lumières MNLD du WMO proches d'un point (coordonnées du jeu).
        if (args[0] == "wmolights" && args.size() >= 9) {
            const WdtTile& tile = wdt->tile(std::stoi(args[2]), std::stoi(args[3]));
            auto bytes = storage.read(tile.obj0);
            if (!bytes) return 1;
            for (const auto& p : parseObj0Wmos(*bytes)) {
                if (p.uniqueId != std::stoul(args[4])) continue;
                const glm::mat4 inv = glm::inverse(wmoPlacementMatrix(p));
                const glm::vec3 g(std::stof(args[5]), std::stof(args[6]), std::stof(args[7]));
                const glm::vec3 r(inv * glm::vec4(kMapHalfSize - g.y, g.z, kMapHalfSize - g.x, 1.0f));
                const glm::vec3 local(r.x, -r.z, r.y);
                const float radius = std::stof(args[8]);
                auto root = storage.read(p.fileDataId);
                ChunkReader top(*root);
                Chunk c;
                while (top.next(c)) {
                    if (c.id != fourcc("MNLD")) continue;
                    const size_t stride = 184;
                    std::printf("MNLD : %zu lumières\n", c.data.size() / stride);
                    for (size_t o = 0; o + stride <= c.data.size(); o += stride) {
                        const glm::vec3 pos(readAt<float>(c.data, o + 20), readAt<float>(c.data, o + 24), readAt<float>(c.data, o + 28));
                        if (glm::length(pos - local) > radius) continue;
                        std::printf("  [%zu] (%.1f %.1f %.1f) d=%.1f :", o / stride, pos.x, pos.y, pos.z, glm::length(pos - local));
                        for (size_t k = 0; k < stride; k += 4) {
                            if (k >= 20 && k < 32) continue;
                            const uint32_t u = readAt<uint32_t>(c.data, o + k);
                            const float f = readAt<float>(c.data, o + k);
                            if (u == 0) std::printf(" %zu:0", k);
                            else if (std::abs(f) > 1e-4f && std::abs(f) < 1e6f) std::printf(" %zu:%g", k, f);
                            else std::printf(" %zu:#%08x", k, u);
                        }
                        std::printf("\n");
                    }
                }
            }
            return 0;
        }
        // doodads <carte> x y : doodads placés par la tuile (_obj0.adt).
        // scanparticles <carte> : émetteurs à traînée ou à modèle dans toute la carte (doodads des ADT et des WMO).
        if (args[0] == "scanparticles") {
            std::map<uint32_t, std::pair<int, std::string>> m2s;  // fdid -> (occurrences, exemple de position)
            std::set<uint32_t> wmos;
            for (int ty = 0; ty < 64; ++ty)
                for (int tx = 0; tx < 64; ++tx) {
                    const WdtTile& tile = wdt->tile(tx, ty);
                    if (!tile.present || tile.obj0 == 0) continue;
                    auto bytes = storage.read(tile.obj0);
                    if (!bytes) continue;
                    for (const auto& d : parseObj0Doodads(*bytes)) {
                        auto& e = m2s[d.fileDataId];
                        if (e.first++ == 0) {
                            char buf[96];
                            std::snprintf(buf, sizeof buf, "jeu (%.1f %.1f %.1f)", kMapHalfSize - d.position.z,
                                          kMapHalfSize - d.position.x, d.position.y);
                            e.second = buf;
                        }
                    }
                    for (const auto& w : parseObj0Wmos(*bytes))
                        if (wmos.insert(w.fileDataId).second) {
                            auto model = loadWmo(w.fileDataId, [&](uint32_t f) { return storage.read(f); });
                            if (!model) continue;
                            for (const auto& d : model->doodads) {
                                auto& e = m2s[d.fileDataId];
                                if (e.first++ == 0) e.second = "bâtiment " + std::to_string(w.fileDataId) + " uid " + std::to_string(w.uniqueId) + " tuile " + std::to_string(tx) + " " + std::to_string(ty);
                            }
                        }
                }
            std::printf("%zu modèles, %zu bâtiments\n", m2s.size(), wmos.size());
            for (const auto& [id, info] : m2s) {
                if (id == 0) continue;
                auto model = loadM2(id, [&](uint32_t f) { return storage.read(f); });
                if (!model) continue;
                for (const auto& e : model->emitters) {
                    const bool tail = (e.flags & 0x40000) != 0, mdl = !e.geometryModel.empty() || !e.recursionModel.empty();
                    if (!tail && !mdl) continue;
                    std::printf("M2 %u x%d %s : traînée %d (%.2f s) modèle \"%s\" alias \"%s\" flags 0x%08x\n", id, info.first,
                                info.second.c_str(), tail ? 1 : 0, e.tailLength, e.geometryModel.c_str(), e.recursionModel.c_str(), e.flags);
                }
            }
            return 0;
        }
        if (args[0] == "doodads" && args.size() >= 4) {
            const WdtTile& tile = wdt->tile(std::stoi(args[2]), std::stoi(args[3]));
            auto bytes = storage.read(tile.obj0);
            if (!bytes) { std::fprintf(stderr, "obj0 illisible\n"); return 1; }
            auto list = parseObj0Doodads(*bytes);
            std::printf("%zu doodads\n", list.size());
            for (size_t i = 0; i < list.size() && i < (args.size() > 4 ? list.size() : 8); ++i)
                std::printf("  m2 %u uid=%u pos=(%.1f %.1f %.1f) rot=(%.1f %.1f %.1f) scale=%.2f\n", list[i].fileDataId,
                            list[i].uniqueId, list[i].position.x, list[i].position.y, list[i].position.z,
                            list[i].rotation.x, list[i].rotation.y, list[i].rotation.z, list[i].scale);
            return 0;
        }
        // riverflow <carte> x y : courant des rivières (world/RiverFlow) ; carte de la tuile x y, un
        // caractère tous les 4 carrés (nord en haut) : flèches = sens du courant, majuscule = rapide,
        // . = eau immobile, ~ = océan ou pas de calcul, espace = terre.
        if (args[0] == "riverflow" && args.size() >= 4) {
            const std::atomic<bool> cancel{false};
            auto field = computeRiverFlow(storage, *wdt, cancel);
            if (!field) return 1;
            const auto& s = field->stats;
            std::printf("%d tuiles avec liquide, %d carrés courants, %d nappes (%d avec courant, %d carrés), %.1f s\n",
                        s.tiles, s.cells, s.regions, s.flowingRegions, s.flowingCells, s.seconds);
            const int tx = std::stoi(args[2]), ty = std::stoi(args[3]);
            for (int z = 0; z < 128; z += 4) {
                for (int x = 0; x < 128; x += 4) {
                    bool exists = false;
                    const glm::vec2 f = field->cell(tx * 128 + x, ty * 128 + z, &exists);
                    if (!exists) { std::putchar(' '); continue; }
                    const float speed = glm::length(f);
                    if (speed < 0.05f) { std::putchar('.'); continue; }
                    // x = est, z = sud : angle 0 = est.
                    const int octant = int(std::lround(std::atan2(f.y, f.x) / (3.14159265f / 4.0f))) & 7;
                    const char* arrows = speed > 0.5f ? ">\\V/<\\^/" : ">\\v/<\\^/";
                    std::putchar(arrows[octant]);
                }
                std::putchar('\n');
            }
            return 0;
        }
        // waterseam <carte> wowX wowY [rayon] : coins de liquide où les nappes voisines (instances MH2O,
        // tuiles) n'ont pas la même altitude, avant et après raccord des paliers (FlowField).
        if (args[0] == "waterseam" && args.size() >= 4) {
            const float wx = std::stof(args[2]), wy = std::stof(args[3]);
            const float radius = args.size() > 4 ? std::stof(args[4]) : 40.0f;
            const glm::vec3 center(kMapHalfSize - wy, 0.0f, kMapHalfSize - wx);
            const std::atomic<bool> cancel{false};
            auto field = computeRiverFlow(storage, *wdt, cancel);
            std::map<std::pair<long, long>, std::vector<std::pair<float, float>>> corners;
            const int tx0 = int(center.x / kTileSize), ty0 = int(center.z / kTileSize);
            for (int ty = ty0 - 1; ty <= ty0 + 1; ++ty)
                for (int tx = tx0 - 1; tx <= tx0 + 1; ++tx) {
                    if (tx < 0 || ty < 0 || tx >= kMapTiles || ty >= kMapTiles || !wdt->tile(tx, ty).present) continue;
                    auto bytes = storage.read(wdt->tile(tx, ty).rootAdt);
                    if (!bytes) continue;
                    auto built = buildTerrainTile(*bytes, {}, (wdt->flags & 0x84) != 0, tx, ty);
                    if (!built) continue;
                    for (const auto& v : built->water.vertices) {
                        if (std::abs(v.position.x - center.x) > radius || std::abs(v.position.z - center.z) > radius) continue;
                        const float after = field ? field->blendedHeight(v.position) : v.position.y;
                        if (std::getenv("SEAMVERTS"))
                            std::printf("v wow (%.1f, %.1f) h %.2f sol %.2f\n", kMapHalfSize - v.position.z,
                                        kMapHalfSize - v.position.x, v.position.y, v.position.y - v.depth);
                        corners[{std::lround(v.position.x / kUnitSize), std::lround(v.position.z / kUnitSize)}]
                            .push_back({v.position.y, after});
                    }
                }
            int seams = 0, fixed = 0;
            for (const auto& [key, list] : corners) {
                float lo = 1e9f, hi = -1e9f, lo2 = 1e9f, hi2 = -1e9f;
                for (auto [a, b] : list) { lo = std::min(lo, a); hi = std::max(hi, a); lo2 = std::min(lo2, b); hi2 = std::max(hi2, b); }
                if (hi - lo < 0.01f) continue;
                if (field) {  // sommet de carrés inexistants (hors du masque de l'instance) : non dessiné
                    bool any = false;
                    for (int dz = -1; dz <= 0; ++dz)
                        for (int dx = -1; dx <= 0; ++dx) any = any || !std::isnan(field->cellLevel(int(key.first) + dx, int(key.second) + dz));
                    if (!any) continue;
                }
                ++seams;
                if (hi2 - lo2 < 0.01f) { ++fixed; continue; }
                std::printf("coin wow (%.1f, %.1f) : %zu sommets, avant %.2f..%.2f, après %.2f..%.2f\n",
                            kMapHalfSize - float(key.second) * kUnitSize, kMapHalfSize - float(key.first) * kUnitSize,
                            list.size(), lo, hi, lo2, hi2);
                if (field)
                    std::printf("   carrés : %.2f %.2f / %.2f %.2f\n", field->cellLevel(int(key.first) - 1, int(key.second) - 1),
                                field->cellLevel(int(key.first), int(key.second) - 1), field->cellLevel(int(key.first) - 1, int(key.second)),
                                field->cellLevel(int(key.first), int(key.second)));
            }
            std::printf("%zu coins, %d avec écart, %d raccordés\n", corners.size(), seams, fixed);
            if (field && std::getenv("SEAMGRID")) {
                const int gx0 = int(center.x / kUnitSize), gz0 = int(center.z / kUnitSize);
                const int half = std::atoi(std::getenv("SEAMGRID"));
                std::printf("grille : x vers l'est (wowY décroissant), z vers le sud (wowX décroissant)\n");
                for (int dz = -half; dz <= half; ++dz) {
                    for (int dx = -half; dx <= half; ++dx) {
                        const float l = field->cellLevel(gx0 + dx, gz0 + dz);
                        if (std::isnan(l)) std::printf("   .  "); else std::printf("%6.2f", l);
                    }
                    std::printf("\n");
                }
            }
            return 0;
        }
        // waterslope <carte> x y [rayon] : pente des surfaces de liquide (tuile x y, ou carré de tuiles
        // autour) : histogramme des pentes des triangles et altitude de l'eau par chunk.
        if (args[0] == "waterslope" && args.size() >= 4) {
            const int cx = std::stoi(args[2]), cy = std::stoi(args[3]);
            const int radius = args.size() > 4 ? std::stoi(args[4]) : 0;
            int histogram[6] = {};
            const float edges[5] = {0.001f, 0.01f, 0.03f, 0.1f, 0.3f};
            for (int y = cy - radius; y <= cy + radius; ++y)
                for (int x = cx - radius; x <= cx + radius; ++x) {
                    if (x < 0 || y < 0 || x >= kMapTiles || y >= kMapTiles || !wdt->tile(x, y).present) continue;
                    auto bytes = storage.read(wdt->tile(x, y).rootAdt);
                    if (!bytes) continue;
                    auto built = buildTerrainTile(*bytes, {}, (wdt->flags & 0x84) != 0, x, y);
                    if (!built) continue;
                    const auto& w = built->water;
                    if (radius == 0) {
                        // Altitude de l'eau par chunk (carte 16 x 16, -- : sans eau), en coordonnées du jeu.
                        float level[256];
                        std::fill(std::begin(level), std::end(level), -1e9f);
                        glm::vec2 origin(1e9f);
                        for (const auto& v : built->mesh.vertices)
                            origin = glm::min(origin, glm::vec2(v.position.x, v.position.z));
                        for (const auto& v : w.vertices) {
                            const float lx = v.position.x - origin.x, lz = v.position.z - origin.y;
                            const int ci = std::clamp(int(lx / kChunkSize), 0, 15), cj = std::clamp(int(lz / kChunkSize), 0, 15);
                            level[cj * 16 + ci] = std::max(level[cj * 16 + ci], v.position.y);
                        }
                        for (int j = 0; j < 16; ++j) {
                            for (int i = 0; i < 16; ++i)
                                if (level[j * 16 + i] < -1e8f) std::printf("   --"); else std::printf(" %4.0f", level[j * 16 + i]);
                            std::printf("\n");
                        }
                    }
                    for (size_t i = 0; i + 2 < w.indices.size(); i += 3) {
                        const glm::vec3 a = w.vertices[w.indices[i]].position, b = w.vertices[w.indices[i + 1]].position,
                                        c = w.vertices[w.indices[i + 2]].position;
                        const glm::vec3 n = glm::normalize(glm::cross(b - a, c - a));
                        const float slope = std::sqrt(std::max(1.0f - n.y * n.y, 0.0f)) / std::max(std::abs(n.y), 1e-4f);
                        int k = 0;
                        while (k < 5 && slope >= edges[k]) ++k;
                        ++histogram[k];
                    }
                }
            std::printf("Triangles de liquide par pente : <0,1%% %d | <1%% %d | <3%% %d | <10%% %d | <30%% %d | >=30%% %d\n",
                        histogram[0], histogram[1], histogram[2], histogram[3], histogram[4], histogram[5]);
            return 0;
        }
        if (args[0] == "adt" && args.size() >= 4) {
            const int x = std::stoi(args[2]), y = std::stoi(args[3]);
            const WdtTile& tile = wdt->tile(x, y);
            std::printf("Tuile %d,%d : present=%d root=%u obj0=%u tex0=%u\n", x, y, tile.present, tile.rootAdt,
                        tile.obj0, tile.tex0);
            auto bytes = storage.read(tile.rootAdt);
            if (!bytes) { std::fprintf(stderr, "ADT illisible\n"); return 1; }
            std::printf("ADT : %zu octets\n", bytes->size());
            auto chunks = inspectAdtChunks(*bytes);
            for (size_t i = 0; i < chunks.size(); i += 85) {
                const auto& c = chunks[i];
                // Position attendue du coin du chunk en coordonnées du jeu.
                const float expectX = kMapHalfSize - (float(y) * kTileSize + float(c.indexY) * kChunkSize);
                const float expectY = kMapHalfSize - (float(x) * kTileSize + float(c.indexX) * kChunkSize);
                std::printf("  MCNK %zu idx=(%u,%u) flags=0x%x pos=(%.1f, %.1f, %.1f) attendu=(%.1f, %.1f)\n", i,
                            c.indexX, c.indexY, c.flags, c.position[0], c.position[1], c.position[2], expectX,
                            expectY);
            }
            auto tex0 = storage.read(tile.tex0);
            auto built = buildTerrainTile(*bytes, tex0 ? std::span<const uint8_t>(*tex0) : std::span<const uint8_t>{},
                                          (wdt->flags & 0x84) != 0, x, y);
            if (built) {
                const auto& mesh = built->mesh;
                std::printf("Maillage : %zu sommets, %zu triangles, altitude %.1f .. %.1f, %zu textures\n",
                            mesh.vertices.size(), mesh.indices.size() / 3, mesh.minHeight, mesh.maxHeight,
                            built->diffuseTextures.size());
                std::printf("Ombres précalculées (MCSH) : %d chunks sur 256\n", built->shadowChunks);
                // Liquides : un sommet par nature (coordonnées du jeu), pour y placer la caméra.
                bool seen[4] = {};
                for (const auto& v : built->water.vertices) {
                    if (v.kind >= 4 || seen[v.kind]) continue;
                    seen[v.kind] = true;
                    std::printf("Liquide %u en (%.1f %.1f %.1f), profondeur %.1f\n", v.kind,
                                kMapHalfSize - v.position.z, kMapHalfSize - v.position.x, v.position.y, v.depth);
                }
                // Masque alpha du chunk 0, couche 1, en ASCII (une ligne sur 4).
                for (int ty = 0; ty < 64; ty += 4) {
                    for (int tx = 0; tx < 64; tx += 2)
                        std::putchar(" .:-=+*#%@"[built->alphaMaps[size_t(ty * 64 + tx) * 4] * 9 / 255]);
                    std::putchar('\n');
                }
            }
            return 0;
        }
        // groundfx <carte> <x> <y> : effets de sol (herbes) des couches de texture d'une tuile.
        if (args[0] == "groundfx" && args.size() >= 4) {
            const int x = std::stoi(args[2]), y = std::stoi(args[3]);
            auto tex0 = storage.read(wdt->tile(x, y).tex0);
            auto root = storage.read(wdt->tile(x, y).rootAdt);
            if (!tex0 || !root) { std::fprintf(stderr, "tuile illisible\n"); return 1; }
            std::map<uint32_t, int> effects;  // effet -> couches
            int layers = 0;
            ChunkReader reader(*tex0);
            Chunk chunk;
            while (reader.next(chunk)) {
                if (chunk.id != fourcc("MCNK")) continue;
                ChunkReader sub(chunk.data);
                Chunk s;
                while (sub.next(s))
                    if (s.id == fourcc("MCLY"))
                        for (size_t l = 0; l < s.data.size() / 16; ++l, ++layers) ++effects[readAt<uint32_t>(s.data, l * 16 + 12)];
            }
            int lowNonZero = 0, noEffect = 0, mcnk = 0;
            ChunkReader rootReader(*root);
            while (rootReader.next(chunk)) {
                if (chunk.id == fourcc("MCNK") && chunk.data.size() >= 128) {
                    ++mcnk;
                    for (int i = 0; i < 16; ++i) lowNonZero += chunk.data[0x40 + i] ? 1 : 0;
                    for (int i = 0; i < 8; ++i) noEffect += std::popcount(unsigned(chunk.data[0x50 + i]));
                } else if (chunk.id != fourcc("MCNK")) {
                    char id[5] = {char(chunk.id >> 24), char(chunk.id >> 16), char(chunk.id >> 8), char(chunk.id), 0};
                    std::printf("racine %s : %zu octets\n", id, chunk.data.size());
                }
            }
            std::printf("%d couches, %d MCNK racine, octets de carte basse résolution non nuls %d, cellules sans effet %d\n",
                        layers, mcnk, lowNonZero, noEffect);
            auto texBytes = storage.read(1308499u), doodadBytes = storage.read(1308057u);
            auto textures = texBytes ? Db2::parse(std::move(*texBytes)) : std::nullopt;
            auto doodads = doodadBytes ? Db2::parse(std::move(*doodadBytes)) : std::nullopt;
            for (auto [effect, count] : effects) {
                std::printf("effet %u : %d couches", effect, count);
                const Db2::Row* row = textures ? textures->find(effect) : nullptr;
                if (row) {
                    std::printf(", densité %u, son %u :", textures->get(*row, 0), textures->get(*row, 1));
                    for (uint32_t i = 0; i < 4; ++i) {
                        const uint32_t d = textures->get(*row, 2, i) & 0xFFFF;
                        const Db2::Row* dr = doodads && d ? doodads->find(d) : nullptr;
                        std::printf(" [doodad %u poids %u modèle %u", d, textures->get(*row, 3, i) & 0xFF,
                                    dr ? doodads->get(*dr, 0) : 0);
                        if (dr)
                            std::printf(" flags 0x%x anim %.2f taille %.2f-%.2f rot %.2f-%.2f", doodads->get(*dr, 1),
                                        doodads->getFloat(*dr, 2), doodads->getFloat(*dr, 4), doodads->getFloat(*dr, 5),
                                        doodads->getFloat(*dr, 6), doodads->getFloat(*dr, 7));
                        std::printf("]");
                    }
                }
                std::printf("\n");
            }
            return 0;
        }
        // layers <carte> : nombre de couches de texture par chunk sur toute la carte (histogramme).
        if (args[0] == "layers") {
            size_t histogram[16] = {};
            int worst = 0, worstX = 0, worstY = 0;
            for (int y = 0; y < kMapTiles; ++y)
                for (int x = 0; x < kMapTiles; ++x) {
                    if (!wdt->tile(x, y).present) continue;
                    auto bytes = storage.read(wdt->tile(x, y).tex0);
                    if (!bytes) continue;
                    ChunkReader reader(*bytes);
                    Chunk chunk;
                    while (reader.next(chunk)) {
                        if (chunk.id != fourcc("MCNK")) continue;
                        ChunkReader sub(chunk.data);
                        Chunk s;
                        while (sub.next(s))
                            if (s.id == fourcc("MCLY")) {
                                const int n = int(std::min<size_t>(s.data.size() / 16, 15));
                                ++histogram[n];
                                if (n > worst) { worst = n; worstX = x; worstY = y; }
                            }
                    }
                }
            for (int n = 0; n < 16; ++n)
                if (histogram[n]) std::printf("%2d couches : %zu chunks\n", n, histogram[n]);
            std::printf("Maximum %d (tuile %d_%d)\n", worst, worstX, worstY);
            return 0;
        }
        if (args[0] == "tex0" && args.size() >= 4) {
            const int x = std::stoi(args[2]), y = std::stoi(args[3]);
            auto bytes = storage.read(wdt->tile(x, y).tex0);
            if (!bytes) { std::fprintf(stderr, "tex0 illisible\n"); return 1; }
            ChunkReader reader(*bytes);
            Chunk chunk;
            int mcnk = 0;
            std::vector<uint32_t> diffuse;
            while (reader.next(chunk)) {
                char id[5] = {char(chunk.id >> 24), char(chunk.id >> 16), char(chunk.id >> 8), char(chunk.id), 0};
                if (chunk.id == fourcc("MCNK")) {
                    // tex0 <carte> x y [chunk] : couches d'un chunk précis (sinon les deux premiers).
                    const int wanted = args.size() >= 5 ? std::stoi(args[4]) : -1;
                    if (wanted >= 0 ? mcnk++ == wanted : mcnk++ < 2) {
                        std::printf("MCNK %d (%zu octets) :", mcnk - 1, chunk.data.size());
                        ChunkReader sub(chunk.data);
                        Chunk s;
                        while (sub.next(s)) {
                            char sid[5] = {char(s.id >> 24), char(s.id >> 16), char(s.id >> 8), char(s.id), 0};
                            std::printf(" %s(%zu)", sid, s.data.size());
                            if (s.id == fourcc("MCLY"))
                                for (size_t l = 0; l < s.data.size() / 16; ++l)
                                    std::printf(" [tex=%u flags=0x%x ofs=%u]", readAt<uint32_t>(s.data, l * 16),
                                                readAt<uint32_t>(s.data, l * 16 + 4), readAt<uint32_t>(s.data, l * 16 + 8));
                        }
                        std::printf("\n");
                    }
                    continue;
                }
                std::printf("%s : %zu octets\n", id, chunk.data.size());
                if (chunk.id == fourcc("MDID"))
                    for (size_t i = 0; i < chunk.data.size() / 4; ++i) diffuse.push_back(readAt<uint32_t>(chunk.data, i * 4));
                if (chunk.id == fourcc("MTXP"))
                    for (size_t i = 0; i < chunk.data.size() / 16; ++i)
                        std::printf("  MTXP[%zu] flags=0x%x heightScale=%.2f heightOffset=%.2f\n", i,
                                    readAt<uint32_t>(chunk.data, i * 16), readAt<float>(chunk.data, i * 16 + 4),
                                    readAt<float>(chunk.data, i * 16 + 8));
            }
            std::printf("%d MCNK\n", mcnk);
            for (uint32_t fdid : diffuse) {
                auto tex = storage.read(fdid);
                auto blp = tex ? parseBlp(*tex) : std::nullopt;
                if (!blp) {
                    std::printf("  BLP %u : illisible (%zu octets", fdid, tex ? tex->size() : 0);
                    if (tex) for (size_t i = 0; i < 24 && i < tex->size(); ++i) std::printf(" %02x", (*tex)[i]);
                    std::printf(")\n");
                    continue;
                }
                std::printf("  BLP %u : %ux%u format=%d mips=%zu\n", fdid, blp->mips[0].width, blp->mips[0].height,
                            int(blp->format), blp->mips.size());
            }
            return 0;
        }
        if (args[0] == "liquids") {
            // Formats de sommets et natures de liquides déduits, sur toute la carte.
            LiquidStats total;
            for (int y = 0; y < kMapTiles; ++y)
                for (int x = 0; x < kMapTiles; ++x) {
                    if (!wdt->tile(x, y).present) continue;
                    auto bytes = storage.read(wdt->tile(x, y).rootAdt);
                    if (!bytes) continue;
                    const LiquidStats s = inspectLiquids(*bytes);
                    for (int i = 0; i < 5; ++i) total.byVertexFormat[i] += s.byVertexFormat[i];
                    for (int i = 0; i < 4; ++i) total.byKind[i] += s.byKind[i];
                    if (s.byKind[2]) std::printf("lave/slime : tuile %d_%d (%d instances)\n", x, y, s.byKind[2]);
                }
            std::printf("LVF 0=%d 1=%d 2=%d 3=%d sans=%d\n", total.byVertexFormat[0], total.byVertexFormat[1],
                        total.byVertexFormat[2], total.byVertexFormat[3], total.byVertexFormat[4]);
            std::printf("eau=%d océan=%d lave=%d slime=%d\n", total.byKind[0], total.byKind[1], total.byKind[2],
                        total.byKind[3]);
            return 0;
        }
        if (args[0] == "water") {
            // Statistiques MH2O sur toute la carte : (type, lvf, vertexData?) -> nombre d'instances.
            std::map<std::tuple<int, int, int>, int> stats;
            std::map<int, std::pair<int, int>> example;
            for (int y = 0; y < kMapTiles; ++y)
                for (int x = 0; x < kMapTiles; ++x) {
                    if (!wdt->tile(x, y).present) continue;
                    auto bytes = storage.read(wdt->tile(x, y).rootAdt);
                    if (!bytes) continue;
                    ChunkReader reader(*bytes);
                    Chunk chunk;
                    while (reader.next(chunk)) {
                        if (chunk.id != fourcc("MH2O")) continue;
                        for (int c = 0; c < 256; ++c) {
                            const uint32_t ofs = readAt<uint32_t>(chunk.data, size_t(c) * 12);
                            const uint32_t count = readAt<uint32_t>(chunk.data, size_t(c) * 12 + 4);
                            for (uint32_t i = 0; i < count && ofs; ++i) {
                                const size_t o = ofs + i * 24;
                                const int type = readAt<uint16_t>(chunk.data, o);
                                const int lvf = readAt<uint16_t>(chunk.data, o + 2);
                                const int hasVerts = readAt<uint32_t>(chunk.data, o + 20) != 0;
                                stats[{type, lvf, hasVerts}]++;
                                example.emplace(type, std::make_pair(x, y));
                            }
                        }
                    }
                }
            for (const auto& [key, n] : stats)
                std::printf("type=%d lvf/obj=%d vertices=%d : %d instances (ex. tuile %d_%d)\n", std::get<0>(key),
                            std::get<1>(key), std::get<2>(key), n, example[std::get<0>(key)].first,
                            example[std::get<0>(key)].second);
            return 0;
        }
        std::fprintf(stderr, "Commande inconnue\n");
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Erreur : %s\n", e.what());
        return 1;
    }
}
