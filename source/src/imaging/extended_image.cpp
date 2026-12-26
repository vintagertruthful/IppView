#include "extended_image.h"
#include "raw_preview.h"
#include "codec_loader.h"
#include "codec_svg.h"

#include <DirectXTex.h>
#include <gdiplus.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <zlib.h>

#include <array>
#include <cmath>
#include <fstream>

namespace ippview {
namespace {

using Microsoft::WRL::ComPtr;

struct DecodeProgress {
    const DecodeRequest& request;
    const std::atomic<std::uint64_t>& latest;

    bool cancelled() const { return latest.load(std::memory_order_relaxed) != request.generation; }
};

constexpr size_t vectorFileLimit = 16 << 20;

std::vector<std::uint8_t> inflateSvg(std::span<const std::uint8_t> compressed) {
    z_stream stream{};
    if (inflateInit2(&stream, 15 + 16) != Z_OK) return {};
    struct InflateScope {
        z_stream& stream;
        ~InflateScope() { inflateEnd(&stream); }
    } scope{stream};
    stream.next_in = const_cast<Bytef*>(compressed.data());
    stream.avail_in = static_cast<uInt>(compressed.size());
    std::array<std::uint8_t, 32 * 1024> buffer{};
    std::vector<std::uint8_t> output;
    int status{};
    do {
        stream.next_out = buffer.data();
        stream.avail_out = static_cast<uInt>(buffer.size());
        status = inflate(&stream, Z_NO_FLUSH);
        const size_t added = buffer.size() - stream.avail_out;
        if (added > vectorFileLimit - output.size()) return {};
        output.insert(output.end(), buffer.begin(), buffer.begin() + added);
    } while (status == Z_OK);
    if (status != Z_STREAM_END || stream.avail_in) return {};
    return output;
}

std::vector<std::uint8_t> svgUtf8(std::span<const std::uint8_t> input, bool littleEndian) {
    if (input.size() < 4 || input.size() % 2) return {};
    std::wstring text(input.size() / 2 - 1, L'\0');
    const unsigned high = littleEndian ? 1 : 0, low = littleEndian ? 0 : 1;
    for (size_t i = 0; i < text.size(); ++i)
        text[i] = static_cast<wchar_t>((input[2 + i * 2 + high] << 8) | input[2 + i * 2 + low]);
    const auto count = static_cast<int>(text.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), count, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0 || static_cast<size_t>(bytes) > vectorFileLimit) return {};
    std::vector<std::uint8_t> output(bytes);
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), count,
                             reinterpret_cast<char*>(output.data()), bytes, nullptr, nullptr)) return {};
    return output;
}

bool readSvg(ExtendedFormat format, const DecodeProgress& progress, Image& image) {
    if (image.fileBytes > vectorFileLimit) return false;
    const auto file = image.archiveData ? std::vector<std::uint8_t>{} : readImageFile(progress.request.path, vectorFileLimit);
    std::span<const std::uint8_t> contents = image.archiveData ? std::span<const std::uint8_t>(*image.archiveData) : file;
    std::vector<std::uint8_t> inflated, utf8;
    if (format == ExtendedFormat::Svgz || (contents.size() >= 2 && contents[0] == 0x1f && contents[1] == 0x8b)) {
        inflated = inflateSvg(contents);
        contents = inflated;
    }
    if (contents.size() >= 2 && ((contents[0] == 0xff && contents[1] == 0xfe) ||
                                (contents[0] == 0xfe && contents[1] == 0xff))) {
        utf8 = svgUtf8(contents, contents[0] == 0xff);
        contents = utf8;
    }
    if (contents.empty() || progress.cancelled()) return false;
    double width{}, height{};
    bool resvg{};
    std::shared_ptr<IppViewSvg> document(
        ippview_svg_open(reinterpret_cast<const char*>(contents.data()), contents.size(), &width, &height, &resvg),
        ippview_svg_close);
    if (!document || progress.cancelled()) return false;
    if (!(width > 0 && height > 0 && width <= 1'048'576 && height <= 1'048'576)) return false;
    image.width = static_cast<unsigned>(std::ceil(width));
    image.height = static_cast<unsigned>(std::ceil(height));
    const auto [w, h] = previewSize(image.width, image.height, progress.request.maxWidth, progress.request.maxHeight);
    PixelBuffer pixels{w, h, std::vector<std::uint8_t>(static_cast<size_t>(w) * h * 4)};
    if (!ippview_svg_render(document.get(), w, h, pixels.bgra.data(), 0, 0, image.width, image.height) ||
        progress.cancelled()) return false;
    image.preview = std::move(pixels);
    image.backend = resvg ? L"resvg" : L"LunaSVG";
    image.alpha = true;
    image.regionDecoder = RegionDecoder::Svg;
    image.svgDocument = std::move(document);
    return true;
}

bool readMetafile(const DecodeProgress& progress, Image& image) {
    if (!image.fileBytes || image.fileBytes > vectorFileLimit) return false;
    struct GdiPlus {
        ULONG_PTR token{};
        GdiPlus() {
            Gdiplus::GdiplusStartupInput input;
            input.SuppressExternalCodecs = TRUE;
            Gdiplus::GdiplusStartup(&token, &input, nullptr);
        }
        ~GdiPlus() { if (token) Gdiplus::GdiplusShutdown(token); }
    };
    static const GdiPlus gdiPlus;
    if (!gdiPlus.token) return false;
    ComPtr<IStream> stream;
    if (FAILED(SHCreateStreamOnFileEx(progress.request.path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE,
                                     0, FALSE, nullptr, &stream))) return false;
    Gdiplus::Metafile metafile(stream.Get());
    if (metafile.GetLastStatus() != Gdiplus::Ok || metafile.GetType() != Gdiplus::ImageTypeMetafile) return false;
    image.width = metafile.GetWidth();
    image.height = metafile.GetHeight();
    if (!image.width || !image.height || image.width > 1'048'576 || image.height > 1'048'576) return false;
    const auto [w, h] = previewSize(image.width, image.height, progress.request.maxWidth, progress.request.maxHeight);
    PixelBuffer pixels{w, h, std::vector<std::uint8_t>(static_cast<size_t>(w) * h * 4)};
    Gdiplus::Bitmap bitmap(static_cast<INT>(w), static_cast<INT>(h), static_cast<INT>(w * 4),
                           PixelFormat32bppPARGB, pixels.bgra.data());
    Gdiplus::Graphics graphics(&bitmap);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    if (progress.cancelled() ||
        graphics.DrawImage(&metafile, 0, 0, static_cast<INT>(w), static_cast<INT>(h)) != Gdiplus::Ok) return false;
    graphics.Flush(Gdiplus::FlushIntentionSync);
    image.preview = std::move(pixels);
    image.backend = L"GDI+ Metafile";
    image.alpha = true;
    return true;
}

bool readIndexedTga(const DecodeProgress& progress, Image& image) {
    const auto data = readImageFile(progress.request.path, extendedFileLimit);
    if (data.size() < 18 || data[1] != 1 || (data[2] != 1 && data[2] != 9)) return false;
    const auto word = [&](size_t offset) -> unsigned { return data[offset] | (data[offset + 1] << 8); };
    const unsigned firstColor = word(3), colors = word(5), colorBits = data[7];
    const unsigned width = word(12), height = word(14), indexBits = data[16];
    if (!colors || (indexBits != 8 && indexBits != 16) ||
        (colorBits != 15 && colorBits != 16 && colorBits != 24 && colorBits != 32)) return false;
    const auto count = static_cast<std::uint64_t>(width) * height;
    const unsigned colorBytes = (colorBits + 7) / 8;
    const unsigned indexBytes = indexBits / 8;
    const size_t palette = 18 + data[0];
    size_t offset = palette + static_cast<size_t>(colors) * colorBytes;
    if (!count || count > extendedPixelLimit || offset > data.size()) return false;
    const auto minimumBytes = data[2] == 9 ? ((count + 127) / 128) * (indexBytes + 1) : count * indexBytes;
    if (minimumBytes > data.size() - offset) return false;
    const bool rightOrigin = (data[17] & 0x10) != 0, topOrigin = (data[17] & 0x20) != 0;
    const bool alpha = (data[17] & 15) != 0 && (colorBits == 16 || colorBits == 32);
    std::vector<std::uint8_t> pixels(static_cast<size_t>(count) * 4);
    size_t done{};
    unsigned index{};
    while (done < count) {
        if (progress.cancelled()) return false;
        unsigned run = 1;
        bool repeat = false;
        if (data[2] == 9) {
            if (offset == data.size()) return false;
            const auto header = data[offset++];
            repeat = (header & 128) != 0;
            run = (header & 127) + 1;
        }
        if (run > count - done || (repeat ? 1 : run) * indexBytes > data.size() - offset) return false;
        for (unsigned n = 0; n < run; ++n, ++done) {
            if (!repeat || !n) {
                index = indexBytes == 1 ? data[offset] : word(offset);
                offset += indexBytes;
                if (index < firstColor || index - firstColor >= colors) return false;
            }
            unsigned x = static_cast<unsigned>(done % width), y = static_cast<unsigned>(done / width);
            if (rightOrigin) x = width - 1 - x;
            if (!topOrigin) y = height - 1 - y;
            auto* output = pixels.data() + (static_cast<size_t>(y) * width + x) * 4;
            const auto color = palette + static_cast<size_t>(index - firstColor) * colorBytes;
            output[3] = 255;
            if (colorBytes == 2) {
                const auto packed = word(color);
                for (unsigned c = 0; c < 3; ++c) {
                    const auto channel = (packed >> (c * 5)) & 31;
                    output[c] = static_cast<std::uint8_t>((channel << 3) | (channel >> 2));
                }
                if (alpha && !(packed & 0x8000)) output[3] = 0;
            } else {
                std::copy_n(data.data() + color, alpha ? 4 : 3, output);
            }
        }
    }
    image.alpha = alpha;
    image.backend = L"IppView (indexed TGA)";
    return copyExternalPixels({pixels.data(), width, height, width * 4, GUID_WICPixelFormat32bppBGRA},
                               progress.request, image);
}

bool readTexture(ExtendedFormat format, const DecodeProgress& progress, Image& image) {
    using namespace DirectX;
    if (!image.fileBytes || image.fileBytes > extendedFileLimit) return false;
    const auto* path = progress.request.path.c_str();
    const bool dds = format == ExtendedFormat::Dds;
    constexpr auto ddsFlags = DDS_FLAGS_IGNORE_MIPS;
    TexMetadata metadata;
    const HRESULT header = dds ? GetMetadataFromDDSFile(path, ddsFlags, metadata) :
                                GetMetadataFromTGAFile(path, TGA_FLAGS_NONE, metadata);
    if (FAILED(header)) return !dds && readIndexedTga(progress, image);
    if (!metadata.width || !metadata.height || !metadata.arraySize || !metadata.depth ||
        metadata.width > extendedPixelLimit / metadata.height / metadata.arraySize / metadata.depth ||
        progress.cancelled()) return false;
    ScratchImage decoded, decompressed, converted;
    const HRESULT status = dds ? LoadFromDDSFile(path, ddsFlags, nullptr, decoded) :
                                 LoadFromTGAFile(path, TGA_FLAGS_NONE, nullptr, decoded);
    if (FAILED(status)) return !dds && readIndexedTga(progress, image);
    if (progress.cancelled()) return false;
    auto* pixels = decoded.GetImage(0, 0, 0);
    if (!pixels) return false;
    const bool alpha = HasAlpha(pixels->format) && metadata.GetAlphaMode() != TEX_ALPHA_MODE_OPAQUE;
    if (IsCompressed(pixels->format)) {
        if (FAILED(Decompress(*pixels, DXGI_FORMAT_UNKNOWN, decompressed))) return false;
        pixels = decompressed.GetImage(0, 0, 0);
    }
    if (pixels->format != DXGI_FORMAT_R8G8B8A8_UNORM && pixels->format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
        if (FAILED(Convert(*pixels, DXGI_FORMAT_R8G8B8A8_UNORM, TEX_FILTER_DEFAULT, 0.5f, converted))) return false;
        pixels = converted.GetImage(0, 0, 0);
    }
    const auto pixelFormat = !alpha ? GUID_WICPixelFormat32bppRGB :
        metadata.GetAlphaMode() == TEX_ALPHA_MODE_PREMULTIPLIED ? GUID_WICPixelFormat32bppPRGBA : GUID_WICPixelFormat32bppRGBA;
    image.alpha = alpha;
    image.backend = L"DirectXTex";
    if (progress.cancelled() ||
        !copyExternalPixels({pixels->pixels, static_cast<unsigned>(pixels->width), static_cast<unsigned>(pixels->height),
                              static_cast<unsigned>(pixels->rowPitch), pixelFormat}, progress.request, image)) return false;
    if (alpha) {
        const auto& bgra = image.preview.bgra;
        image.alpha = false;
        for (size_t i = 3; i < bgra.size(); i += 4) {
            if (bgra[i] != 255) {
                image.alpha = true;
                break;
            }
        }
    }
    return true;
}


} // namespace

#ifdef IPPVIEW_SYSTEM_CODECS
static bool readLegacyTiffPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image) {
    std::ifstream file(request.path, std::ios::binary);
    const auto readAt = [&](std::uint64_t offset, std::span<std::uint8_t> bytes) {
        if (offset > image.fileBytes || bytes.size() > image.fileBytes - offset ||
            latest.load(std::memory_order_relaxed) != request.generation) return false;
        return static_cast<bool>(file.seekg(static_cast<std::streamoff>(offset)).read(
            reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
    };
    std::array<std::uint8_t, 8> header{};
    if (!readAt(0, header)) return false;
    const bool little = header[0] == 'I' && header[1] == 'I';
    if (!little && !(header[0] == 'M' && header[1] == 'M')) return false;
    const auto number = [little](std::span<const std::uint8_t> bytes, size_t offset, unsigned length) {
        std::uint32_t result{};
        for (unsigned i = 0; i < length; ++i)
            result = (result << 8) | bytes[offset + (little ? length - 1 - i : i)];
        return result;
    };
    if (number(header, 2, 2) != 42) return false;

    constexpr size_t entryBytes = 12;
    constexpr unsigned maxEntries = 512;
    constexpr std::uint32_t maxJpegBytes = 16u * 1024 * 1024;
    std::uint64_t directory = number(header, 4, 4);
    unsigned orientation = 1;
    const auto readJpeg = [&](std::uint32_t offset, std::uint32_t length) {
        if (offset < 8 || length < 4 || length > maxJpegBytes ||
            offset > image.fileBytes || length > image.fileBytes - offset) return false;
        std::array<std::uint8_t, 2> signature{};
        if (!readAt(offset, signature) || signature[0] != 0xff || signature[1] != 0xd8) return false;
        std::vector<std::uint8_t> jpeg(length);
        return readAt(offset, jpeg) && readEmbeddedJpeg(jpeg, orientation, request, image);
    };
    for (unsigned visited = 0; visited < 8 && directory >= 8; ++visited) {
        std::array<std::uint8_t, 2> countBytes{};
        if (!readAt(directory, countBytes)) break;
        const auto count = number(countBytes, 0, 2);
        if (count > maxEntries) break;
        std::array<std::uint8_t, maxEntries * entryBytes + 4> entries{};
        const auto entriesSize = count * entryBytes;
        if (!readAt(directory + 2, std::span(entries).first(entriesSize + 4))) break;
        std::uint32_t compression{}, photometric{}, jpegOffset{}, jpegLength{}, stripOffset{}, stripLength{};
        for (size_t i = 0; i < entriesSize; i += entryBytes) {
            const auto type = number(entries, i + 2, 2);
            if ((type != 3 && type != 4) || number(entries, i + 4, 4) != 1) continue;
            const auto value = number(entries, i + 8, type == 3 ? 2 : 4);
            switch (number(entries, i, 2)) {
            case 259: compression = value; break;
            case 262: photometric = value; break;
            case 273: stripOffset = value; break;
            case 274: if (value >= 1 && value <= 8) orientation = value; break;
            case 279: stripLength = value; break;
            case 513: jpegOffset = value; break;
            case 514: jpegLength = value; break;
            }
        }
        if (readJpeg(jpegOffset, jpegLength) ||
            ((compression == 6 || compression == 7) && photometric != 32803 && photometric != 34892 &&
                readJpeg(stripOffset, stripLength))) {
            image.rawSource = RawSource::Embedded;
            image.backend = L"RAW (embedded JPEG)";
            return true;
        }
        directory = number(entries, entriesSize, 4);
    }
    return false;
}

bool readRawEmbeddedPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image) {
    // Nikon's first IFD is often a 160x120 thumbnail. Rank the SubIFD previews by area first.
    const auto extension = request.path.extension();
    if (!_wcsicmp(extension.c_str(), L".nef") || !_wcsicmp(extension.c_str(), L".nrw"))
        return readCameraPreview(request, latest, image) || readLegacyTiffPreview(request, latest, image);
    return readLegacyTiffPreview(request, latest, image) || readCameraPreview(request, latest, image);
}
#endif

ExtendedFormat extendedFormat(std::wstring_view extension) {
    if (extension == L".svg") return ExtendedFormat::Svg;
    if (extension == L".svgz") return ExtendedFormat::Svgz;
    if (extension == L".tga") return ExtendedFormat::Tga;
    if (extension == L".dds") return ExtendedFormat::Dds;
    if (extension == L".emf" || extension == L".wmf") return ExtendedFormat::Metafile;
#ifdef IPPVIEW_JXL
    if (extension == L".jxl") return ExtendedFormat::Jxl;
#endif
    return ExtendedFormat::None;
}

bool readExtendedPreview(ExtendedFormat format, const DecodeRequest& request,
                         const std::atomic<std::uint64_t>& latest, DecodeResult& result) {
    DecodeProgress progress{request, latest};
    auto& image = result.image;
    if (request.page) return false;
    if ((format == ExtendedFormat::Jxl ||
         format == ExtendedFormat::Svg || format == ExtendedFormat::Svgz) &&
        !prepareExtendedCodecs()) {
        result.error = L"无法加载扩展解码组件。请检查 EXE 旁的 codecs 文件夹。";
        return false;
    }
    switch (format) {
    case ExtendedFormat::Svg: case ExtendedFormat::Svgz: return readSvg(format, progress, image);
    case ExtendedFormat::Tga: case ExtendedFormat::Dds: return readTexture(format, progress, image);
    case ExtendedFormat::Metafile: return readMetafile(progress, image);
#ifdef IPPVIEW_JXL
    case ExtendedFormat::Jxl: return readJxlPreview(request, latest, result);
#endif
    default: return false;
    }
}

PixelBuffer readSvgRegion(const RegionRequest& request) {
    if (!request.svgDocument) return {};
    const auto& area = request.region;
    PixelBuffer pixels{request.outputWidth, request.outputHeight,
        std::vector<std::uint8_t>(static_cast<size_t>(request.outputWidth) * request.outputHeight * 4)};
    if (!ippview_svg_render(request.svgDocument.get(), pixels.width, pixels.height, pixels.bgra.data(),
                            area.x, area.y, area.width, area.height)) return {};
    return pixels;
}

} // namespace ippview
