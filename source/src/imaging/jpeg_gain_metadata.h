#pragma once

#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace ippview::jpeg_gain {

using Bytes = std::span<const std::uint8_t>;

struct Channel {
    float low{}, high{}, gamma{1}, offsetSdr{1.f / 64}, offsetHdr{1.f / 64};
};

struct Metadata {
    std::array<Channel, 3> channels{};
    float capacityMin{}, capacityMax{};

    bool valid() const {
        if (!(capacityMin >= 0 && capacityMin < capacityMax && capacityMax <= 16)) return false;
        for (auto c : channels) {
            if (!(c.low >= -16 && c.low <= c.high && c.high <= 16 && c.gamma > 0 && c.gamma <= 16 &&
                  c.offsetSdr >= 0 && c.offsetSdr <= 1 && c.offsetHdr >= 0 && c.offsetHdr <= 1)) return false;
        }
        return true;
    }
};

inline unsigned be16(Bytes b) { return 256u * b[0] + b[1]; }

inline std::uint32_t be32(Bytes b) {
    return (be16(b) << 16) | be16(b.subspan(2));
}

// ISO 21496-1, forward SDR base, gain applied in the base colour space.
// Bounds are checked for the complete set of fractions before reading any.
inline bool parseIso(Bytes b, Metadata& result) {
    if (b.size() < 5 || be16(b) || (b[4] & 0x77) != 0x40) return false;
    const unsigned count = (b[4] & 0x80) ? 3 : 1;
    const bool common = (b[4] & 8) != 0;
    if (b.size() != 5 + (common ? 4 : 0) + (2 + 5 * count) * (common ? 4 : 8)) return false;
    b = b.subspan(5);
    const auto word = [&] {
        const auto n = be32(b);
        b = b.subspan(4);
        return n;
    };
    const auto denominator = common ? word() : 0u;
    auto fraction = [&](float& value, bool signedValue) {
        const auto n = word();
        const auto d = common ? denominator : word();
        if (!d) return false;
        value = (signedValue ? static_cast<float>(std::bit_cast<std::int32_t>(n)) : static_cast<float>(n)) /
                static_cast<float>(d);
        return true;
    };
    if (!fraction(result.capacityMin, false) || !fraction(result.capacityMax, false)) return false;
    for (unsigned i = 0; i < count; ++i) {
        auto& c = result.channels[i];
        if (!fraction(c.low, true) || !fraction(c.high, true) || !fraction(c.gamma, false) ||
            !fraction(c.offsetSdr, true) || !fraction(c.offsetHdr, true)) return false;
    }
    if (count == 1) result.channels.fill(result.channels.front());
    return result.valid();
}

using Text = std::string_view;
inline constexpr Text whitespace = " \t\r\n";

inline Text trim(Text s) {
    const auto start = s.find_first_not_of(whitespace);
    return start == Text::npos ? Text{} : s.substr(start, s.find_last_not_of(whitespace) - start + 1);
}

// Accept quoted XMP attributes and simple RDF elements. A present, malformed
// value is empty and must fail validation rather than acquiring a default.
inline std::optional<Text> property(Text xml, Text key) {
    const auto i = xml.find(key);
    if (i == Text::npos) return {};
    if (!i || xml[i - 1] == '/') return Text{};
    auto tail = trim(xml.substr(i + key.size()));
    if (xml[i - 1] == '<' && tail.starts_with('>')) {
        tail.remove_prefix(1);
        const auto end = tail.find("</");
        if (end == Text::npos || !tail.substr(end + 2).starts_with(key) ||
            !trim(tail.substr(end + 2 + key.size())).starts_with('>')) return Text{};
        return trim(tail.substr(0, end));
    }
    if (whitespace.find(xml[i - 1]) == Text::npos || !tail.starts_with('=')) return Text{};
    tail = trim(tail.substr(1));
    if (!tail.starts_with('"') && !tail.starts_with('\'')) return Text{};
    const auto end = tail.find(tail.front(), 1);
    if (end == Text::npos || tail.find(key, end) != Text::npos) return Text{};
    return trim(tail.substr(1, end - 1));
}

template<class T>
bool number(Text s, T& value) {
    if (s.empty()) return false;
    const auto result = std::from_chars(s.data(), s.data() + s.size(), value);
    return result.ec == std::errc{} && result.ptr == s.data() + s.size();
}

inline bool hdrNamespace(Text xml) {
    return property(xml, "xmlns:hdrgm") == "http://ns.adobe.com/hdr-gain-map/1.0/" &&
           property(xml, "hdrgm:Version") == "1.0";
}

inline bool parseXmp(Text xml, Metadata& result) {
    if (!hdrNamespace(xml) || property(xml, "hdrgm:BaseRenditionIsHDR").value_or("False") != "False") return false;
    auto read = [&](Text key, float Channel::*member, bool required = false) {
        const auto value = property(xml, key);
        if (!value) return !required;
        Text s = *value;
        unsigned n{};
        if (s.starts_with("<rdf:Seq>") && s.ends_with("</rdf:Seq>")) {
            s = trim(s.substr(9, s.size() - 19));
            while (s.starts_with("<rdf:li>") && n < 3) {
                const auto end = s.find("</rdf:li>");
                if (end == Text::npos || !number(trim(s.substr(8, end - 8)), result.channels[n].*member))
                    return false;
                ++n;
                s = trim(s.substr(end + 9));
            }
            if (!s.empty() || (n != 1 && n != 3)) return false;
        } else {
            if (!number(s, result.channels[0].*member)) return false;
            n = 1;
        }
        if (n == 1) result.channels[1].*member = result.channels[2].*member = result.channels[0].*member;
        return true;
    };
    return number(property(xml, "hdrgm:HDRCapacityMin").value_or("0"), result.capacityMin) &&
           number(property(xml, "hdrgm:HDRCapacityMax").value_or(""), result.capacityMax) &&
           read("hdrgm:GainMapMin", &Channel::low) && read("hdrgm:GainMapMax", &Channel::high, true) &&
           read("hdrgm:Gamma", &Channel::gamma) && read("hdrgm:OffsetSDR", &Channel::offsetSdr) &&
           read("hdrgm:OffsetHDR", &Channel::offsetHdr) && result.valid();
}

struct Location {
    std::uint64_t offset{}, length{};
};

// MP offsets refer to the TIFF header inside APP2. Some camera editors
// changed the primary JPEG's length without updating its MP size field.
inline bool readMpf(Bytes tiff, std::uint64_t origin, Location& gain) {
    if (tiff.size() < 8 || tiff[0] != tiff[1] || (tiff[0] != 'I' && tiff[0] != 'M')) return false;
    const bool le = tiff[0] == 'I';
    const auto u16 = [&](size_t i) { return le ? 256u * tiff[i + 1] + tiff[i] : be16(tiff.subspan(i)); };
    const auto u32 = [&](size_t i) { return le ? (u16(i + 2) << 16) | u16(i) : be32(tiff.subspan(i)); };
    const size_t dir = u32(4);
    if (u16(2) != 42 || dir < 8 || dir + 2 > tiff.size()) return false;
    const auto count = u16(dir);
    if (dir + 2 + 12 * count + 4 > tiff.size()) return false;
    size_t entries{}, bytes{}, images{};
    for (size_t i = dir + 2; i < dir + 2 + 12 * count; i += 12) {
        if (u16(i) == 0xb001 && u16(i + 2) == 4 && u32(i + 4) == 1) images = u32(i + 8);
        if (u16(i) == 0xb002 && u16(i + 2) == 7) {
            entries = u32(i + 8);
            bytes = u32(i + 4);
        }
    }
    if (images < 2 || bytes != 16 * images || entries < dir + 2 + 12 * count + 4 ||
        entries + bytes > tiff.size() || u32(entries + 8) || !u32(entries + 24)) return false;
    gain = {origin + u32(entries + 24), u32(entries + 20)};
    return gain.length > 4;
}

inline bool directory(Text xml, std::uint64_t& gainBytes, std::uint64_t& videoBytes) {
    if (!hdrNamespace(xml)) return false;
    while (true) {
        const size_t i = xml.find("<Container:Item");
        if (i == Text::npos) break;
        xml.remove_prefix(i);
        const auto end = xml.find('>');
        if (end == Text::npos) return false;
        const auto item = xml.substr(0, end);
        const auto semantic = property(item, "Item:Semantic");
        if (semantic == "GainMap" && (gainBytes || property(item, "Item:Mime") != "image/jpeg" ||
            !number(property(item, "Item:Length").value_or(""), gainBytes) || !gainBytes)) return false;
        if (semantic == "MotionPhoto" && property(item, "Item:Mime") == "video/mp4" &&
            !number(property(item, "Item:Length").value_or(""), videoBytes)) return false;
        xml.remove_prefix(end + 1);
    }
    return true;
}

} // namespace ippview::jpeg_gain
