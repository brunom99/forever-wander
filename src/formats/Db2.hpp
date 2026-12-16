#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace wow {

// Table de base de données du client (.db2, format WDC5, aussi WDC3/WDC4 pour l'essentiel).
// Les champs sont désignés par leur rang dans la définition (WoWDBDefs), sans l'ID non inline ;
// les valeurs sont lues brutes (32 bits) : à l'appelant de les interpréter (entier, flottant, couleur).
class Db2 {
public:
    struct Row {
        uint32_t id;
        uint32_t section;
        uint32_t index;  // dans la section
    };

    static std::optional<Db2> parse(std::vector<uint8_t> bytes);

    const std::vector<Row>& rows() const { return rows_; }
    const Row* find(uint32_t id) const;
    uint32_t fieldCount() const { return uint32_t(fields_.size()); }

    uint32_t get(const Row& row, uint32_t field, uint32_t arrayIndex = 0) const;
    float getFloat(const Row& row, uint32_t field, uint32_t arrayIndex = 0) const;
    // Chaîne d'un champ texte (offset relatif au champ, table de chaînes de la section) ; vide si absente.
    std::string getString(const Row& row, uint32_t field) const;
    // Clé étrangère portée par la table de relations ($relation$ dans la définition) ; 0 si aucune.
    uint32_t relation(const Row& row) const;

    // Diagnostic : description du stockage d'un champ.
    struct FieldInfo {
        uint16_t offsetBits, sizeBits;
        uint32_t additionalDataSize, storageType, value1, value2, value3;
        uint32_t byteSize;  // taille d'un élément (stockage brut)
    };
    const FieldInfo& fieldInfo(uint32_t field) const { return fields_[field]; }

private:
    struct Section {
        size_t recordsOffset = 0;
        uint32_t recordCount = 0;
        size_t recordsBefore = 0;   // octets d'enregistrements des sections précédentes
        size_t stringsOffset = 0;   // table de chaînes dans le fichier
        size_t stringsBefore = 0;   // octets de chaînes des sections précédentes
        uint32_t stringsSize = 0;
        std::unordered_map<uint32_t, uint32_t> relations;  // index d'enregistrement -> clé étrangère
    };

    uint32_t readBits(const uint8_t* record, uint32_t offsetBits, uint32_t sizeBits) const;

    std::vector<uint8_t> bytes_;
    uint32_t recordSize_ = 0;
    std::vector<FieldInfo> fields_;
    std::vector<size_t> palletOffset_;  // par champ, dans le bloc palette
    std::vector<std::unordered_map<uint32_t, uint32_t>> common_;  // par champ : id -> valeur
    size_t palletBase_ = 0;
    std::vector<Section> sections_;
    size_t totalRecordBytes_ = 0;
    std::vector<Row> rows_;
    std::unordered_map<uint32_t, size_t> rowById_;
};

} // namespace wow
