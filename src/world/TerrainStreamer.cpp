#include "world/TerrainStreamer.hpp"

#include <algorithm>
#include <utility>

namespace wow {

TerrainStreamer::TerrainStreamer(const CascStorage& storage, const Wdt& wdt, unsigned threadCount)
    : storage_(storage), wdt_(wdt) {
    for (unsigned i = 0; i < std::max(threadCount, 1u); ++i) workers_.emplace_back([this] { run(); });
}

TerrainStreamer::~TerrainStreamer() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    for (auto& worker : workers_) worker.join();
}

void TerrainStreamer::setWanted(const std::vector<int>& keys) {
    {
        std::lock_guard lock(mutex_);
        queue_.clear();
        queued_.clear();
        for (int key : keys) {
            if (taken_.contains(key) || queued_.contains(key)) continue;
            queue_.push_back(key);
            queued_.insert(key);
        }
    }
    wake_.notify_all();
}

void TerrainStreamer::forget(int key) {
    std::lock_guard lock(mutex_);
    taken_.erase(key);
}

std::vector<LoadedTile> TerrainStreamer::takeReady() {
    std::lock_guard lock(mutex_);
    return std::exchange(ready_, {});
}

size_t TerrainStreamer::queuedCount() const {
    std::lock_guard lock(mutex_);
    return queue_.size();
}

size_t TerrainStreamer::pendingCount() const {
    std::lock_guard lock(mutex_);
    return queue_.size() + size_t(loading_) + ready_.size();
}

bool TerrainStreamer::idle() const {
    std::lock_guard lock(mutex_);
    return queue_.empty() && loading_ == 0 && ready_.empty();
}

void TerrainStreamer::run() {
    for (;;) {
        int key;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            key = queue_.front();
            queue_.pop_front();
            queued_.erase(key);
            taken_.insert(key);
            ++loading_;
        }

        const int x = key % kMapTiles, y = key / kMapTiles;
        LoadedTile result{key, std::nullopt};
        const WdtTile& entry = wdt_.tile(x, y);
        if (auto root = storage_.read(entry.rootAdt)) {
            auto tex0 = storage_.read(entry.tex0);
            const bool bigAlpha = (wdt_.flags & 0x84) != 0;  // masques alpha 8 bits
            result.tile = buildTerrainTile(*root, tex0 ? std::span<const uint8_t>(*tex0) : std::span<const uint8_t>{},
                                           bigAlpha, x, y);
            if (result.tile)
                if (auto obj0 = storage_.read(entry.obj0)) {
                    result.tile->wmos = parseObj0Wmos(*obj0);
                    result.tile->doodads = parseObj0Doodads(*obj0);
                }
        }

        std::lock_guard lock(mutex_);
        ready_.push_back(std::move(result));
        --loading_;
    }
}

} // namespace wow
