#include "casc/GameLocator.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace wow {
namespace fs = std::filesystem;

namespace {

std::string toUtf8(const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
}

fs::path fromUtf8(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

// Le dossier qui contient .build.info, en remontant depuis `start` (le registre pointe souvent vers un
// sous-dossier comme "_retail_" ou "_forever_").
std::optional<fs::path> findRoot(fs::path start) {
    std::error_code ec;
    start = fs::absolute(start, ec).lexically_normal();
    for (int depth = 0; depth < 4 && !start.empty(); ++depth) {
        if (fs::is_regular_file(start / ".build.info", ec)) return start;
        // Sous-dossier "_retail_" etc. : remonter ; "C:\" : s'arrêter.
        const fs::path parent = start.has_relative_path() ? start.parent_path() : fs::path();
        if (parent == start) break;
        start = parent;
    }
    return std::nullopt;
}

std::vector<std::string> split(const std::string& line, char sep) {
    std::vector<std::string> out;
    std::string item;
    std::istringstream in(line);
    while (std::getline(in, item, sep)) out.push_back(item);
    if (!line.empty() && line.back() == sep) out.emplace_back();
    return out;
}

// Rang de préférence d'un produit : WoW Forever (testé) d'abord, puis les autres clients de WoW.
int productRank(const std::string& product) {
    static const char* order[] = {"wowf", "wow_classic_era", "wow_classic", "wow", "wowt", "wow_beta"};
    for (int i = 0; i < int(std::size(order)); ++i)
        if (product == order[i]) return i;
    return int(std::size(order));
}

#ifdef _WIN32
std::wstring readRegistryString(HKEY root, const std::wstring& key, const wchar_t* value) {
    DWORD size = 0;
    if (RegGetValueW(root, key.c_str(), value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, nullptr, &size) !=
            ERROR_SUCCESS ||
        size < sizeof(wchar_t))
        return {};
    std::wstring text(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, key.c_str(), value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, text.data(), &size) !=
        ERROR_SUCCESS)
        return {};
    text.resize(wcsnlen(text.c_str(), text.size()));
    return text;
}

std::vector<std::wstring> registrySubkeys(HKEY root, const std::wstring& key) {
    std::vector<std::wstring> out;
    HKEY handle;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ, &handle) != ERROR_SUCCESS) return out;
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD length = DWORD(std::size(name));
        if (RegEnumKeyExW(handle, i, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        out.emplace_back(name, length);
    }
    RegCloseKey(handle);
    return out;
}

// Chemins candidats du registre : InstallPath des clés « Blizzard Entertainment\World of Warcraft* », et
// InstallLocation des programmes installés dont le nom contient « Warcraft ».
void registryCandidates(std::vector<fs::path>& out) {
    const HKEY roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
    for (HKEY root : roots)
        for (const wchar_t* base : {L"SOFTWARE\\WOW6432Node\\Blizzard Entertainment", L"SOFTWARE\\Blizzard Entertainment"})
            for (const auto& sub : registrySubkeys(root, base)) {
                if (sub.find(L"Warcraft") == std::wstring::npos) continue;
                const std::wstring path = readRegistryString(root, std::wstring(base) + L"\\" + sub, L"InstallPath");
                if (!path.empty()) out.emplace_back(path);
            }
    for (HKEY root : roots)
        for (const wchar_t* base : {L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                                    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall"})
            for (const auto& sub : registrySubkeys(root, base)) {
                const std::wstring key = std::wstring(base) + L"\\" + sub;
                if (readRegistryString(root, key, L"DisplayName").find(L"Warcraft") == std::wstring::npos) continue;
                const std::wstring path = readRegistryString(root, key, L"InstallLocation");
                if (!path.empty()) out.emplace_back(path);
            }
}

// Base de l'agent Battle.net (protobuf) : les chemins d'installation y sont des chaînes lisibles. Une
// chaîne peut déborder sur l'octet qui suit (étiquette du champ suivant) : les fins plus courtes sont
// aussi essayées.
void battleNetCandidates(std::vector<fs::path>& out) {
    wchar_t programData[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"ProgramData", programData, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    std::ifstream in(fs::path(programData) / "Battle.net" / "Agent" / "product.db", std::ios::binary);
    if (!in) return;
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto printable = [](unsigned char c) { return c >= 0x20 && c != 0x7F; };
    for (size_t i = 0; i + 3 < bytes.size(); ++i) {
        const unsigned char letter = static_cast<unsigned char>(bytes[i]);
        if (!std::isalpha(letter) || bytes[i + 1] != ':' || (bytes[i + 2] != '/' && bytes[i + 2] != '\\')) continue;
        if (i > 0 && printable(static_cast<unsigned char>(bytes[i - 1])) && std::isalnum(static_cast<unsigned char>(bytes[i - 1])))
            continue;
        size_t end = i + 3;
        while (end < bytes.size() && printable(static_cast<unsigned char>(bytes[end]))) ++end;
        for (size_t trim = 0; trim <= 2 && end - trim > i + 3; ++trim)
            out.push_back(fromUtf8(bytes.substr(i, end - i - trim)));
        i = end;
    }
}

// Dossiers usuels sur chaque disque local.
void commonCandidates(std::vector<fs::path>& out) {
    const DWORD drives = GetLogicalDrives();
    for (int d = 0; d < 26; ++d) {
        if (!(drives & (1u << d))) continue;
        const std::wstring root = std::wstring(1, wchar_t(L'A' + d)) + L":\\";
        if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) continue;
        for (const wchar_t* folder : {L"World of Warcraft", L"Program Files (x86)\\World of Warcraft",
                                      L"Program Files\\World of Warcraft", L"Games\\World of Warcraft",
                                      L"Jeux\\World of Warcraft", L"Blizzard\\World of Warcraft",
                                      L"Battle.net\\World of Warcraft"})
            out.emplace_back(root + folder);
    }
}
#endif

} // namespace

std::vector<GameInstall> readBuildInfo(const std::string& folder) {
    std::vector<GameInstall> out;
    std::ifstream in(fromUtf8(folder) / ".build.info");
    if (!in) return out;
    std::string line;
    int active = -1, product = -1, version = -1;
    bool header = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const auto fields = split(line, '|');
        if (header) {
            // En-tête : « Nom!TYPE:taille » par colonne.
            for (int i = 0; i < int(fields.size()); ++i) {
                const std::string name = fields[i].substr(0, fields[i].find('!'));
                if (name == "Active") active = i;
                else if (name == "Product") product = i;
                else if (name == "Version") version = i;
            }
            header = false;
            continue;
        }
        if (product < 0 || product >= int(fields.size()) || fields[product].empty()) continue;
        if (active >= 0 && active < int(fields.size()) && fields[active] != "1") continue;
        GameInstall install{folder, fields[product], version >= 0 && version < int(fields.size()) ? fields[version] : ""};
        if (std::none_of(out.begin(), out.end(), [&](const GameInstall& g) { return g.product == install.product; }))
            out.push_back(install);
    }
    return out;
}

std::vector<GameInstall> findGameInstalls() {
    std::vector<fs::path> candidates;
#ifdef _WIN32
    registryCandidates(candidates);
    battleNetCandidates(candidates);
    commonCandidates(candidates);
#endif
    std::vector<GameInstall> out;
    std::vector<std::string> seen;
    for (const auto& candidate : candidates) {
        const auto root = findRoot(candidate);
        if (!root) continue;
        std::string key = toUtf8(*root);
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
        seen.push_back(key);
        for (auto& install : readBuildInfo(toUtf8(*root))) out.push_back(std::move(install));
    }
    return out;
}

std::optional<GameInstall> locateGame(const std::string& path, const std::string& product, std::string& error) {
    std::vector<GameInstall> installs;
    if (!path.empty()) {
        const auto root = findRoot(fromUtf8(path));
        if (!root) {
            error = "Aucun fichier .build.info dans '" + path + "' ni dans ses dossiers parents : indiquer le dossier "
                    "d'installation du jeu (celui qui contient .build.info) avec --wow <dossier>.";
            return std::nullopt;
        }
        installs = readBuildInfo(toUtf8(*root));
    } else {
        installs = findGameInstalls();
        if (installs.empty()) {
            error = "Jeu introuvable : aucune installation de World of Warcraft dans le registre, la base de "
                    "Battle.net ni les dossiers usuels. Indiquer son dossier (celui qui contient .build.info) avec "
                    "--wow <dossier>.";
            return std::nullopt;
        }
    }
    std::vector<GameInstall> matching;
    for (const auto& install : installs)
        if (product.empty() || install.product == product) matching.push_back(install);
    if (matching.empty()) {
        error = product.empty() ? "Aucun produit actif dans le .build.info trouvé."
                                : "Produit '" + product + "' introuvable. Installations trouvées :";
        for (const auto& install : installs)
            error += "\n  " + install.path + " : " + install.product + " " + install.version;
        return std::nullopt;
    }
    std::stable_sort(matching.begin(), matching.end(), [](const GameInstall& a, const GameInstall& b) {
        return productRank(a.product) < productRank(b.product);
    });
    return matching.front();
}

} // namespace wow
