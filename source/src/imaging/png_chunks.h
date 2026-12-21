#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

namespace ippview::png_chunks {

using Bytes = std::span<const std::uint8_t>;
inline constexpr std::array<std::uint8_t, 8> signature{137, 80, 78, 71, 13, 10, 26, 10};

constexpr std::uint32_t tag(const char (&name)[5]) {
    return (static_cast<std::uint32_t>(name[0]) << 24) | (static_cast<std::uint32_t>(name[1]) << 16) |
           (static_cast<std::uint32_t>(name[2]) << 8) | static_cast<std::uint32_t>(name[3]);
}

inline std::uint32_t bigEndian(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}

inline unsigned shortEndian(const std::uint8_t* p) { return (static_cast<unsigned>(p[0]) << 8) | p[1]; }

inline void writeWord(std::uint8_t* p, std::uint32_t word) {
    for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(word >> ((3 - i) * 8));
}

inline std::uint32_t crc32(Bytes bytes) {
    static constexpr auto table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t i = 0; i < values.size(); ++i) {
            auto crc = i;
            for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
            values[i] = crc;
        }
        return values;
    }();
    std::uint32_t crc = 0xffffffffu;
    for (auto byte : bytes) crc = (crc >> 8) ^ table[(crc ^ byte) & 255];
    return ~crc;
}

struct PngChunk {
    std::uint32_t type{};
    Bytes whole, data;

    bool crcValid() const {
        return crc32(whole.subspan(4, data.size() + 4)) == bigEndian(data.data() + data.size());
    }
};

inline std::optional<PngChunk> nextChunk(Bytes bytes, size_t& offset) {
    if (bytes.size() - offset < 12) return {};
    const auto* header = bytes.data() + offset;
    const size_t length = bigEndian(header);
    if (length > bytes.size() - offset - 12) return {};
    const auto chunk = bytes.subspan(offset, length + 12);
    offset += chunk.size();
    return PngChunk{bigEndian(header + 4), chunk, chunk.subspan(8, length)};
}

inline void appendChunk(std::vector<std::uint8_t>& bytes, std::uint32_t type, Bytes data) {
    const auto start = bytes.size();
    bytes.resize(start + data.size() + 12);
    auto* dst = bytes.data() + start;
    writeWord(dst, static_cast<std::uint32_t>(data.size()));
    writeWord(dst + 4, type);
    if (!data.empty()) std::memcpy(dst + 8, data.data(), data.size());
    writeWord(dst + 8 + data.size(), crc32(Bytes(dst + 4, data.size() + 4)));
}

} // namespace ippview::png_chunks

