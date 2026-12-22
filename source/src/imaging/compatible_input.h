#pragma once
#include <algorithm>
#include <cstdint>
#include <span>
#include <string_view>

namespace ippview::compatible {
using Bytes = std::span<const std::uint8_t>;
inline std::string_view text(Bytes bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

struct Input {
    Bytes rest;
    bool valid{true};

    Bytes take(std::uint64_t count) {
        if (count > rest.size()) {
            valid = false;
            return {};
        }
        const auto bytes = rest.first(static_cast<size_t>(count));
        rest = rest.subspan(bytes.size());
        return bytes;
    }

    unsigned byte() {
        const auto b = take(1);
        return b.empty() ? 0 : b.front();
    }

    std::uint64_t be(unsigned count) {
        std::uint64_t value = 0;
        for (const auto b : take(count)) value = (value << 8) | b;
        return value;
    }

    bool tag(std::string_view value) {
        const auto bytes = take(value.size());
        return std::ranges::equal(bytes, value);
    }
};

inline unsigned scaleByte(unsigned value, unsigned maxValue) {
    return (value * 255 + maxValue / 2) / maxValue;
}

} // namespace ippview::compatible
