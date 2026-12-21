#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace ippview::bmff {

struct Box {
    std::uint64_t payload{}, end{};
    std::uint32_t type{};
};

inline std::uint64_t bigEndian(std::span<const std::uint8_t> bytes) {
    std::uint64_t value{};
    for (auto byte : bytes) value = (value << 8) | byte;
    return value;
}

constexpr std::uint32_t type(const char (&name)[5]) {
    return (static_cast<std::uint32_t>(name[0]) << 24) | (static_cast<std::uint32_t>(name[1]) << 16) |
           (static_cast<std::uint32_t>(name[2]) << 8) | static_cast<std::uint32_t>(name[3]);
}

template<class Read>
Box nextBox(Read&& read, std::uint64_t begin, std::uint64_t end) {
    std::array<std::uint8_t, 16> header{};
    const std::span bytes(header);
    if (begin > end || end - begin < 8 || !read(begin, bytes.first(8))) return {};
    unsigned headerSize = 8;
    auto size = bigEndian(bytes.first(4));
    if (!size) size = end - begin;
    else if (size == 1) {
        if (end - begin < 16 || !read(begin + 8, bytes.last(8))) return {};
        size = bigEndian(bytes.last(8));
        headerSize = 16;
    }
    if (size < headerSize || size > end - begin) return {};
    return {begin + headerSize, begin + size, static_cast<std::uint32_t>(bigEndian(bytes.subspan(4, 4)))};
}

} // namespace ippview::bmff
