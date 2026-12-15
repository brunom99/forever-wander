#pragma once
#include <optional>
#include <string>
#include <vector>

namespace wow {

// Une installation du jeu : dossier racine (celui qui contient .build.info) et produit CASC actif.
struct GameInstall {
    std::string path;     // UTF-8, séparateurs '/'
    std::string product;  // code produit de .build.info (ex. "wowf", "wow", "wow_classic_era")
    std::string version;  // ex. "1.60.1.71346"
};

// Produits actifs déclarés par le .build.info d'un dossier (vide si le dossier n'en a pas).
std::vector<GameInstall> readBuildInfo(const std::string& folder);

// Toutes les installations trouvées sur la machine, sans doublon : registre Windows (clés Blizzard et
// désinstallation), base de l'agent Battle.net (product.db), puis dossiers usuels de chaque lecteur.
// Un chemin trouvé dans un sous-dossier (ex. "_retail_") est remonté jusqu'au dossier de .build.info.
std::vector<GameInstall> findGameInstalls();

// Choisit l'installation à ouvrir. `path` vide : détection automatique ; `product` vide : le produit
// préféré parmi ceux trouvés (WoW Forever d'abord, celui sur lequel le viewer est testé). En cas
// d'échec, `error` explique ce qui a été cherché et comment préciser le dossier.
std::optional<GameInstall> locateGame(const std::string& path, const std::string& product, std::string& error);

} // namespace wow
