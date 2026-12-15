#pragma once
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_set>
#include <vector>

#include "casc/CascStorage.hpp"
#include "formats/Adt.hpp"
#include "formats/Wdt.hpp"

namespace wow {

inline int tileKey(int x, int y) { return y * kMapTiles + x; }

struct LoadedTile {
    int key;
    std::optional<TerrainTile> tile;  // vide si la tuile est illisible
};

// Charge les tuiles ADT en arrière-plan (lecture CASC + construction du maillage).
class TerrainStreamer {
public:
    TerrainStreamer(const CascStorage& storage, const Wdt& wdt, unsigned threadCount);
    ~TerrainStreamer();
    TerrainStreamer(const TerrainStreamer&) = delete;
    TerrainStreamer& operator=(const TerrainStreamer&) = delete;

    // Remplace la file d'attente par ces tuiles (par priorité décroissante). Les tuiles déjà
    // chargées ou en cours de chargement sont ignorées.
    void setWanted(const std::vector<int>& keys);
    // La tuile a été déchargée : elle pourra être redemandée.
    void forget(int key);
    std::vector<LoadedTile> takeReady();
    size_t queuedCount() const;
    // Plus rien en attente, en cours ou à récupérer.
    bool idle() const;
    // Tuiles demandées pas encore rendues par takeReady() (en file, en lecture ou prêtes).
    size_t pendingCount() const;

private:
    void run();

    const CascStorage& storage_;
    const Wdt& wdt_;
    std::vector<std::thread> workers_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<int> queue_;
    std::unordered_set<int> queued_;  // dans queue_
    std::unordered_set<int> taken_;   // en cours, prêtes ou livrées
    std::vector<LoadedTile> ready_;
    int loading_ = 0;
    bool stop_ = false;
};

} // namespace wow
