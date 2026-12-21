#include "raw_preview.h"
#include "bmff_box.h"
#include "image.h"

#include <array>
#include <cstring>

namespace ippview::raw {
namespace {
using bmff::Box;
using bmff::bigEndian;
using bmff::type;
using Uuid = std::array<std::uint8_t, 16>;

constexpr Uuid canonMetadata{0x85,0xc0,0xb6,0x87,0x82,0x0f,0x11,0xe0,0x81,0x11,0xf4,0xce,0x46,0x2b,0x6a,0x48};
constexpr Uuid canonPreview{0xea,0xf4,0x2b,0x5e,0x1c,0x98,0x4b,0x88,0xb9,0xfb,0xb7,0xdc,0x40,0x6e,0x4d,0x16};

void locateRaf(Input& input) {
    std::array<std::uint8_t, 108> header{};
    if (!input.read(0, header) || std::memcmp(header.data(), "FUJIFILMCCD-RAW ", 16)) return;
    // The first of three big-endian offset/length pairs points to a JPEG with its own EXIF.
    const std::span fields(header);
    const auto offset = bigEndian(fields.subspan(84, 4));
    const auto length = bigEndian(fields.subspan(88, 4));
    if (!length || offset < header.size() || offset > input.size() || length > input.size() - offset) return;
    for (unsigned i : {92u, 100u}) {
        const auto start = bigEndian(fields.subspan(i, 4));
        const auto size = bigEndian(fields.subspan(i + 4, 4));
        if (size && start < offset + length && offset < start + size) return;
    }
    input.add({offset, length});
}

struct Cr3 {
    Input& input;
    unsigned boxes{};

    bool read(Box box, std::span<std::uint8_t> bytes) const {
        return bytes.size() <= box.end - box.payload && input.read(box.payload, bytes);
    }

    // Advance only within the parent box. All levels share the same traversal budget.
    Box take(Box& parent) {
        if (parent.payload == parent.end || ++boxes > 144) return {};
        const auto child = bmff::nextBox([&](std::uint64_t offset, std::span<std::uint8_t> bytes) {
            return input.read(offset, bytes);
        }, parent.payload, parent.end);
        if (child.end) parent.payload = child.end;
        return child;
    }

    Box find(Box parent, std::uint32_t target) {
        while (parent.payload < parent.end) {
            const auto box = take(parent);
            if (!box.end || box.type == target) return box;
        }
        return {};
    }

    bool jpegDescription(Box description) {
        std::array<std::uint8_t, 8> header{};
        if (!read(description, header) || bigEndian(header) != 1) return false;
        description.payload += header.size();
        auto entry = take(description);
        if (!entry.end || entry.end != description.end) return false;
        // Canon extends the 78-byte VisualSampleEntry with four bytes, then codec boxes.
        // Sensor tracks share the CRAW label and carry CMP1.
        if (entry.type == type("jpeg")) return entry.end - entry.payload >= 78;
        if (entry.type != type("CRAW") || entry.end - entry.payload < 82) return false;
        entry.payload += 82;
        return find(entry, type("JPEG")).end != 0;
    }

    Preview trackPreview(Box track, Box media) {
        auto table = find(find(find(track, type("mdia")), type("minf")), type("stbl"));
        Box sizes, offsets, mapping, description;
        while (table.payload < table.end) {
            const auto box = take(table);
            if (!box.end) return {};
            Box* field = box.type == type("stsd") ? &description :
                         box.type == type("stsc") ? &mapping :
                         box.type == type("stsz") ? &sizes :
                         box.type == type("co64") || box.type == type("stco") ? &offsets : nullptr;
            if (!field) continue;
            if (field->end) return {};
            *field = box;
        }
        if (!jpegDescription(description)) return {};

        // A still preview has one sample in one local chunk, using description 1.
        std::array<std::uint8_t, 20> buffer{};
        const std::span fields(buffer);
        if (!read(mapping, fields) || bigEndian(fields.first(8)) != 1 ||
            bigEndian(fields.subspan(8, 4)) != 1 || bigEndian(fields.subspan(12, 4)) != 1 ||
            bigEndian(fields.last(4)) != 1) return {};
        const unsigned width = offsets.type == type("co64") ? 8 : 4;
        if (!read(offsets, fields.first(8 + width)) || bigEndian(fields.first(8)) != 1) return {};
        const auto offset = bigEndian(fields.subspan(8, width));
        if (!read(sizes, fields.first(12)) || bigEndian(fields.first(4)) ||
            bigEndian(fields.subspan(8, 4)) != 1) return {};
        auto length = bigEndian(fields.subspan(4, 4));
        if (!length) {
            sizes.payload += 12;
            if (!read(sizes, fields.first(4))) return {};
            length = bigEndian(fields.first(4));
        }
        if (offset < media.payload || offset > media.end || length > media.end - offset) return {};
        return {offset, length};
    }

    Preview boxedPreview(Box box) const {
        std::array<std::uint8_t, 16> header{};
        if (!read(box, header)) return {};
        const std::span fields(header);
        const bool thumbnail = box.type == type("THMB");
        const auto dimensions = fields.subspan(thumbnail ? 4 : 6, 4);
        if (!bigEndian(dimensions.first(2)) || !bigEndian(dimensions.last(2))) return {};
        const auto length = bigEndian(fields.subspan(thumbnail ? 8 : 12, 4));
        const auto offset = box.payload + header.size();
        if (length > box.end - offset) return {};
        return {offset, length};
    }

    unsigned orientation(Box exif) const {
        const auto size = exif.end - exif.payload;
        if (size < 8 || size > 65536) return 0;
        std::vector<std::uint8_t> bytes(size);
        return read(exif, bytes) ? readExifOrientation(bytes) : 0;
    }

    void locate() {
        Box file{0, input.size()};
        const auto brand = take(file);
        std::array<std::uint8_t, 8> header{};
        if (brand.type != type("ftyp") || !read(brand, header) ||
            bigEndian(std::span(header).first(4)) != type("crx ")) return;
        Box movie, media, preview;
        Uuid uuid{};
        while (file.payload < file.end) {
            auto box = take(file);
            if (!box.end) return;
            if (box.type == type("moov")) movie = box;
            if (box.type == type("mdat")) media = box;
            if (box.type != type("uuid") || !read(box, uuid) || uuid != canonPreview) continue;
            box.payload += uuid.size();
            if (!read(box, header) || bigEndian(header) != 1) continue;
            box.payload += header.size();
            preview = find(box, type("PRVW"));
        }

        Box metadata;
        Preview full;
        while (movie.payload < movie.end) {
            auto box = take(movie);
            if (!box.end) return;
            if (box.type == type("uuid") && read(box, uuid) && uuid == canonMetadata) {
                box.payload += uuid.size();
                metadata = box;
            }
            if (!full.length && media.end && box.type == type("trak")) full = trackPreview(box, media);
        }
        Box exif, thumbnail;
        while (metadata.payload < metadata.end) {
            const auto box = take(metadata);
            if (!box.end) break;
            if (box.type == type("CMT1")) exif = box;
            if (box.type == type("THMB")) thumbnail = box;
        }
        const auto orient = orientation(exif);
        for (auto item : {full, boxedPreview(preview), boxedPreview(thumbnail)}) {
            if (!item.length) continue;
            item.orientation = orient;
            input.add(item);
        }
    }
};
} // namespace

void locateCamera(Input& input, std::wstring_view extension) {
    if (extension == L".raf") locateRaf(input);
    if (extension == L".cr3") Cr3{input}.locate();
}
} // namespace ippview::raw
