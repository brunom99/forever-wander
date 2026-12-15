#pragma once
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace wow {

// Accès en lecture seule au stockage CASC local d'une installation de WoW.
// Thread-safe : les lectures sont sérialisées par un mutex.
class CascStorage {
public:
    // installPath : dossier racine du jeu (celui qui contient .build.info).
    // product : code produit de .build.info (ex. "wowf"), vide = premier trouvé.
    CascStorage(const std::string& installPath, const std::string& product);
    ~CascStorage();
    CascStorage(const CascStorage&) = delete;
    CascStorage& operator=(const CascStorage&) = delete;

    std::optional<std::vector<uint8_t>> read(uint32_t fileDataId) const;
    std::optional<std::vector<uint8_t>> read(const std::string& path) const;
    // Diagnostic : pourquoi un fichier est-il illisible (codes d'erreur CascLib) ?
    std::string diagnose(uint32_t fileDataId) const;

    // Nombre de fichiers connus du stockage (diagnostic).
    uint64_t fileCount() const;

private:
    std::optional<std::vector<uint8_t>> readImpl(const void* name, uint32_t openFlags) const;

    void* handle_ = nullptr;
    mutable std::mutex mutex_;
};

} // namespace wow
