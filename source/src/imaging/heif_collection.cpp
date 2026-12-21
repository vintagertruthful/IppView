#include "heif_collection.h"
#include "bmff_box.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <unordered_set>
#include <vector>
#include <wrl/implements.h>
#include <shlwapi.h>

namespace ippview {
namespace {
using Microsoft::WRL::ComPtr;
using bmff::Box;
using bmff::type;
using Offset = std::uint64_t;

constexpr unsigned maxBoxes = 4096;
constexpr unsigned maxPages = 1024;

struct StreamSource {
    ComPtr<IStream> stream;
    std::span<const std::uint8_t> memory;
    Offset size{};
    std::mutex mutex;

    HRESULT seek(Offset offset) const {
        LARGE_INTEGER location{};
        location.QuadPart = static_cast<LONGLONG>(offset);
        return stream->Seek(location, STREAM_SEEK_SET, nullptr);
    }

    bool read(Offset offset, std::span<std::uint8_t> bytes) const {
        if (offset > size || bytes.size() > size - offset) return false;
        if (!memory.empty()) {
            std::ranges::copy(memory.subspan(static_cast<size_t>(offset), bytes.size()), bytes.begin());
            return true;
        }
        if (FAILED(seek(offset))) return false;
        ULONG actual{};
        return SUCCEEDED(stream->Read(bytes.data(), static_cast<ULONG>(bytes.size()), &actual)) &&
               actual == bytes.size();
    }
};

struct Collection {
    Offset primaryOffset{};
    unsigned idWidth{};
    std::vector<std::uint32_t> items;
};

struct PrimaryItem {
    Offset offset{};
    unsigned width{};
    std::array<std::uint8_t, 4> bytes{};
};

bool readHeader(const StreamSource& source, Box box, std::span<std::uint8_t> bytes) {
    return bytes.size() <= box.end - box.payload && source.read(box.payload, bytes);
}

// The standalone JPEG subset has one file-relative iloc v0 extent in a single mdat.
bool readJpegExtent(const StreamSource& source, Box location, Box media, std::uint32_t id, HeifJpeg& jpeg) {
    constexpr Offset maxBytes = 16 * 1024 * 1024;
    std::array<std::uint8_t, 38> buffer{};
    const auto size = location.end - location.payload;
    if (size < 14 || size > buffer.size() || !readHeader(source, location, std::span(buffer).first(size))) return false;
    const std::span fields(buffer);
    const unsigned offsetWidth = fields[4] >> 4, lengthWidth = fields[4] & 15, baseWidth = fields[5] >> 4;
    const auto validWidth = [](unsigned width) { return !width || width == 4 || width == 8; };
    if (bmff::bigEndian(fields.first(4)) || (fields[5] & 15) ||
        !validWidth(baseWidth) || !validWidth(offsetWidth) || !validWidth(lengthWidth) || !lengthWidth ||
        size != 14 + baseWidth + offsetWidth + lengthWidth ||
        bmff::bigEndian(fields.subspan(6, 2)) != 1 || bmff::bigEndian(fields.subspan(8, 2)) != id ||
        bmff::bigEndian(fields.subspan(10, 2)) || bmff::bigEndian(fields.subspan(12 + baseWidth, 2)) != 1) return false;

    const auto base = bmff::bigEndian(fields.subspan(12, baseWidth));
    const auto offset = bmff::bigEndian(fields.subspan(14 + baseWidth, offsetWidth));
    const auto length = bmff::bigEndian(fields.subspan(14 + baseWidth + offsetWidth, lengthWidth));
    if (base > media.end || offset > media.end - base || base + offset < media.payload ||
        length < 4 || length > maxBytes || length > media.end - base - offset) return false;
    jpeg.data.resize(length);
    return source.read(base + offset, jpeg.data) && jpeg.data[0] == 0xff && jpeg.data[1] == 0xd8 &&
           jpeg.data[length - 2] == 0xff && jpeg.data[length - 1] == 0xd9;
}

bool readJpegProperties(const StreamSource& source, Box properties, std::uint32_t id, HeifJpeg& jpeg) {
    const auto read = [&](Offset offset, std::span<std::uint8_t> bytes) { return source.read(offset, bytes); };
    const auto container = bmff::nextBox(read, properties.payload, properties.end);
    if (container.type != type("ipco")) return false;
    const auto associations = bmff::nextBox(read, container.end, properties.end);
    if (associations.type != type("ipma") || associations.end != properties.end) return false;

    // One association per property. A transform, auxiliary image or separate JPEG tables
    // would change the meaning of the embedded stream, so accept only the handled types.
    std::array<Box, 3> entries{};
    unsigned count{};
    for (auto at = container.payload; at < container.end;) {
        const auto property = bmff::nextBox(read, at, container.end);
        if (!property.end || count == entries.size()) return false;
        entries[count++] = property;
        at = property.end;
    }
    std::array<std::uint8_t, 14> buffer{};
    const std::span fields(buffer);
    if (associations.end - associations.payload != 11 + count ||
        !readHeader(source, associations, fields.first(11 + count)) ||
        bmff::bigEndian(fields.first(8)) != 1 || bmff::bigEndian(fields.subspan(8, 2)) != id ||
        fields[10] != count) return false;
    bool hasPixelInfo{};
    for (auto association : fields.subspan(11, count)) {
        const unsigned index = association & 0x7f;
        if (!index || index > count) return false;
        auto& property = entries[index - 1];
        const auto size = property.end - property.payload;
        std::array<std::uint8_t, 44> header{};
        const std::span bytes(header);
        if (property.type == type("ispe")) {
            if (jpeg.width || size != 12 || !readHeader(source, property, bytes.first(12)) ||
                bmff::bigEndian(bytes.first(4))) return false;
            jpeg.width = static_cast<unsigned>(bmff::bigEndian(bytes.subspan(4, 4)));
            jpeg.height = static_cast<unsigned>(bmff::bigEndian(bytes.subspan(8, 4)));
            if (!jpeg.width || !jpeg.height || jpeg.width > UINT16_MAX || jpeg.height > UINT16_MAX) return false;
        } else if (property.type == type("pixi")) {
            if (hasPixelInfo || size != 8 || !readHeader(source, property, bytes.first(8)) ||
                bmff::bigEndian(bytes.first(8)) != 0x03080808) return false;
            hasPixelInfo = true;
        } else if (property.type == type("colr")) {
            if (jpeg.hasIcc || (association & 0x80) || size < 132 || !readHeader(source, property, bytes)) return false;
            const auto profile = bmff::bigEndian(bytes.first(4));
            if ((profile != type("prof") && profile != type("rICC")) ||
                bmff::bigEndian(bytes.subspan(4, 4)) != size - 4 || bmff::bigEndian(bytes.last(4)) != type("acsp"))
                return false;
            jpeg.hasIcc = true;
        } else return false;
        property = {};
    }
    return jpeg.width != 0;
}

struct JpegBoxes {
    Box brands, media, handler, location, properties;

    HeifJpeg extract(const StreamSource& source, std::uint32_t id) const {
        std::array<std::uint8_t, 12> buffer{};
        const std::span fields(buffer);
        if (!readHeader(source, brands, fields.first(8)) || (brands.end - brands.payload) % 4) return {};
        const auto major = bmff::bigEndian(fields.first(4));
        if (major != type("jpeg") && major != type("mif1")) return {};
        if (handler.end - handler.payload < 24 || !readHeader(source, handler, fields) ||
            bmff::bigEndian(fields.first(8)) || bmff::bigEndian(fields.last(4)) != type("pict")) return {};

        HeifJpeg result;
        if (!readJpegProperties(source, properties, id, result) || !readJpegExtent(source, location, media, id, result))
            return {};
        return result;
    }
};

std::optional<std::unordered_set<std::uint32_t>> subordinateItems(const StreamSource& source, Box references) {
    std::unordered_set<std::uint32_t> excluded;
    if (!references.end) return excluded;
    std::array<std::uint8_t, 4> version{};
    if (!readHeader(source, references, version) || version[0] > 1) return {};
    const unsigned idWidth = version[0] ? 4 : 2;
    const auto read = [&](Offset offset, std::span<std::uint8_t> bytes) { return source.read(offset, bytes); };
    unsigned boxes{}, totalReferences{};
    for (auto offset = references.payload + 4; offset < references.end;) {
        const auto ref = bmff::nextBox(read, offset, references.end);
        if (!ref.end || ++boxes > maxBoxes) return {};
        offset = ref.end;
        if (ref.type != type("thmb") && ref.type != type("auxl") && ref.type != type("dimg")) continue;
        std::array<std::uint8_t, 6> header{};
        if (!readHeader(source, ref, std::span(header).first(idWidth + 2))) return {};
        const auto count = static_cast<unsigned>(bmff::bigEndian(std::span(header).subspan(idWidth, 2)));
        const auto targets = ref.payload + idWidth + 2;
        if (count > (ref.end - targets) / idWidth || (totalReferences += count) > maxBoxes * 4) return {};
        if (ref.type == type("dimg")) {
            std::vector<std::uint8_t> ids(count * idWidth);
            if (count && !source.read(targets, ids)) return {};
            for (size_t i = 0; i < ids.size(); i += idWidth) {
                excluded.insert(static_cast<std::uint32_t>(bmff::bigEndian(std::span(ids).subspan(i, idWidth))));
            }
        } else {
            excluded.insert(static_cast<std::uint32_t>(bmff::bigEndian(std::span(header).first(idWidth))));
        }
    }
    return excluded;
}

Collection inspectCollection(const StreamSource& source, std::uint32_t* primaryType = nullptr, HeifJpeg* jpeg = nullptr) {
    const auto read = [&](Offset offset, std::span<std::uint8_t> bytes) { return source.read(offset, bytes); };
    // Restrictions on extraction must not affect collection enumeration or the primary type diagnostic.
    bool standalone = jpeg != nullptr;
    Box metadata;
    JpegBoxes layout;
    const auto remember = [&](Box& target, Box box) {
        if (target.end) standalone = false;
        target = box;
    };
    unsigned boxes{};
    for (Offset offset = 0; offset < source.size;) {
        const auto box = bmff::nextBox(read, offset, source.size);
        if (!box.end || ++boxes > maxBoxes || box.type == type("moov")) return {};
        if (box.type == type("meta")) {
            if (metadata.end) return {};
            metadata = box;
        } else if (standalone) {
            if (box.type == type("mdat")) remember(layout.media, box);
            else if (box.type == type("ftyp") && !offset) layout.brands = box;
            else if (box.type != type("free") && box.type != type("skip")) standalone = false;
        }
        offset = box.end;
    }
    std::array<std::uint8_t, 8> header{};
    const std::span fields(header);
    if (!metadata.end || !readHeader(source, metadata, fields.first(4)) || header[0]) return {};
    if (bmff::bigEndian(fields.first(4))) standalone = false;
    Box primary, information, references;
    boxes = 0;
    for (auto offset = metadata.payload + 4; offset < metadata.end;) {
        const auto box = bmff::nextBox(read, offset, metadata.end);
        if (!box.end || ++boxes > maxBoxes) return {};
        Box* target = box.type == type("pitm") ? &primary :
                      box.type == type("iinf") ? &information :
                      box.type == type("iref") ? &references : nullptr;
        if (target) {
            if (target->end) return {};
            *target = box;
        } else if (standalone) {
            if (box.type == type("hdlr")) remember(layout.handler, box);
            else if (box.type == type("iloc")) remember(layout.location, box);
            else if (box.type == type("iprp")) remember(layout.properties, box);
            else if (box.type != type("free")) standalone = false;
        }
        offset = box.end;
    }
    if (!primary.end || !information.end || !readHeader(source, primary, fields.first(4)) || header[0] > 1) return {};
    Collection result{primary.payload + 4, header[0] ? 4u : 2u, {}};
    if (!readHeader(source, primary, fields.first(4 + result.idWidth))) return {};
    const auto primaryId = bmff::bigEndian(fields.subspan(4, result.idWidth));
    if (references.end || primary.end != result.primaryOffset + result.idWidth || bmff::bigEndian(fields.subspan(1, 3)))
        standalone = false;
    if (!readHeader(source, information, fields.first(4)) || header[0] > 1) return {};
    const unsigned countWidth = header[0] ? 4 : 2;
    if (!readHeader(source, information, fields.first(4 + countWidth))) return {};
    const auto count = bmff::bigEndian(fields.subspan(4, countWidth));
    if (!count || count > maxBoxes || (count == 1 && !primaryType)) return {};
    if (count != 1 || bmff::bigEndian(fields.subspan(1, 3))) standalone = false;
    const auto excluded = subordinateItems(source, primaryType ? Box{} : references);
    if (!excluded) return {};

    auto offset = information.payload + 4 + countWidth;
    bool hasHevc = false;
    std::unordered_set<std::uint32_t> listed;
    for (unsigned i = 0; i < count; ++i) {
        const auto item = bmff::nextBox(read, offset, information.end);
        if (!item.end || item.type != type("infe") || !readHeader(source, item, fields.first(4))) return {};
        offset = item.end;
        const auto version = header[0];
        if (version != 2 && version != 3) continue;
        const unsigned idWidth = version == 2 ? 2 : 4;
        const bool hidden = (header[3] & 1) != 0;
        std::array<std::uint8_t, 10> entry{};
        const auto fieldsAfterVersion = std::span(entry).first(idWidth + 6);
        if (fieldsAfterVersion.size() > item.end - item.payload - 4 ||
            !source.read(item.payload + 4, fieldsAfterVersion)) return {};
        const auto id = static_cast<std::uint32_t>(bmff::bigEndian(fieldsAfterVersion.first(idWidth)));
        if (!id || !listed.insert(id).second) return {};
        const auto format = bmff::bigEndian(fieldsAfterVersion.subspan(idWidth + 2, 4));
        if (primaryType) {
            if (id != primaryId) continue;
            *primaryType = static_cast<std::uint32_t>(format);
            if (standalone && format == type("jpeg") && item.end == information.end &&
                !bmff::bigEndian(fields.subspan(1, 3)) && !bmff::bigEndian(fieldsAfterVersion.subspan(idWidth, 2)) &&
                item.end - item.payload > 4 + fieldsAfterVersion.size() &&
                source.read(item.end - 1, fields.first(1)) && !header[0]) {
                *jpeg = layout.extract(source, id);
            }
            return {};
        }
        const bool hevc = format == type("hvc1") || format == type("hev1");
        hasHevc |= hevc;
        const bool displayable = hevc || format == type("av01") || format == type("grid") ||
                                 format == type("iovl") || format == type("iden");
        if (!hidden && displayable && !excluded->contains(id)) result.items.push_back(id);
    }
    if (!hasHevc || result.items.size() < 2 || result.items.size() > maxPages) return {};
    const auto primaryAt = std::ranges::find(result.items, primaryId);
    if (primaryAt == result.items.end()) return {};
    if (result.idWidth == 2 && std::ranges::any_of(result.items, [](auto id) { return id > UINT16_MAX; })) return {};
    std::rotate(result.items.begin(), primaryAt, primaryAt + 1);
    return result;
}

// WIC reads the original stream with only the primary item's ID substituted.
// Clones share the read-only backing and keep their own cursor.
class PrimaryItemStream final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IStream> {
public:
    PrimaryItemStream(std::shared_ptr<StreamSource> source, PrimaryItem item, std::int64_t cursor = 0)
        : source_(std::move(source)), item_(item), cursor_(cursor) {}

    STDMETHODIMP Read(void* data, ULONG count, ULONG* read) override {
        if (read) *read = 0;
        if (!count) return S_OK;
        if (!data) return STG_E_INVALIDPOINTER;
        const std::scoped_lock lock(source_->mutex);
        const auto offset = static_cast<Offset>(cursor_);
        if (offset >= source_->size) return S_FALSE;
        const auto status = source_->seek(offset);
        if (FAILED(status)) return status;
        ULONG actual{};
        const auto wanted = static_cast<ULONG>(std::min<Offset>(count, source_->size - offset));
        const auto result = source_->stream->Read(data, wanted, &actual);
        if (FAILED(result)) return result;
        for (unsigned i = 0; i < item_.width; ++i) {
            const auto byte = item_.offset + i;
            if (byte >= offset && byte - offset < actual)
                static_cast<std::uint8_t*>(data)[byte - offset] = item_.bytes[i];
        }
        cursor_ += actual;
        if (read) *read = actual;
        return actual == count ? S_OK : S_FALSE;
    }

    STDMETHODIMP Seek(LARGE_INTEGER offset, DWORD origin, ULARGE_INTEGER* position) override {
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        const std::scoped_lock lock(source_->mutex);
        const std::int64_t base = origin == STREAM_SEEK_SET ? 0 :
            origin == STREAM_SEEK_CUR ? cursor_ : static_cast<std::int64_t>(source_->size);
        if (offset.QuadPart < -base || offset.QuadPart > std::numeric_limits<std::int64_t>::max() - base)
            return STG_E_INVALIDFUNCTION;
        cursor_ = base + offset.QuadPart;
        if (position) position->QuadPart = cursor_;
        return S_OK;
    }

    STDMETHODIMP Stat(STATSTG* stats, DWORD) override {
        if (!stats) return E_POINTER;
        *stats = {};
        stats->type = STGTY_STREAM;
        stats->cbSize.QuadPart = source_->size;
        stats->grfMode = STGM_READ;
        return S_OK;
    }

    STDMETHODIMP Clone(IStream** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        const std::scoped_lock lock(source_->mutex);
        auto clone = Microsoft::WRL::Make<PrimaryItemStream>(source_, item_, cursor_);
        if (!clone) return E_OUTOFMEMORY;
        *output = clone.Detach();
        return S_OK;
    }

    STDMETHODIMP Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    STDMETHODIMP Commit(DWORD) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP Revert() override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    STDMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }

private:
    std::shared_ptr<StreamSource> source_;
    PrimaryItem item_;
    std::int64_t cursor_;
};
} // namespace

const wchar_t* unsupportedHeifPayload(const std::filesystem::path& path, std::span<const std::uint8_t> bytes,
                                      std::uint64_t fileSize, HeifJpeg* jpeg) {
    if (jpeg) *jpeg = {};
    StreamSource source;
    source.memory = bytes;
    source.size = bytes.empty() ? fileSize : bytes.size();
    if (bytes.empty() && FAILED(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE,
                                                       0, FALSE, nullptr, &source.stream))) return nullptr;
    std::uint32_t format{};
    inspectCollection(source, &format, jpeg);
    if (format == type("jpeg")) return L"此 HEIF 的主图使用了暂不支持的 JPEG 布局或编码。";
    if (format == type("unci")) return L"此 HEIF 的主图未压缩，当前版本暂不支持。";
    return nullptr;
}

HRESULT readHeifCollectionFrame(IWICImagingFactory* factory, const std::filesystem::path& path,
                                std::span<const std::uint8_t> bytes, unsigned page, UINT& pages,
                                ComPtr<IWICBitmapDecoder>& decoder, ComPtr<IWICBitmapFrameDecode>& frame) try {
    ComPtr<IWICStream> input;
    if (bytes.size() > MAXDWORD || FAILED(factory->CreateStream(&input)))
        return decoder->GetFrame(page, &frame);
    const auto opened = bytes.empty() ? input->InitializeFromFilename(path.c_str(), GENERIC_READ) :
        input->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()));
    STATSTG stat{};
    if (FAILED(opened) || FAILED(input->Stat(&stat, STATFLAG_NONAME)) ||
        stat.cbSize.QuadPart > static_cast<Offset>(std::numeric_limits<std::int64_t>::max()))
        return decoder->GetFrame(page, &frame);

    auto source = std::make_shared<StreamSource>();
    source->stream = input;
    source->size = stat.cbSize.QuadPart;
    const auto collection = inspectCollection(*source);
    if (collection.items.empty()) return decoder->GetFrame(page, &frame);
    pages = static_cast<UINT>(collection.items.size());
    if (!page) return decoder->GetFrame(0, &frame);
    if (page >= pages) return WINCODEC_ERR_FRAMEMISSING;

    PrimaryItem item{collection.primaryOffset, collection.idWidth};
    auto id = collection.items[page];
    for (unsigned i = item.width; i > 0; --i, id >>= 8) item.bytes[i - 1] = static_cast<std::uint8_t>(id);
    auto overlay = Microsoft::WRL::Make<PrimaryItemStream>(source, item);
    if (!overlay) return E_OUTOFMEMORY;
    ComPtr<IWICBitmapDecoder> alternate;
    const auto openedAlternate = factory->CreateDecoderFromStream(overlay.Get(), nullptr,
        WICDecodeMetadataCacheOnDemand, &alternate);
    if (FAILED(openedAlternate)) return openedAlternate;
    const auto result = alternate->GetFrame(0, &frame);
    if (SUCCEEDED(result)) decoder = std::move(alternate);
    return result;
} catch (const std::bad_alloc&) {
    return decoder->GetFrame(page, &frame);
}

} // namespace ippview
