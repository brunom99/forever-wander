#include "formats/Db2.hpp"

#include <bit>
#include <cstring>

namespace wow {
namespace {

template <typename T>
T at(std::span<const uint8_t> d, size_t o) {
    T value{};
    if (o + sizeof(T) <= d.size()) std::memcpy(&value, d.data() + o, sizeof(T));
    return value;
}

constexpr uint32_t kStorageNone = 0;
constexpr uint32_t kStorageBitpacked = 1;
constexpr uint32_t kStorageCommon = 2;
constexpr uint32_t kStoragePallet = 3;
constexpr uint32_t kStoragePalletArray = 4;
constexpr uint32_t kStorageBitpackedSigned = 5;

constexpr uint16_t kFlagOffsetMap = 0x1;
constexpr uint16_t kFlagIdList = 0x4;

} // namespace

std::optional<Db2> Db2::parse(std::vector<uint8_t> bytes) {
    Db2 db;
    db.bytes_ = std::move(bytes);
    const std::span<const uint8_t> d(db.bytes_);
    if (d.size() < 0xCC) return std::nullopt;
    const uint32_t magic = at<uint32_t>(d, 0);
    // WDC5 : la chaîne de schéma (128 octets) précède les champs de l'en-tête WDC3/WDC4.
    size_t h;
    if (magic == 0x35434457u) h = 0x88;                               // "WDC5"
    else if (magic == 0x34434457u || magic == 0x33434457u) h = 0x04;  // "WDC4", "WDC3"
    else return std::nullopt;

    const uint32_t recordSize = at<uint32_t>(d, h + 0x08);
    const uint16_t flags = at<uint16_t>(d, h + 0x24);
    const uint16_t idIndex = at<uint16_t>(d, h + 0x26);
    const uint32_t totalFieldCount = at<uint32_t>(d, h + 0x28);
    const uint32_t storageInfoSize = at<uint32_t>(d, h + 0x34);
    const uint32_t palletDataSize = at<uint32_t>(d, h + 0x3C);
    const uint32_t sectionCount = at<uint32_t>(d, h + 0x40);
    if (flags & kFlagOffsetMap) return std::nullopt;  // enregistrements de taille variable : non géré
    db.recordSize_ = recordSize;

    size_t o = h + 0x44;
    struct SectionHeader {
        uint64_t keyHash;
        uint32_t fileOffset, recordCount, stringTableSize, offsetRecordsEnd, idListSize, relationshipSize,
            offsetMapIdCount, copyTableCount;
    };
    std::vector<SectionHeader> headers(sectionCount);
    for (auto& s : headers) {
        s.keyHash = at<uint64_t>(d, o);
        s.fileOffset = at<uint32_t>(d, o + 8);
        s.recordCount = at<uint32_t>(d, o + 12);
        s.stringTableSize = at<uint32_t>(d, o + 16);
        s.offsetRecordsEnd = at<uint32_t>(d, o + 20);
        s.idListSize = at<uint32_t>(d, o + 24);
        s.relationshipSize = at<uint32_t>(d, o + 28);
        s.offsetMapIdCount = at<uint32_t>(d, o + 32);
        s.copyTableCount = at<uint32_t>(d, o + 36);
        o += 40;
    }

    // Structure des champs (taille brute), puis description de leur stockage.
    std::vector<uint32_t> byteSizes(totalFieldCount);
    for (uint32_t i = 0; i < totalFieldCount; ++i) {
        const int16_t size = at<int16_t>(d, o);
        byteSizes[i] = uint32_t(32 - size) / 8;
        o += 4;
    }
    const uint32_t infoCount = storageInfoSize / 24;
    db.fields_.resize(infoCount);
    for (uint32_t i = 0; i < infoCount; ++i) {
        FieldInfo& f = db.fields_[i];
        f.offsetBits = at<uint16_t>(d, o);
        f.sizeBits = at<uint16_t>(d, o + 2);
        f.additionalDataSize = at<uint32_t>(d, o + 4);
        f.storageType = at<uint32_t>(d, o + 8);
        f.value1 = at<uint32_t>(d, o + 12);
        f.value2 = at<uint32_t>(d, o + 16);
        f.value3 = at<uint32_t>(d, o + 20);
        f.byteSize = i < byteSizes.size() ? byteSizes[i] : 4;
        o += 24;
    }

    // Palette, puis données communes (valeurs par défaut surchargées par ID).
    db.palletBase_ = o;
    db.palletOffset_.resize(infoCount, 0);
    size_t palletCursor = 0;
    for (uint32_t i = 0; i < infoCount; ++i) {
        const auto type = db.fields_[i].storageType;
        if (type == kStoragePallet || type == kStoragePalletArray) {
            db.palletOffset_[i] = palletCursor;
            palletCursor += db.fields_[i].additionalDataSize;
        }
    }
    o += palletDataSize;
    db.common_.resize(infoCount);
    size_t commonCursor = o;
    for (uint32_t i = 0; i < infoCount; ++i) {
        if (db.fields_[i].storageType != kStorageCommon) continue;
        for (size_t c = 0; c + 8 <= db.fields_[i].additionalDataSize; c += 8)
            db.common_[i][at<uint32_t>(d, commonCursor + c)] = at<uint32_t>(d, commonCursor + c + 4);
        commonCursor += db.fields_[i].additionalDataSize;
    }

    // Sections : enregistrements, chaînes, liste d'IDs, table de copie, relations.
    // Les offsets de chaînes supposent les enregistrements de toutes les sections mis bout à bout,
    // suivis de toutes les tables de chaînes.
    size_t recordsBefore = 0, stringsBefore = 0;
    for (const auto& sh : headers) db.totalRecordBytes_ += size_t(sh.recordCount) * recordSize;
    for (uint32_t s = 0; s < sectionCount; ++s) {
        const SectionHeader& sh = headers[s];
        Section section;
        section.recordsOffset = sh.fileOffset;
        section.recordCount = sh.recordCount;
        section.recordsBefore = recordsBefore;
        section.stringsOffset = size_t(sh.fileOffset) + size_t(sh.recordCount) * recordSize;
        section.stringsBefore = stringsBefore;
        section.stringsSize = sh.stringTableSize;
        recordsBefore += size_t(sh.recordCount) * recordSize;
        stringsBefore += sh.stringTableSize;
        size_t p = size_t(sh.fileOffset) + size_t(sh.recordCount) * recordSize + sh.stringTableSize;
        if (size_t(sh.fileOffset) + size_t(sh.recordCount) * recordSize > d.size()) return std::nullopt;
        const size_t idList = p;
        p += sh.idListSize;
        const size_t copyTable = p;
        p += size_t(sh.copyTableCount) * 8;
        p += size_t(sh.offsetMapIdCount) * 6;
        if (sh.relationshipSize >= 12) {
            const uint32_t count = at<uint32_t>(d, p);
            for (uint32_t r = 0; r < count; ++r)
                section.relations[at<uint32_t>(d, p + 12 + r * 8 + 4)] = at<uint32_t>(d, p + 12 + r * 8);
        }
        db.sections_.push_back(std::move(section));

        for (uint32_t r = 0; r < sh.recordCount; ++r) {
            Row row{0, s, r};
            if (flags & kFlagIdList) row.id = sh.idListSize >= (r + 1) * 4 ? at<uint32_t>(d, idList + r * 4) : 0;
            else row.id = db.get(row, idIndex);
            // Section chiffrée sans clé : lue comme des zéros. Ailleurs l'ID 0 est une vraie ligne
            // (Map.db2 : les Royaumes de l'Est), gardée dans rows() mais pas dans find().
            if (row.id == 0 && (sh.keyHash != 0 || db.get(row, 0) == 0)) continue;
            db.rowById_[row.id] = db.rows_.size();
            db.rows_.push_back(row);
        }
        for (uint32_t c = 0; c < sh.copyTableCount; ++c) {
            const uint32_t newId = at<uint32_t>(d, copyTable + c * 8);
            const uint32_t oldId = at<uint32_t>(d, copyTable + c * 8 + 4);
            if (auto it = db.rowById_.find(oldId); it != db.rowById_.end()) {
                Row copy = db.rows_[it->second];
                copy.id = newId;
                db.rowById_[newId] = db.rows_.size();
                db.rows_.push_back(copy);
            }
        }
    }
    return db;
}

const Db2::Row* Db2::find(uint32_t id) const {
    if (id == 0) return nullptr;  // 0 : « aucun » dans les clés étrangères
    auto it = rowById_.find(id);
    return it == rowById_.end() ? nullptr : &rows_[it->second];
}

uint32_t Db2::readBits(const uint8_t* record, uint32_t offsetBits, uint32_t sizeBits) const {
    uint64_t window = 0;
    const size_t byte = offsetBits / 8;
    const size_t available = std::min<size_t>(8, recordSize_ > byte ? recordSize_ - byte : 0);
    std::memcpy(&window, record + byte, available);
    window >>= (offsetBits % 8);
    return sizeBits >= 32 ? uint32_t(window) : uint32_t(window & ((uint64_t(1) << sizeBits) - 1));
}

uint32_t Db2::get(const Row& row, uint32_t field, uint32_t arrayIndex) const {
    if (field >= fields_.size() || row.section >= sections_.size()) return 0;
    const FieldInfo& f = fields_[field];
    const uint8_t* record = bytes_.data() + sections_[row.section].recordsOffset + size_t(row.index) * recordSize_;
    switch (f.storageType) {
    case kStorageNone: {
        const uint32_t size = std::min<uint32_t>(f.byteSize, 4);
        const size_t offset = f.offsetBits / 8 + size_t(arrayIndex) * f.byteSize;
        if (offset + size > recordSize_) return 0;
        uint32_t value = 0;
        std::memcpy(&value, record + offset, size);
        return value;
    }
    case kStorageBitpacked:
        return readBits(record, f.offsetBits, f.sizeBits);
    case kStorageBitpackedSigned: {
        const uint32_t v = readBits(record, f.offsetBits, f.sizeBits);
        const uint32_t sign = uint32_t(1) << (f.sizeBits - 1);
        return (v ^ sign) - sign;
    }
    case kStorageCommon: {
        auto it = common_[field].find(row.id);
        return it == common_[field].end() ? f.value1 : it->second;
    }
    case kStoragePallet:
    case kStoragePalletArray: {
        const uint32_t index = readBits(record, f.offsetBits, f.sizeBits);
        const uint32_t arraySize = f.storageType == kStoragePalletArray ? std::max(f.value3, 1u) : 1u;
        const size_t o = palletBase_ + palletOffset_[field] + (size_t(index) * arraySize + arrayIndex) * 4;
        if (o + 4 > bytes_.size()) return 0;
        uint32_t value;
        std::memcpy(&value, bytes_.data() + o, 4);
        return value;
    }
    default:
        return 0;
    }
}

float Db2::getFloat(const Row& row, uint32_t field, uint32_t arrayIndex) const {
    return std::bit_cast<float>(get(row, field, arrayIndex));
}

std::string Db2::getString(const Row& row, uint32_t field) const {
    if (field >= fields_.size() || row.section >= sections_.size()) return {};
    const uint32_t value = get(row, field);
    if (value == 0) return {};
    const Section& own = sections_[row.section];
    // Position du champ dans la suite virtuelle des enregistrements, puis dans celle des chaînes.
    const size_t fieldPos = own.recordsBefore + size_t(row.index) * recordSize_ + fields_[field].offsetBits / 8;
    const size_t target = fieldPos + value;
    if (target < totalRecordBytes_) return {};
    const size_t inStrings = target - totalRecordBytes_;
    for (const Section& s : sections_) {
        if (inStrings < s.stringsBefore || inStrings >= s.stringsBefore + s.stringsSize) continue;
        const size_t begin = s.stringsOffset + (inStrings - s.stringsBefore);
        const size_t end = s.stringsOffset + s.stringsSize;
        if (end > bytes_.size()) return {};
        size_t e = begin;
        while (e < end && bytes_[e] != 0) ++e;
        return std::string(reinterpret_cast<const char*>(bytes_.data() + begin), e - begin);
    }
    return {};
}

uint32_t Db2::relation(const Row& row) const {
    if (row.section >= sections_.size()) return 0;
    const auto& map = sections_[row.section].relations;
    auto it = map.find(row.index);
    return it == map.end() ? 0 : it->second;
}

} // namespace wow
