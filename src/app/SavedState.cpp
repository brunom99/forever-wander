#include "app/SavedState.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_stdinc.h>

namespace wow {

std::filesystem::path SavedState::directory() {
    std::filesystem::path dir;
#ifdef _WIN32
    if (const wchar_t* appData = _wgetenv(L"APPDATA")) dir = std::filesystem::path(appData) / "ForeverWander";
#endif
    if (dir.empty()) {
        if (char* pref = SDL_GetPrefPath(nullptr, "ForeverWander")) {
            dir = std::filesystem::path(reinterpret_cast<const char8_t*>(pref));
            SDL_free(pref);
        } else {
            dir = "ForeverWander";
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

bool SavedState::load(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) return false;
    values_.clear();
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        values_[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return true;
}

bool SavedState::save(const std::filesystem::path& path) const {
    // Écrit à côté puis remplace : un arrêt brutal ne laisse pas un fichier à moitié écrit.
    std::filesystem::path temp = path;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::trunc);
        if (!out) return false;
        out << "# Forever Wander : état de la dernière session (restauré au lancement ; --fresh pour l'ignorer)\n";
        for (const auto& [key, value] : values_) out << key << '=' << value << '\n';
        if (!out) return false;
    }
    std::error_code ec;
    std::filesystem::rename(temp, path, ec);
    if (ec) {  // certaines bibliothèques refusent de remplacer un fichier existant
        std::filesystem::remove(path, ec);
        std::filesystem::rename(temp, path, ec);
    }
    return !ec;
}

void SavedState::set(const std::string& key, float value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.4f", double(value));
    values_[key] = text;
}
void SavedState::set(const std::string& key, int value) { values_[key] = std::to_string(value); }
void SavedState::set(const std::string& key, bool value) { values_[key] = value ? "1" : "0"; }

std::optional<float> SavedState::getFloat(const std::string& key) const {
    auto it = values_.find(key);
    if (it == values_.end()) return std::nullopt;
    char* end = nullptr;
    const float v = std::strtof(it->second.c_str(), &end);
    if (end == it->second.c_str()) return std::nullopt;
    return v;
}
std::optional<int> SavedState::getInt(const std::string& key) const {
    auto it = values_.find(key);
    if (it == values_.end()) return std::nullopt;
    char* end = nullptr;
    const long v = std::strtol(it->second.c_str(), &end, 10);
    if (end == it->second.c_str()) return std::nullopt;
    return int(v);
}
std::optional<bool> SavedState::getBool(const std::string& key) const {
    if (auto v = getInt(key)) return *v != 0;
    return std::nullopt;
}

void SavedState::read(const std::string& key, float& out) const {
    if (auto v = getFloat(key)) out = *v;
}
void SavedState::read(const std::string& key, int& out) const {
    if (auto v = getInt(key)) out = *v;
}
void SavedState::read(const std::string& key, bool& out) const {
    if (auto v = getBool(key)) out = *v;
}

} // namespace wow
