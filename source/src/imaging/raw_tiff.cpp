#include "raw_preview.h"

#include <array>

namespace ippview::raw {
namespace {

struct Field {
    unsigned type{}, count{}, value{};

    unsigned scalar() const { return count == 1 && (type == 3 || type == 4) ? value : 0; }
    bool pointer() const { return type == 4 || type == 13; }
};

struct Tiff {
    Input& input;
    bool little;

    unsigned word(const std::uint8_t* p) const {
        return little ? p[0] | (p[1] << 8) : (p[0] << 8) | p[1];
    }

    unsigned dword(const std::uint8_t* p) const {
        return little ? word(p) | (word(p + 2) << 16) : (word(p) << 16) | word(p + 2);
    }

    // The next-IFD link follows the entry array. Maker directories can have a
    // smaller enclosing range than the TIFF itself.
    unsigned directory(std::uint64_t offset, std::uint64_t end, auto visit) const {
        std::array<std::uint8_t, 2> header{};
        if (offset < 8 || offset > end || end - offset < 6 || !input.read(offset, header)) return 0;
        const unsigned count = word(header.data());
        constexpr unsigned maxEntries = 512;
        if (!count || count > maxEntries || count * 12 + 6 > end - offset) return 0;
        std::array<std::uint8_t, maxEntries * 12 + 4> table;
        if (!input.read(offset + 2, std::span(table).first(count * 12 + 4))) return 0;
        for (unsigned i = 0; i < count; ++i) {
            const auto* p = table.data() + i * 12;
            Field field{word(p + 2), dword(p + 4), dword(p + 8)};
            if (field.type == 3 && field.count == 1) field.value = word(p + 8);
            visit(word(p), field);
        }
        return dword(table.data() + count * 12);
    }

    bool triple(Field field, unsigned expected) const {
        std::array<std::uint8_t, 6> bytes{};
        if (field.type != 3 || field.count != 3 || field.value < 8 || !input.read(field.value, bytes)) return false;
        return word(bytes.data()) == expected && word(bytes.data() + 2) == expected &&
               word(bytes.data() + 4) == expected;
    }
};

struct Picture {
    unsigned subfile{}, width{}, height{}, compression{1}, photometric{}, orientation{};
    unsigned samples{}, planar{1}, rows{0xffffffffu}, predictor{1}, fillOrder{1};
    unsigned strip{}, stripSize{}, jpeg{}, jpegSize{}, exif{};
    Field bits, sampleFormat, subIfds, jpgFromRaw;
    bool incompatibleStrip{};

    void entry(unsigned tag, Field field) {
        const auto value = field.scalar();
        switch (tag) {
        case 46: jpgFromRaw = field; break;
        case 254: subfile = value; break;
        case 256: width = value; break;
        case 257: height = value; break;
        case 258: bits = field; break;
        case 259: compression = value; break;
        case 262: photometric = value; break;
        case 266: fillOrder = value; break;
        case 273: strip = value; break;
        case 274: if (value >= 1 && value <= 8) orientation = value; break;
        case 277: samples = value; break;
        case 278: rows = value; break;
        case 279: stripSize = value; break;
        case 284: planar = value; break;
        case 317: predictor = value; break;
        case 330: subIfds = field; break;
        case 339: sampleFormat = field; break;
        case 513: jpeg = value; break;
        case 514: jpegSize = value; break;
        case 34665: if (field.pointer() && field.count == 1) exif = field.value; break;
        case 322: case 323: case 324: case 325: // tiled storage
        case 338: case 33421: case 33422: // ExtraSamples or CFA
            incompatibleStrip = true;
            break;
        }
    }

    void addPreviews(const Tiff& tiff, bool panasonic) const {
        if (panasonic && jpgFromRaw.type == 7 && jpgFromRaw.value >= 8 && jpgFromRaw.count > 4)
            tiff.input.add({jpgFromRaw.value, jpgFromRaw.count, orientation});
        if (photometric == 32803 || photometric == 34892) return; // CFA or LinearRaw
        if (jpeg >= 8 && jpegSize) tiff.input.add({jpeg, jpegSize, orientation});
        if (strip < 8 || !stripSize || incompatibleStrip || !width || !height || rows < height ||
            planar != 1 || predictor != 1 || fillOrder != 1) return;
        // Raw sensor strips can also use JPEG compression, e.g. lossless CR2.
        if (compression == 6 || compression == 7) {
            if ((photometric == 2 || photometric == 6 || !photometric) && tiff.triple(bits, 8))
                tiff.input.add({strip, stripSize, orientation});
            return;
        }
        // Only reduced images, with one complete, tightly packed unsigned RGB strip.
        if (subfile != 1 || compression != 1 || photometric != 2 || samples != 3 || stripSize % 3 ||
            std::uint64_t(width) * height != stripSize / 3 || !tiff.triple(bits, 8) ||
            (sampleFormat.type && !tiff.triple(sampleFormat, 1))) return;
        tiff.input.add({strip, stripSize, orientation, width, height});
    }
};

void olympusPreview(const Tiff& tiff, const Picture& root) {
    Field note;
    tiff.directory(root.exif, tiff.input.size(), [&](unsigned tag, Field field) {
        if (tag == 37500) note = field;
    });
    const auto end = std::uint64_t(note.value) + note.count;
    constexpr std::array<std::uint8_t, 8> olymp{'O', 'L', 'Y', 'M', 'P', 0, 1, 0};
    std::array<std::uint8_t, 8> signature{};
    if (note.type != 7 || note.value < 8 || note.count < signature.size() || end > tiff.input.size() ||
        !tiff.input.read(note.value, signature) || signature != olymp) return;
    // OLYMP uses TIFF-relative offsets. The thumbnail can lie outside MakerNote.
    tiff.directory(note.value + signature.size(), end, [&](unsigned tag, Field field) {
        if (tag == 0x100 && field.type == 7 && field.value >= 8 && field.count > 4)
            tiff.input.add({field.value, field.count, root.orientation});
    });
}

struct Directories {
    static constexpr unsigned limit = 32;
    struct Link { unsigned offset, orientation; };
    std::array<Link, limit> links{};
    unsigned count{};

    void enqueue(unsigned offset, unsigned orientation) {
        if (offset < 8 || count >= links.size()) return;
        for (unsigned i = 0; i < count; ++i)
            if (links[i].offset == offset) return;
        links[count++] = {offset, orientation};
    }

    void children(const Tiff& tiff, Field field, unsigned orientation) {
        if (!field.pointer() || !field.count || field.count > links.size()) return;
        if (field.count == 1) return enqueue(field.value, orientation);
        std::array<std::uint8_t, limit * 4> offsets;
        if (field.value < 8 || !tiff.input.read(field.value, std::span(offsets).first(field.count * 4))) return;
        for (unsigned i = 0; i < field.count; ++i) enqueue(tiff.dword(offsets.data() + i * 4), orientation);
    }
};

} // namespace

void locateTiff(Input& input, std::wstring_view extension) {
    std::array<std::uint8_t, 8> header{};
    if (!input.read(0, header) || header[0] != header[1] || (header[0] != 'I' && header[0] != 'M')) return;
    const Tiff tiff{input, header[0] == 'I'};
    const unsigned magic = tiff.word(header.data() + 2);
    const bool panasonic = tiff.little && magic == 0x55 &&
        (extension == L".rw2" || extension == L".rwl");
    const bool olympus = extension == L".orf" && (magic == 0x4f52 || magic == 0x5352);
    if (magic != 42 && !panasonic && !olympus) return;

    Directories pending;
    pending.enqueue(tiff.dword(header.data() + 4), 0);
    for (unsigned i = 0; i < pending.count; ++i) {
        const auto link = pending.links[i];
        Picture picture;
        picture.orientation = link.orientation;
        const auto next = tiff.directory(link.offset, input.size(), [&](unsigned tag, Field field) {
            picture.entry(tag, field);
        });
        picture.addPreviews(tiff, panasonic);
        if (!i && olympus && picture.exif) olympusPreview(tiff, picture);
        pending.enqueue(next, picture.orientation);
        pending.children(tiff, picture.subIfds, picture.orientation);
    }
}

} // namespace ippview::raw
