#pragma once
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <glm/vec3.hpp>

#include "formats/Adt.hpp"

namespace wow {

// Ombres du relief calculées à partir des hauteurs (les ADT de WoW Forever n'ont pas d'ombres
// précalculées MCSH). Pour chaque tuile, une carte de 256 x 256 texels (2,08 yards) RG8 :
//   R = part de la lumière du soleil (ou de la lune) qui atteint le sol, ombres portées par le
//       relief des tuiles voisines comprises (pénombre douce) ;
//   G = occlusion ambiante (creux, fonds de vallée, pieds de falaise).
// Le calcul tourne sur des threads de fond ; il est relancé quand le soleil a tourné.
class TerrainShadows {
public:
    static constexpr int kSize = 256;

    struct Result {
        int key;
        std::vector<uint8_t> rg;  // kSize x kSize x 2
    };

    TerrainShadows();
    ~TerrainShadows();
    TerrainShadows(const TerrainShadows&) = delete;
    TerrainShadows& operator=(const TerrainShadows&) = delete;

    void add(int key, int tileX, int tileY, const TerrainHeights& heights);
    void remove(int key);
    void clear();
    // Direction vers la source de lumière (normalisée) et position de la caméra (priorités).
    void update(const glm::vec3& lightDirection, const glm::vec3& cameraPos);
    std::vector<Result> takeResults();
    bool idle() const;

private:
    struct Grid;  // hauteurs des sommets extérieurs, 129 x 129
    struct Tile {
        int tileX, tileY;
        std::shared_ptr<const Grid> grid;
        std::shared_ptr<const std::vector<uint8_t>> ao;  // calculée une fois
        glm::vec3 computedFor{0.0f};                     // direction du dernier calcul
        bool computing = false;
        uint64_t generation = 0;
    };
    struct Snapshot;

    void workerLoop();
    bool pickJob(int& key, Tile& copy, glm::vec3& light);

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::unordered_map<int, Tile> tiles_;
    glm::vec3 light_{0.0f, 1.0f, 0.0f};
    glm::vec3 camera_{0.0f};
    std::vector<Result> results_;
    uint64_t generation_ = 0;
    int busy_ = 0;
    bool stop_ = false;
    std::vector<std::thread> workers_;
};

} // namespace wow
