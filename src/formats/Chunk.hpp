#pragma once
#include <cstdint>
#include <cstring>
#include <span>

namespace wow {

// Identifiant de chunk tel qu'écrit dans la doc ("MVER"). Dans les fichiers, il est
// stocké à l'envers ("REVM"), ce qui donne la même valeur lue en uint32 little-endian.
constexpr uint32_t fourcc(const char (&s)[5]) {
    return (uint32_t(uint8_t(s[0])) << 24) | (uint32_t(uint8_t(s[1])) << 16) |
           (uint32_t(uint8_t(s[2])) << 8) | uint32_t(uint8_t(s[3]));
}

struct Chunk {
    uint32_t id;
    std::span<const uint8_t> data;
};

// Parcourt une suite de chunks IFF { uint32 id; uint32 size; uint8 data[size]; }.
class ChunkReader {
public:
    explicit ChunkReader(std::span<const uint8_t> bytes) : bytes_(bytes) {}

    bool next(Chunk& out) {
        if (offset_ + 8 > bytes_.size()) return false;
        uint32_t id, size;
        std::memcpy(&id, bytes_.data() + offset_, 4);
        std::memcpy(&size, bytes_.data() + offset_ + 4, 4);
        offset_ += 8;
        if (offset_ + size > bytes_.size()) size = uint32_t(bytes_.size() - offset_);  // chunk tronqué
        out = {id, bytes_.subspan(offset_, size)};
        offset_ += size;
        return true;
    }

private:
    std::span<const uint8_t> bytes_;
    size_t offset_ = 0;
};

template <typename T>
T readAt(std::span<const uint8_t> data, size_t offset) {
    T value{};
    if (offset + sizeof(T) <= data.size()) std::memcpy(&value, data.data() + offset, sizeof(T));
    return value;
}

} // namespace wow
