#pragma once
#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace wow {

// État du viewer conservé entre deux sessions : fichier texte « clé=valeur », une par ligne,
// dans %APPDATA%\ForeverWander\save.ini (modifiable à la main).
class SavedState {
public:
    static std::filesystem::path directory();  // %APPDATA%\ForeverWander (créé au besoin)
    static std::filesystem::path defaultPath() { return directory() / "save.ini"; }

    bool load(const std::filesystem::path& path);
    bool save(const std::filesystem::path& path) const;
    bool empty() const { return values_.empty(); }

    void set(const std::string& key, float value);
    void set(const std::string& key, int value);
    void set(const std::string& key, bool value);

    std::optional<float> getFloat(const std::string& key) const;
    std::optional<int> getInt(const std::string& key) const;
    std::optional<bool> getBool(const std::string& key) const;
    // Affecte la valeur si la clé existe (et est lisible).
    void read(const std::string& key, float& out) const;
    void read(const std::string& key, int& out) const;
    void read(const std::string& key, bool& out) const;

private:
    std::map<std::string, std::string> values_;
};

} // namespace wow
