#include "vision.h"
#include "win_handle.h"
#include "image_actions.h"
#include "local_ocr.h"

#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>

#ifdef IPPVIEW_ZXING
#include <Barcode.h>
#include <ReadBarcode.h>
#include <ReaderOptions.h>
#endif

namespace ippview {
namespace {
struct Recognition {
    const std::atomic<std::uint64_t>& latest;
    const VisionRequest& request;
    Point wanted, oriented;
    std::vector<VisionItem> items;
    bool stopped() const { return latest.load(std::memory_order_relaxed) != request.generation; }
    Rect source(Rect local) const {
        const auto& view = request.orientation;
        local = orientRect(view.mirror(local, oriented), oriented, -view.turns);
        const auto& area = request.area;
        const float sx = area.width / wanted.x, sy = area.height / wanted.y;
        return {area.x + local.left * sx, area.y + local.top * sy,
                area.x + local.right * sx, area.y + local.bottom * sy};
    }
};

std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (!size) return {};
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

VisionResult words(const VisionRequest& request, Recognition& run, const PixelBuffer& pixels) {
    const OcrTask task{request, run.latest};
    switch (task.run(pixels, run.items)) {
    case OcrStatus::Unavailable:
        return {{}, L"OCR 程序不可用。请在「设置 → 高级与扩展」重新选择。"};
    case OcrStatus::Untrusted:
        return {{}, L"OCR 版本校验失败，请重新选择已验证的程序。"};
    case OcrStatus::RequiresUpgrade:
        return {{}, L"该语言需要 IppOCR v0.2.0。请升级组件或选择自动。"};
    case OcrStatus::LanguageMissing:
        return {{}, L"未安装所选语言。请重新选择 IppOCR 便携包补装。"};
    case OcrStatus::Invalid:
        return {{}, L"OCR 识别失败。请检查模型文件和运行库。"};
    case OcrStatus::Cancelled:
        return {};
    case OcrStatus::Success:
        break;
    }
    // Decide in reading coordinates, before mapping rotated or mirrored boxes back to the image.
    markOcrContinuations(run.items);
    for (auto& item : run.items) item.source = run.source(item.source);
    if (run.stopped()) return {};
    return {std::move(run.items), {}};
}

PixelBuffer visionPixels(const VisionRequest& request, unsigned width, unsigned height,
                         const std::atomic<std::uint64_t>& latest, std::wstring& error) {
    const auto& area = request.area;
    const auto stopped = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    if (!area.width || !area.height || !request.width || !request.height || stopped()) return {};
    PixelBuffer pixels;
    if (request.region) {
        auto region = *request.region;
        region.region = area;
        region.outputWidth = width;
        region.outputHeight = height;
        region.generation = request.generation;
        if (request.archive) {
            auto original = readArchiveImage(request.archive, latest, request.generation);
            if (!original.data) {
                if (!stopped()) error = archiveStatusMessage(original.status);
                return {};
            }
            region.fileBytes = original.data->size();
            region.archiveData = std::move(original.data);
        }
        pixels = readImageRegion(region, latest).pixels;
    }
    if (stopped()) return {};
    if (pixels.bgra.empty()) {
        if (!request.preview || request.preview->bgra.empty()) return {};
        const auto& input = *request.preview;
        const auto sx = [&](unsigned x) {
            return std::min(input.width - 1, static_cast<unsigned>(
                (area.x + static_cast<std::uint64_t>(x) * area.width / width) * input.width / request.width));
        };
        const auto sy = [&](unsigned y) {
            return std::min(input.height - 1, static_cast<unsigned>(
                (area.y + static_cast<std::uint64_t>(y) * area.height / height) * input.height / request.height));
        };
        pixels = {width, height, {}};
        pixels.bgra.resize(static_cast<size_t>(width) * height * 4);
        for (unsigned y = 0; y < height; ++y) {
            if (stopped()) return {};
            const auto row = static_cast<size_t>(sy(y)) * input.width;
            for (unsigned x = 0; x < width; ++x)
                std::copy_n(input.bgra.data() + 4 * (row + sx(x)), 4, pixels.bgra.data() + (static_cast<size_t>(y) * width + x) * 4);
        }
    }
    if (request.orientation.turns || request.orientation.flipX || request.orientation.flipY)
        pixels = orientPixels(pixels, request.orientation);
    return pixels;
}

bool cjk(wchar_t c) {
    return (c >= 0x2e80 && c <= 0x9fff) || (c >= 0xac00 && c <= 0xd7af) ||
           (c >= 0xff01 && c <= 0xff60);
}

bool sameTextBlock(const VisionItem& previous, const VisionItem& current) {
    const auto& a = previous.source;
    const auto& b = current.source;
    const float h = std::min(a.height(), b.height());
    // Reject same-row cells, paragraph gaps, changes in type size and column jumps.
    if (h <= 0 || std::max(a.height(), b.height()) > 1.5f * h ||
        b.top - a.bottom > .85f * h || b.top - a.top < .5f * h ||
        std::min(a.right, b.right) <= std::max(a.left, b.left)) return false;
    // Allow a first-line indent to end, but keep the start of the next paragraph.
    if (b.left - a.left > h || a.left - b.left > 2.5f * h) return false;
    const std::wstring_view text = current.text;
    if (text.empty() || previous.text.empty() || previous.text.find(L'\t') != text.npos || text.find(L'\t') != text.npos)
        return false;
    if (text.starts_with(L"•") || text.starts_with(L"- ") || text.starts_with(L"* ")) return false;
    const auto n = text.find_first_not_of(L"0123456789");
    if (n > 0 && n < text.size() && (text[n] == L'、' || text[n] == L')' || text.substr(n, 2) == L". ")) return false;
    return a.width() >= .65f * b.width() || std::wstring_view(L"。？！.!?").find(previous.text.back()) == std::wstring_view::npos;
}

bool joinWithSpace(wchar_t left, wchar_t right) {
    // Chinese, Japanese and Thai normally have no word spaces. Korean uses them.
    const auto continuous = [](wchar_t c) {
        return (cjk(c) && !(c >= 0xac00 && c <= 0xd7af)) || (c >= 0x0e00 && c <= 0x0e7f) ||
               (c >= 0xf900 && c <= 0xfaff);
    };
    return !continuous(left) && !continuous(right) &&
           std::wstring_view(L" \r\n([{-/“‘").find(left) == std::wstring_view::npos &&
           std::wstring_view(L" \r\n.,;:!?)]}/”’").find(right) == std::wstring_view::npos;
}
} // namespace

VisionResult recognizeImage(const VisionRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto& area = request.area;
    if (!area.width || !area.height || !request.width || !request.height) return {};
    const double edge = request.ocr ? 16384 : request.manual ? 4096 : 1400;
    const double pixelLimit = request.ocr ? 16'777'216.0 : request.manual ? 8'388'608.0 : 3'600'000.0;
    const auto scale = std::min({1.0, edge / area.width, edge / area.height,
        std::sqrt(pixelLimit / area.width / area.height)});
    const unsigned width = std::max(1u, static_cast<unsigned>(area.width * scale));
    const unsigned height = std::max(1u, static_cast<unsigned>(area.height * scale));
    Recognition run{latest, request, {static_cast<float>(width), static_cast<float>(height)},
                    request.orientation.orientedSize({static_cast<float>(width), static_cast<float>(height)})};
    if (run.stopped()) return {};
    std::wstring error;
    const auto pixels = visionPixels(request, width, height, latest, error);
    if (pixels.bgra.empty() || run.stopped()) return {{}, std::move(error)};
    run.oriented = {static_cast<float>(pixels.width), static_cast<float>(pixels.height)};
    run.wanted = request.orientation.orientedSize(run.oriented);
    if (request.ocr) return words(request, run, pixels);
#ifdef IPPVIEW_ZXING
    std::vector<std::uint8_t> gray(static_cast<size_t>(pixels.width) * pixels.height);
    for (size_t i = 0; i < gray.size(); ++i) {
        const auto* p = pixels.bgra.data() + i * 4;
        gray[i] = static_cast<std::uint8_t>(std::min(255, (29 * p[0] + 150 * p[1] + 77 * p[2]) / 256 + 255 - p[3]));
    }
    if (run.stopped()) return {};
    const auto options = ZXing::ReaderOptions().setFormats(ZXing::BarcodeFormat::QRCode)
        .setTryHarder(request.manual).setTryInvert(true).setMaxNumberOfSymbols(12);
    const ZXing::ImageView input(gray.data(), static_cast<int>(pixels.width),
                                  static_cast<int>(pixels.height), ZXing::ImageFormat::Lum);
    for (const auto& code : ZXing::ReadBarcodes(input, options)) {
        if (run.stopped()) return {};
        if (!code.isValid()) continue;
        auto text = wide(code.text());
        if (text.empty() || text.size() > 8192) continue;
        Rect box{run.oriented.x, run.oriented.y, 0, 0};
        for (const auto point : code.position()) {
            box.left = std::min(box.left, static_cast<float>(point.x));
            box.top = std::min(box.top, static_cast<float>(point.y));
            box.right = std::max(box.right, static_cast<float>(point.x));
            box.bottom = std::max(box.bottom, static_cast<float>(point.y));
        }
        run.items.push_back({std::move(text), run.source(box)});
    }
    return {std::move(run.items), {}};
#else
    return {{}, L"此构建未包含二维码组件。"};
#endif
}

void markOcrContinuations(std::span<VisionItem> lines) {
    for (size_t i = 0; i < lines.size(); ++i)
        lines[i].continuesPrevious = i && lines[i].newLine && sameTextBlock(lines[i - 1], lines[i]);
}

std::wstring visionText(std::span<const VisionItem> words, bool joinLines) {
    std::wstring result;
    for (const auto& word : words) {
        if (word.text.empty()) continue;
        if (!result.empty()) {
            if (word.newLine && !(joinLines && word.continuesPrevious)) result += L"\r\n";
            else if (word.newLine ? joinWithSpace(result.back(), word.text.front()) :
                     !(cjk(result.back()) && cjk(word.text.front()))) result += L' ';
        }
        result += word.text;
    }
    return result;
}

} // namespace ippview
