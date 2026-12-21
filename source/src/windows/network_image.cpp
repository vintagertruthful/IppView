#include "compatible_pixels.h"
#include "png_chunks.h"
#include "animation.h"

#include <algorithm>
#include <utility>

namespace ippview {
namespace {

using namespace png_chunks;
constexpr size_t networkFileLimit = 32 << 20;
constexpr std::array<std::uint8_t, 8> jngSignature{139, 74, 78, 71, 13, 10, 26, 10};
constexpr std::array<std::uint8_t, 8> mngSignature{138, 77, 78, 71, 13, 10, 26, 10};

bool readJngImage(Bytes bytes, const DecodeRequest& request, Image& image) {
    size_t offset = 0;
    auto header = nextChunk(bytes, offset);
    if (!header || header->type != tag("JHDR") || header->data.size() != 16 || !header->crcValid()) return false;
    const auto* data = header->data.data();
    const unsigned w = bigEndian(data), h = bigEndian(data + 4);
    const unsigned color = data[8], imageDepth = data[9], alphaDepth = data[12], alphaCompression = data[13];
    const bool alpha = color == 12 || color == 14;
    if (!w || !h || static_cast<std::uint64_t>(w) * h > compatiblePixelLimit ||
        (imageDepth != 8 && imageDepth != 20) || data[10] != 8 ||
        (!alpha && color != 8 && color != 10) || (alpha && (alphaCompression != 0 && alphaCompression != 8)))
        return false;
    std::vector<std::uint8_t> jpeg, mask;
    if (alpha && !alphaCompression) {
        if (alphaDepth != 1 && alphaDepth != 2 && alphaDepth != 4 && alphaDepth != 8 && alphaDepth != 16) return false;
        mask.assign(signature.begin(), signature.end());
        std::array<std::uint8_t, 13> ihdr{};
        writeWord(ihdr.data(), w);
        writeWord(ihdr.data() + 4, h);
        ihdr[8] = static_cast<std::uint8_t>(alphaDepth);
        appendChunk(mask, tag("IHDR"), ihdr);
    }
    bool hasMask = false, separated = false, complete = false;
    while (offset < bytes.size()) {
        auto chunk = nextChunk(bytes, offset);
        if (!chunk || !chunk->crcValid()) return false;
        if (chunk->type == tag("IEND")) {
            complete = chunk->data.empty();
            break;
        }
        if (chunk->type == tag("JDAT") && !separated) jpeg.insert(jpeg.end(), chunk->data.begin(), chunk->data.end());
        else if (chunk->type == tag("JSEP")) separated = true;
        else if (alpha && !alphaCompression && chunk->type == tag("IDAT")) {
            mask.insert(mask.end(), chunk->whole.begin(), chunk->whole.end());
            hasMask = true;
        } else if (alpha && alphaCompression == 8 && chunk->type == tag("JDAA")) {
            mask.insert(mask.end(), chunk->data.begin(), chunk->data.end());
            hasMask = true;
        }
    }
    if (!complete || jpeg.empty() || (alpha && !hasMask)) return false;
    auto source = request;
    source.autoExif = false;
    if (!alpha) {
        if (!readEmbeddedJpeg(jpeg, 1, source, image) || image.width != w || image.height != h) return false;
        image.backend = L"IppView JNG";
        return true;
    }
    source.maxWidth = w;
    source.maxHeight = h;
    // Composite at source size before the shared preview resampler.
    if (previewSize(w, h, w, h) != std::pair{w, h}) return false;
    Image colorImage, alphaImage;
    if (!readEmbeddedJpeg(jpeg, 1, source, colorImage)) return false;
    source.embeddedIcc = false;
    if (alphaCompression) {
        if (!readEmbeddedJpeg(mask, 1, source, alphaImage)) return false;
    } else {
        appendChunk(mask, tag("IEND"), {});
        if (!readEmbeddedPng(mask, source, alphaImage)) return false;
    }
    if (colorImage.width != w || colorImage.height != h || alphaImage.width != w || alphaImage.height != h ||
        colorImage.preview.bgra.size() != alphaImage.preview.bgra.size()) return false;
    auto& raster = colorImage.preview.bgra;
    for (size_t i = 0; i < raster.size(); i += 4) {
        const unsigned a = alphaImage.preview.bgra[i];
        for (unsigned c = 0; c < 3; ++c) raster[i + c] = static_cast<std::uint8_t>((raster[i + c] * a + 127) / 255);
        raster[i + 3] = static_cast<std::uint8_t>(a);
    }
    if (!copyExternalPixels({raster.data(), w, h, w * 4, GUID_WICPixelFormat32bppPBGRA}, request, image)) return false;
    image.alpha = true;
    image.colorManaged = colorImage.colorManaged;
    image.hasEmbeddedIcc = colorImage.hasEmbeddedIcc;
    image.backend = L"IppView JNG";
    return true;
}

bool readMngFirstImage(Bytes bytes, const DecodeRequest& request, Image& image) {
    size_t offset = 0;
    const auto header = nextChunk(bytes, offset);
    if (!header || header->type != tag("MHDR") || header->data.size() != 28 || !header->crcValid()) return false;
    const unsigned w = bigEndian(header->data.data()), h = bigEndian(header->data.data() + 4);
    if (!w || !h || static_cast<std::uint64_t>(w) * h > compatiblePixelLimit) return false;
    std::vector<PngChunk> inherited;
    while (offset < bytes.size()) {
        const auto begin = offset;
        const auto part = nextChunk(bytes, offset);
        if (!part || !part->crcValid()) return false;
        if (part->type == tag("IHDR") || part->type == tag("JHDR")) {
            if (part->data.size() < 8 || bigEndian(part->data.data()) != w || bigEndian(part->data.data() + 4) != h)
                return false;
            const bool isPng = part->type == tag("IHDR");
            std::vector<PngChunk> local;
            bool complete = false, hasAlpha = isPng && part->data.size() == 13 && (part->data[9] & 4);
            while (offset < bytes.size()) {
                const auto chunk = nextChunk(bytes, offset);
                if (!chunk || !chunk->crcValid()) return false;
                if (chunk->type == tag("IEND")) { complete = chunk->data.empty(); break; }
                if (chunk->type == tag("tRNS")) hasAlpha = true;
                local.push_back(*chunk);
                if (local.size() > 65536) return false;
            }
            if (!complete) return false;
            if (isPng) {
                std::vector<std::uint8_t> png(signature.begin(), signature.end());
                png.insert(png.end(), part->whole.begin(), part->whole.end());
                for (const auto& shared : inherited) {
                    if (std::ranges::none_of(local, [&](const auto& c) { return c.type == shared.type; }))
                        png.insert(png.end(), shared.whole.begin(), shared.whole.end());
                }
                png.insert(png.end(), bytes.begin() + begin + part->whole.size(), bytes.begin() + offset);
                if (!readEmbeddedPng(png, request, image)) return false;
                image.alpha = hasAlpha;
            } else if (!readJngImage(bytes.subspan(begin, offset - begin), request, image)) {
                return false;
            }
            image.backend = L"IppView MNG (first image)";
            return true;
        }
        switch (part->type) {
        case tag("cHRM"): case tag("gAMA"): case tag("iCCP"): case tag("sRGB"):
            if (inherited.size() >= 4) return false;
            inherited.push_back(*part);
            break;
        case tag("TERM"): case tag("tEXt"): case tag("zTXt"): case tag("iTXt"): case tag("tIME"):
            break;
        default: return false;
        }
    }
    return false;
}

class MngAnimation final : public AnimationDecoder {
public:
    bool parse();
    bool setOutputSize(unsigned w, unsigned h) override {
        request.maxWidth = w;
        request.maxHeight = h;
        request.exactPreviewSize = true;
        canvas = {};
        index = 0;
        return w && h && w <= width && h <= height;
    }
    AnimationFrame next(bool copyPixels) override;
    Bytes data;
    std::vector<std::uint8_t> owned;
    DecodeRequest request;

private:
    struct Frame { size_t start, end; unsigned delay; bool clear, png; std::vector<PngChunk> shared; };
    std::vector<Frame> frames;
    PixelBuffer canvas;
    unsigned index{};
};

bool MngAnimation::parse() {
    const Bytes bytes{data};
    if (bytes.size() < mngSignature.size() || !std::ranges::equal(bytes.first(mngSignature.size()), mngSignature)) return false;
    size_t offset = mngSignature.size();
    const auto header = nextChunk(bytes, offset);
    if (!header || header->type != tag("MHDR") || header->data.size() != 28 || !header->crcValid()) return false;
    width = bigEndian(header->data.data());
    height = bigEndian(header->data.data() + 4);
    const unsigned ticksPerSecond = bigEndian(header->data.data() + 8);
    if (!width || !height || !ticksPerSecond || static_cast<std::uint64_t>(width) * height > animationPixelLimit) return false;
    unsigned mode = 1, defaultDelay = 1, delay = 1;
    bool layerInSubframe = false;
    std::vector<PngChunk> shared;
    while (offset < bytes.size()) {
        const auto start = offset;
        const auto part = nextChunk(bytes, offset);
        if (!part || !part->crcValid()) return false;
        switch (part->type) {
        case tag("MEND"):
            frameCount = static_cast<unsigned>(frames.size());
            return frameCount >= 2 && part->data.empty() && offset == bytes.size();
        case tag("TERM"): case tag("tEXt"): case tag("zTXt"): case tag("iTXt"): case tag("tIME"):
            break;
        case tag("cHRM"): case tag("gAMA"): case tag("iCCP"): case tag("sRGB"):
            std::erase_if(shared, [&](const PngChunk& chunk) { return chunk.type == part->type; });
            if (!part->data.empty()) shared.push_back(*part);
            break;
        case tag("FRAM"): {
            layerInSubframe = false;
            delay = defaultDelay;
            const auto fields = part->data;
            if (fields.empty()) break;
            if (fields[0] > 4) return false;
            if (fields[0]) mode = fields[0];
            const auto terminator = std::find(fields.begin() + 1, fields.end(), 0);
            if (terminator == fields.end() || terminator + 1 == fields.end()) break;
            const auto options = fields.subspan(static_cast<size_t>(terminator - fields.begin()) + 1);
            if (options.size() < 4 || options[0] > 2 || options[1] || options[2] || options[3]) return false;
            if (options[0]) {
                if (options.size() != 8) return false;
                delay = bigEndian(options.data() + 4);
                if (options[0] == 2) defaultDelay = delay;
            } else if (options.size() != 4) return false;
            break;
        }
        case tag("IHDR"): case tag("JHDR"): {
            if ((layerInSubframe && (mode == 2 || mode == 4)) || frames.size() >= 65536 ||
                part->data.size() < 8 || bigEndian(part->data.data()) != width ||
                bigEndian(part->data.data() + 4) != height || !delay) return false;
            const bool png = part->type == tag("IHDR");
            bool ended = false;
            while (offset < bytes.size()) {
                const auto chunk = nextChunk(bytes, offset);
                if (!chunk || !chunk->crcValid()) return false;
                if (chunk->type == tag("IEND")) { ended = chunk->data.empty(); break; }
            }
            if (!ended) return false;
            const auto ms = static_cast<unsigned>(std::clamp<std::uint64_t>(
                (1000ull * delay + ticksPerSecond / 2) / ticksPerSecond, 1, 600000));
            frames.push_back({start, offset, ms, mode >= 3, png, shared});
            layerInSubframe = true;
            if (mode == 1 || mode == 3) delay = defaultDelay;
            break;
        }
        default: return false;
        }
    }
    return false;
}

AnimationFrame MngAnimation::next(bool copyPixels) {
    if (index == frameCount) {
        index = 0;
        canvas = {};
    }
    const auto& frame = frames[index++];
    const auto bytes = Bytes{data}.subspan(frame.start, frame.end - frame.start);
    Image layer;
    if (frame.png) {
        size_t offset = 0;
        const auto header = nextChunk(bytes, offset);
        if (!header) return {};
        std::vector<std::uint8_t> png(signature.begin(), signature.end());
        png.insert(png.end(), header->whole.begin(), header->whole.end());
        for (const auto& shared : frame.shared) {
            size_t local = offset;
            bool overridden = false;
            while (auto chunk = nextChunk(bytes, local)) {
                if (chunk->type == shared.type) { overridden = true; break; }
            }
            if (!overridden) png.insert(png.end(), shared.whole.begin(), shared.whole.end());
        }
        png.insert(png.end(), bytes.begin() + offset, bytes.end());
        if (!readEmbeddedPng(png, request, layer)) return {};
    } else if (!readJngImage(bytes, request, layer)) {
        return {};
    }
    if (canvas.bgra.empty() || frame.clear) canvas = std::move(layer.preview);
    else {
        if (canvas.width != layer.preview.width || canvas.height != layer.preview.height) return {};
        blendAnimationRow(canvas.bgra.data(), layer.preview.bgra.data(), canvas.width * canvas.height);
    }
    return {copyPixels ? canvas : PixelBuffer{}, frame.delay, true, layer.colorManaged, 0, layer.hasEmbeddedIcc};
}

} // namespace

std::unique_ptr<AnimationDecoder> openMngAnimation(const AnimationRequest& request) {
    if (!request.fileBytes || request.fileBytes > networkFileLimit) return {};
    auto decoder = std::make_unique<MngAnimation>();
    decoder->owned = readAnimationFile(request.path, request.fileBytes);
    decoder->data = decoder->owned;
    decoder->request = {request.path, request.width, request.height};
    decoder->request.autoExif = false;
    decoder->request.embeddedIcc = request.embeddedIcc;
    if (!decoder->parse()) return {};
    return decoder;
}

bool readNetworkPreview(Bytes bytes, bool mng, const DecodeRequest& request, Image& image) {
    const auto& magic = mng ? mngSignature : jngSignature;
    if (bytes.size() < magic.size() || bytes.size() > networkFileLimit ||
        !std::ranges::equal(bytes.first(magic.size()), magic)) return false;
    if (!mng) return readJngImage(bytes.subspan(magic.size()), request, image);
    MngAnimation decoder;
    decoder.data = bytes;
    decoder.request = request;
    decoder.request.autoExif = decoder.request.advancedColor = false;
    if (decoder.parse() && readAnimationPreview(decoder, AnimationFormat::Mng, request, image)) return true;
    return readMngFirstImage(bytes.subspan(magic.size()), request, image);
}

} // namespace ippview
