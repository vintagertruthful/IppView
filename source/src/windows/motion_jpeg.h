#pragma once

#include "bmff_box.h"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

namespace ippview {
struct MotionRange {
    std::uint64_t offset{}, bytes{};
};

namespace motion {
constexpr std::uint64_t limit = 64ull * 1024 * 1024;
using Range = std::optional<MotionRange>;
using Bytes = std::span<const std::uint8_t>;

inline std::string_view text(Bytes bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

inline std::uint64_t number(std::string_view value) {
    if (value.empty()) return 0;
    std::uint64_t result{};
    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), result);
    return ec == std::errc{} && end == value.data() + value.size() ? result : 0;
}

struct Source {
    std::ifstream& file;
    std::uint64_t size;
    const std::atomic<std::uint64_t>& latest;
    std::uint64_t generation;

    bool operator()(std::uint64_t at, std::span<std::uint8_t> out) const {
        return at <= size && out.size() <= size - at && latest.load(std::memory_order_relaxed) == generation &&
            file.seekg(static_cast<std::streamoff>(at)).read(reinterpret_cast<char*>(out.data()), out.size());
    }

    // Only walk top-level headers. Never scan the JPEG entropy stream or MP4 payload for signatures.
    Range clip(std::uint64_t start, std::uint64_t length, bool padded = false, bool legacy = false) const {
        using bmff::type;
        if (start > size || length > size - start || length > limit || length < 16) return {};
        const auto end = start + length;
        auto box = bmff::nextBox(*this, start, end);
        if (box.type != type("ftyp") || box.end - box.payload < 8) return {};
        // Legacy MicroVideo probes accepted a standalone 24-byte file type box.
        if (legacy && length == 24 && box.end == end) {
            std::array<std::uint8_t, 4> header;
            if ((*this)(start, header) && bmff::bigEndian(header) == length) return MotionRange{start, length};
            return {};
        }
        bool movie = false, media = false;
        auto at = box.end;
        for (unsigned i = 0; at < end; ++i) {
            if (i >= 4096) return {};
            box = bmff::nextBox(*this, at, end);
            if (box.type == type("sefd") && box.end == end) break;
            if (!box.end || !box.type) {
                // Only discard verified zero padding. A truncated box is not a valid trailer.
                std::array<std::uint8_t, 4096> zeros;
                if (!padded || end - at > zeros.size()) return {};
                auto bytes = std::span(zeros).first(end - at);
                if (!(*this)(at, bytes) || std::any_of(bytes.begin(), bytes.end(), [](auto b) { return b != 0; }))
                    return {};
                break;
            }
            if (box.type == type("ftyp") || box.type == type("sefd")) return {};
            movie |= box.type == type("moov") && box.payload < box.end;
            media |= box.type == type("mdat") && box.payload < box.end;
            at = box.end;
        }
        if (!movie || !media) return {};
        return MotionRange{start, at - start};
    }
};

inline std::uint32_t little32(Bytes bytes) {
    return bytes[0] | (std::uint32_t(bytes[1]) << 8) | (std::uint32_t(bytes[2]) << 16) |
           (std::uint32_t(bytes[3]) << 24);
}

// SEF entry offsets count back from SEFH. Only the indexed MotionPhoto_Data block is a video.
inline Range sef(const Source& read, std::uint64_t first, std::uint32_t length) {
    if (length < 24 || length > 65535 || read.size < length + 8) return {};
    const auto directory = read.size - 8 - length;
    std::array<std::uint8_t, 12> record;
    if (directory < first || !read(directory, record) || !text(record).starts_with("SEFH")) return {};
    const auto count = little32(Bytes(record).subspan(8));
    if (count > (length - 12) / 12 || count > 256) return {};
    for (unsigned i = 0; i < count; ++i) {
        if (!read(directory + 12 + 12 * i, record)) return {};
        if (little32(record) != 0x0a300000) continue;
        const auto back = little32(Bytes(record).subspan(4)), size = little32(Bytes(record).subspan(8));
        if (back > directory - first || size > back || size < 36) return {};
        const auto block = directory - back;
        std::array<std::uint8_t, 36> data;
        if (!read(block, data) || little32(data) != 0x0a300000 || little32(Bytes(data).subspan(4)) != 16 ||
            text(data).substr(8, 16) != "MotionPhoto_Data") return {};
        if (size != 36) return read.clip(block + 24, size - 24);
        if (text(data).substr(24, 4) != "mpv2") return {};
        const auto start = bmff::bigEndian(Bytes(data).subspan(28, 4));
        const auto bytes = bmff::bigEndian(Bytes(data).subspan(32));
        if (start >= first && start <= block && bytes <= block - start) return read.clip(start, bytes);
    }
    return {};
}

inline Range tail(const Source& read, std::uint64_t first) {
    std::array<std::uint8_t, 64> data;
    if (read.size < data.size() || !read(read.size - data.size(), data)) return {};
    const auto tag = text(data).substr(44);
    if (tag.ends_with("SEFT")) return sef(read, first, little32(Bytes(data).last(8)));
    // OpenHarmony LIVE_ counts video, optional extra data and version, excluding two 20-byte fields.
    if (!tag.starts_with("LIVE_")) return {};
    const auto length = number(tag.substr(5, tag.find_last_not_of(std::string_view(" \0", 2)) - 4));
    if (!length || length > read.size - 40 || read.size - 40 - length < first) return {};
    const auto version = text(data).substr(4, 20);
    std::uint64_t extra = 0;
    if (version.starts_with("v") && version.find("_f") != version.npos) {
        extra = 20;
        // A cinemagraph has a binary metadata block ending with its own big-endian length.
        if (version.find("_c") != version.npos) extra += bmff::bigEndian(Bytes(data).first(4));
    }
    if (length <= extra) return {};
    return read.clip(read.size - 40 - length, length - extra);
}

struct Xmp {
    bool disabled{};
    std::uint64_t directory{}, padding{}, micro{}, media{}, videoLength{};

    void parse(std::string_view xml) {
        constexpr auto ws = " \r\n\t";
        while (true) {
            const auto begin = xml.find('<');
            if (begin == xml.npos) return;
            xml.remove_prefix(begin + 1);
            if (xml.starts_with("!--")) {
                const auto close = xml.find("-->");
                if (close == xml.npos) return;
                xml.remove_prefix(close + 3);
                continue;
            }
            const auto end = xml.find('>');
            if (end == xml.npos) return;
            auto tag = xml.substr(0, end);
            xml.remove_prefix(end + 1);
            bool movie = false, video = false;
            std::uint64_t length{}, pad{};
            while (!tag.empty()) {
                const auto eq = tag.find('=');
                if (eq == tag.npos) break;
                auto key = tag.substr(0, eq);
                key = key.substr(0, key.find_last_not_of(ws) + 1);
                key.remove_prefix(key.find_last_of(ws) + 1);
                const auto quote = tag.find_first_not_of(ws, eq + 1);
                if (quote == tag.npos || (tag[quote] != '"' && tag[quote] != '\'')) break;
                const auto close = tag.find(tag[quote], quote + 1);
                if (close == tag.npos) break;
                const auto value = tag.substr(quote + 1, close - quote - 1);
                tag.remove_prefix(close + 1);
                const auto colon = key.find(':');
                if (colon == key.npos) continue;
                const auto prefix = key.substr(0, colon), name = key.substr(colon + 1);
                if (key == "OpCamera:VideoLength") videoLength = number(value);
                if (prefix == "GCamera" || prefix == "Camera") {
                    if (name == "MotionPhoto" || name == "MicroVideo") disabled |= value == "0";
                    if (name == "MicroVideoOffset") micro = number(value);
                    if (name == "MediaDataOffset") media = number(value);
                }
                if (prefix != "Item" && prefix != "GContainerItem") continue;
                if (name == "Semantic") movie = value == "MotionPhoto";
                if (name == "Mime") video = value == "video/mp4" || value == "video/quicktime";
                if (name == "Length") length = number(value);
                if (name == "Padding") pad = number(value);
            }
            if (movie && video) {
                directory = length;
                padding = pad;
            }
        }
    }

    Range locate(const Source& read, std::uint64_t first) const {
        if (disabled) return {};
        if (const auto range = tail(read, first)) return range;
        // Directory length includes vendor data. OpCamera:VideoLength bounds the primary stream.
        const auto distance = directory ? directory : (micro ? micro : media);
        if (!distance || distance > read.size - first || distance > limit || videoLength > distance) return {};
        const auto length = videoLength ? videoLength : distance;
        const auto start = read.size - distance;
        if (const auto range = read.clip(start, length, !videoLength, !directory && micro == 24)) return range;
        if (padding && padding <= start - first) return read.clip(start - padding, length);
        return {};
    }
};

} // namespace motion

inline std::optional<MotionRange> jpegMotion(const motion::Source& read) {
    constexpr char xap[] = "http://ns.adobe.com/xap/1.0/";
    std::array<std::uint8_t, 4096> buffer;
    motion::Bytes window;
    std::uint64_t at = 0;
    motion::Xmp xmp;
    unsigned packets = 0;
    for (unsigned i = 0; i < 128; ++i) {
        if (window.size() < 4 + sizeof(xap)) {
            auto chunk = std::span(buffer).first(std::min<std::uint64_t>(read.size - at, buffer.size()));
            if (!read(at, chunk)) return {};
            window = chunk;
        }
        if (window.size() < 2 || window[0] != 0xff) return {};
        const auto marker = window[1];
        std::uint64_t step = 2;
        if (!i) {
            if (marker != 0xd8) return {};
        } else if (marker == 0xff) step = 1;
        else if (marker != 0xd9) {
            if (window.size() < 4) return {};
            step += bmff::bigEndian(window.subspan(2, 2));
            if (step < 4 || step > read.size - at) return {};
            if (marker == 0xe1 && step >= 4 + sizeof(xap) &&
                motion::text(window.subspan(4)).starts_with(std::string_view(xap, sizeof(xap)))) {
                if (++packets > 4) return {};
                const auto skip = 4 + sizeof(xap);
                if (step <= window.size()) xmp.parse(motion::text(window.subspan(skip, step - skip)));
                else {
                    std::string xml(step - skip, '\0');
                    if (!read(at + skip, {reinterpret_cast<std::uint8_t*>(xml.data()), xml.size()})) return {};
                    xmp.parse(xml);
                }
            }
        }
        at += step;
        if (marker == 0xd9 || marker == 0xda) return xmp.locate(read, at);
        window = window.subspan(std::min<std::uint64_t>(step, window.size()));
    }
    return {};
}
} // namespace ippview
