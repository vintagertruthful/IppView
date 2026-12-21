#include "animation.h"
#include "linear_color.h"
#include "png_chunks.h"

#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <array>
#include <cstring>
#include <fstream>
#include <optional>

namespace ippview {
namespace {

using Microsoft::WRL::ComPtr;
using namespace png_chunks;

bool sharedChunk(std::uint32_t type) {
    switch (type) {
    case tag("PLTE"): case tag("tRNS"): case tag("cHRM"): case tag("gAMA"):
    case tag("iCCP"): case tag("sRGB"): case tag("sBIT"): case tag("cICP"): return true;
    default: return false;
    }
}

struct Frame {
    ImageRegion region;
    unsigned delay{}, dispose{};
    bool over{}, usesIdat{};
    size_t begin{}, end{};
};

class ApngDecoder final : public AnimationDecoder {
public:
    bool open(const std::filesystem::path& path, std::uintmax_t fileBytes, bool embeddedIcc, bool advancedColor);
    bool setOutputSize(unsigned w, unsigned h) override;
    AnimationFrame next(bool copyPixels) override;
private:
    bool parse();
    bool readFrame(const Frame& frame, ImageRegion scaled, PixelBuffer& patch, bool& colorManaged,
                   bool& hasEmbeddedIcc, bool& toneMapped);
    void composeLinear(const Frame& frame, ImageRegion area, const LinearPixels* patch);
    ImageRegion scaledRegion(ImageRegion region) const;
    std::uint8_t* row(ImageRegion region, unsigned y) {
        return canvas_.bgra.data() + (static_cast<size_t>(region.y + y) * canvas_.width + region.x) * 4;
    }
    std::vector<std::uint8_t> file_, reconstructed_, restore_;
    std::vector<Bytes> shared_;
    std::vector<Frame> frames_;
    std::array<std::uint8_t, 13> header_{};
    ComPtr<IWICImagingFactory> factory_;
    PixelBuffer canvas_;
    LinearPixels linearCanvas_;
    std::vector<std::uint16_t> linearRestore_;
    unsigned plays_{}, index_{};
    bool embeddedIcc_{true};
    bool advancedColor_{}, cicp_{};
};

bool ApngDecoder::open(const std::filesystem::path& path, std::uintmax_t fileBytes, bool embeddedIcc, bool advancedColor) {
    embeddedIcc_ = embeddedIcc;
    advancedColor_ = advancedColor;
    file_ = readAnimationFile(path, fileBytes);
    if (file_.size() < signature.size() || !std::ranges::equal(Bytes(file_).first(signature.size()), signature) ||
        !parse()) return false;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory_)));
}

bool ApngDecoder::parse() {
    const Bytes bytes(file_);
    size_t offset = signature.size();
    const auto header = nextChunk(bytes, offset);
    if (!header || header->type != tag("IHDR") || header->data.size() != header_.size() || !header->crcValid()) return false;
    std::ranges::copy(header->data, header_.begin());
    width = bigEndian(header_.data());
    height = bigEndian(header_.data() + 4);
    if (!width || !height || static_cast<std::uint64_t>(width) * height > animationPixelLimit) return false;

    bool seenIdat = false;
    std::uint32_t sequence{};
    while (offset < bytes.size()) {
        const auto start = offset;
        const auto chunk = nextChunk(bytes, offset);
        if (!chunk) return false;
        const auto type = chunk->type;
        const auto* p = chunk->data.data();
        if (type == tag("acTL")) {
            if (frameCount || seenIdat || chunk->data.size() != 8 || !chunk->crcValid()) return false;
            frameCount = bigEndian(p);
            plays_ = bigEndian(p + 4);
            if (!frameCount || frameCount > 65536) return false;
        } else if (type == tag("fcTL")) {
            if (!frameCount || frames_.size() == frameCount || chunk->data.size() != 26 ||
                !chunk->crcValid() || bigEndian(p) != sequence++ ||
                (!frames_.empty() && !frames_.back().end)) return false;
            const ImageRegion area{bigEndian(p + 12), bigEndian(p + 16), bigEndian(p + 4), bigEndian(p + 8)};
            if (!area.width || !area.height || area.x >= width || area.y >= height ||
                area.width > width - area.x || area.height > height - area.y || p[24] > 2 || p[25] > 1) return false;
            if (!seenIdat && (area.x || area.y || area.width != width || area.height != height)) return false;
            const auto denominator = shortEndian(p + 22);
            const auto divisor = denominator ? denominator : 100;
            const unsigned delay = (shortEndian(p + 20) * 1000 + divisor / 2) / divisor;
            frames_.push_back({area, std::max(20u, delay), p[24], p[25] == 1, !seenIdat});
        } else if (type == tag("IDAT") || type == tag("fdAT")) {
            if (type == tag("fdAT") && (!seenIdat || frames_.empty() || chunk->data.size() < 4 ||
                                        bigEndian(p) != sequence++)) return false;
            if (!frames_.empty()) {
                auto& frame = frames_.back();
                if (frame.usesIdat != (type == tag("IDAT"))) return false;
                if (!frame.end) frame.begin = start;
                frame.end = offset;
            }
            if (type == tag("IDAT")) seenIdat = true;
        } else if (type == tag("IEND")) {
            return seenIdat && frameCount && frames_.size() == frameCount && frames_.back().end &&
                   chunk->data.empty() && chunk->crcValid();
        } else if (!seenIdat && sharedChunk(type)) {
            if (std::ranges::any_of(shared_, [type](Bytes saved) { return bigEndian(saved.data() + 4) == type; }))
                return false;
            shared_.push_back(chunk->whole);
            if (type == tag("cICP") && chunk->data.size() == 4 && chunk->crcValid())
                cicp_ = !(p[0] == 1 && p[1] == 13);
        } else if ((type & 0x20000000u) == 0) {
            return false;
        }
    }
    return false;
}

bool ApngDecoder::setOutputSize(unsigned w, unsigned h) {
    const auto bytes = static_cast<std::uint64_t>(w) * h * 4;
    if (!bytes || bytes > previewByteLimit || w > width || h > height) return false;
    canvas_ = {w, h, std::vector<std::uint8_t>(static_cast<size_t>(bytes))};
    linearCanvas_ = {};
    linearRestore_.clear();
    return true;
}

ImageRegion ApngDecoder::scaledRegion(ImageRegion region) const {
    const auto edge = [](unsigned v, unsigned size, unsigned source) {
        return static_cast<unsigned>((static_cast<std::uint64_t>(v) * size + source / 2) / source);
    };
    const auto left = edge(region.x, canvas_.width, width);
    const auto top = edge(region.y, canvas_.height, height);
    return {left, top, edge(region.x + region.width, canvas_.width, width) - left,
                       edge(region.y + region.height, canvas_.height, height) - top};
}

bool ApngDecoder::readFrame(const Frame& frame, ImageRegion scaled, PixelBuffer& patch, bool& colorManaged,
                            bool& hasEmbeddedIcc, bool& toneMapped) {
    reconstructed_.assign(signature.begin(), signature.end());
    auto header = header_;
    writeWord(header.data(), frame.region.width);
    writeWord(header.data() + 4, frame.region.height);
    appendChunk(reconstructed_, tag("IHDR"), header);
    for (const auto chunk : shared_) reconstructed_.insert(reconstructed_.end(), chunk.begin(), chunk.end());
    size_t offset = frame.begin;
    while (offset < frame.end) {
        const auto chunk = nextChunk(Bytes(file_).first(frame.end), offset);
        if (!chunk) return false;
        if (chunk->type == tag("IDAT")) {
            if (!chunk->crcValid()) return false;
            reconstructed_.insert(reconstructed_.end(), chunk->whole.begin(), chunk->whole.end());
        } else if (chunk->type == tag("fdAT")) {
            if (!chunk->crcValid()) return false;
            appendChunk(reconstructed_, tag("IDAT"), chunk->data.subspan(4));
        }
    }
    appendChunk(reconstructed_, tag("IEND"), {});
    if (embeddedIcc_ && cicp_ && readPngColorFrame(reconstructed_, frame.region.width, frame.region.height,
                                                 scaled.width, scaled.height, advancedColor_, patch, toneMapped)) {
        colorManaged = true;
        hasEmbeddedIcc = std::ranges::any_of(shared_, [](Bytes item) { return bigEndian(item.data() + 4) == tag("iCCP"); });
        return true;
    }
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reconstructed_.data(), static_cast<UINT>(reconstructed_.size())));
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> decoded;
    return stream && SUCCEEDED(factory_->CreateDecoderFromStream(stream.Get(), nullptr,
               WICDecodeMetadataCacheOnDemand, &decoder)) && SUCCEEDED(decoder->GetFrame(0, &decoded)) &&
           readAnimationPixels(factory_.Get(), decoded.Get(), scaled.width, scaled.height, patch, colorManaged,
                               embeddedIcc_, hasEmbeddedIcc) &&
           patch.width == scaled.width && patch.height == scaled.height;
}

void ApngDecoder::composeLinear(const Frame& frame, ImageRegion area, const LinearPixels* patch) {
    if (!index_) linearCanvas_ = {};
    if (area.width && area.height && !patch) {
        linearCanvas_ = {};
        return;
    }
    if (!index_ && patch) {
        linearCanvas_.width = canvas_.width;
        linearCanvas_.height = canvas_.height;
        linearCanvas_.hdr = patch->hdr;
        linearCanvas_.rgba.resize(static_cast<size_t>(canvas_.width) * canvas_.height * 4);
    }
    if (linearCanvas_.rgba.empty()) return;
    const auto output = [&](ImageRegion region, unsigned y) {
        return linearCanvas_.rgba.data() + (static_cast<size_t>(region.y + y) * canvas_.width + region.x) * 4;
    };
    if (index_) {
        const auto& previous = frames_[index_ - 1];
        const auto old = scaledRegion(previous.region);
        const size_t stride = static_cast<size_t>(old.width) * 4;
        if (stride && previous.dispose) {
            for (unsigned y = 0; y < old.height; ++y) {
                if (previous.dispose == 1) std::fill_n(output(old, y), stride, 0);
                else std::copy_n(linearRestore_.data() + y * stride, stride, output(old, y));
            }
        }
    }
    if (!patch) return;
    linearCanvas_.peakNits = std::max(linearCanvas_.peakNits, patch->peakNits);
    const size_t stride = static_cast<size_t>(area.width) * 4;
    if (frame.dispose == 2) linearRestore_.resize(stride * area.height);
    for (unsigned y = 0; y < area.height; ++y) {
        auto* dst = output(area, y);
        const auto* src = patch->rgba.data() + y * stride;
        if (frame.dispose == 2) std::copy_n(dst, stride, linearRestore_.data() + y * stride);
        if (!frame.over) {
            std::copy_n(src, stride, dst);
            continue;
        }
        for (unsigned x = 0; x < area.width; ++x, dst += 4, src += 4) {
            const float remaining = 1 - halfToFloat(src[3]);
            for (unsigned c = 0; c < 4; ++c)
                dst[c] = floatToHalf(halfToFloat(src[c]) + halfToFloat(dst[c]) * remaining);
        }
    }
}

AnimationFrame ApngDecoder::next(bool copyPixels) {
    if (index_ == frameCount) {
        if (plays_ && --plays_ == 0) return {};
        index_ = 0;
    }
    const auto& frame = frames_[index_];
    const auto area = scaledRegion(frame.region);
    PixelBuffer patch;
    bool colorManaged{}, hasEmbeddedIcc{}, toneMapped{};
    if (area.width && area.height && !readFrame(frame, area, patch, colorManaged, hasEmbeddedIcc, toneMapped)) return {};

    if (!index_) {
        std::ranges::fill(canvas_.bgra, std::uint8_t{});
    } else {
        const auto& previous = frames_[index_ - 1];
        const auto old = scaledRegion(previous.region);
        const size_t stride = static_cast<size_t>(old.width) * 4;
        if (stride && previous.dispose) {
            for (unsigned y = 0; y < old.height; ++y) {
                if (previous.dispose == 1) std::memset(row(old, y), 0, stride);
                else std::memcpy(row(old, y), restore_.data() + y * stride, stride);
            }
        }
    }
    if (area.width && area.height) {
        const size_t stride = static_cast<size_t>(area.width) * 4;
        if (frame.dispose == 2) restore_.resize(stride * area.height);
        for (unsigned y = 0; y < area.height; ++y) {
            auto* dst = row(area, y);
            const auto* src = patch.bgra.data() + y * stride;
            if (frame.dispose == 2) std::memcpy(restore_.data() + y * stride, dst, stride);
            if (frame.over) blendAnimationRow(dst, src, area.width);
            else std::memcpy(dst, src, stride);
        }
    }
    AnimationFrame result{copyPixels ? canvas_ : PixelBuffer{}, frame.delay, true, colorManaged, 0, hasEmbeddedIcc,
                          toneMapped};
    if (advancedColor_ && cicp_) {
        try {
            composeLinear(frame, area, patch.linear.get());
            if (copyPixels && !linearCanvas_.rgba.empty())
                result.pixels.linear = std::make_shared<LinearPixels>(linearCanvas_);
        } catch (const std::bad_alloc&) {
            linearCanvas_ = {};
        }
    }
    ++index_;
    return result;
}
} // namespace

bool hasApngControl(const std::filesystem::path& path, unsigned* orientation) {
    std::ifstream file(path, std::ios::binary);
    std::array<std::uint8_t, 8> header{};
    if (!file.read(reinterpret_cast<char*>(header.data()), header.size()) || header != signature) return false;
    while (file.read(reinterpret_cast<char*>(header.data()), header.size())) {
        const auto type = bigEndian(header.data() + 4);
        if (type == tag("acTL")) return bigEndian(header.data()) == 8;
        if (type == tag("IDAT") || type == tag("IEND")) return false;
        const auto length = bigEndian(header.data());
        // Reuse the layout scan for orientation. A bad eXIf must not rotate the page.
        if (orientation && type == tag("eXIf") && length <= 1024 * 1024) {
            std::vector<std::uint8_t> chunk(length + 8);
            writeWord(chunk.data(), type);
            if (!file.read(reinterpret_cast<char*>(chunk.data() + 4), length + 4)) return false;
            if (crc32(Bytes(chunk).first(length + 4)) == bigEndian(chunk.data() + length + 4))
                *orientation = readExifOrientation(Bytes(chunk).subspan(4, length));
        } else file.seekg(static_cast<std::streamoff>(length) + 4, std::ios::cur);
    }
    return false;
}

std::unique_ptr<AnimationDecoder> openApngAnimation(const std::filesystem::path& path, std::uintmax_t fileBytes,
                                                    bool embeddedIcc, bool advancedColor) {
    auto result = std::make_unique<ApngDecoder>();
    if (!result->open(path, fileBytes, embeddedIcc, advancedColor)) return {};
    return result;
}
} // namespace ippview
