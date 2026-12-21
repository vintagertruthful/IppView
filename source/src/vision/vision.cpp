#include "vision.h"
#include "win_handle.h"
#include "image_actions.h"
#include "ocr_component_api.h"
#include "local_ocr.h"

#include <windows.h>
#include <bcrypt.h>
#include <cwctype>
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
namespace fs = std::filesystem;
constexpr size_t maxComponent = 32 * 1024 * 1024;
bool trusted(std::span<const char> bytes, std::string_view expected) {
    if (bytes.empty() || bytes.size() > maxComponent || expected.size() != 64) return false;
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
    BCRYPT_HASH_HANDLE hash{};
    std::array<unsigned char, 32> digest{};
    const bool valid = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0 &&
        BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                       static_cast<ULONG>(bytes.size()), 0) >= 0 &&
        BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!valid) return false;
    constexpr std::string_view hex = "0123456789abcdef";
    for (size_t index = 0; index < digest.size(); ++index)
        if (expected[index * 2] != hex[digest[index] >> 4] ||
            expected[index * 2 + 1] != hex[digest[index] & 15]) return false;
    return true;
}

WinHandle openComponent(const fs::path& path) {
    return takeHandle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
}
std::vector<char> componentBytes(HANDLE file) {
    LARGE_INTEGER length{};
    if (!file || !GetFileSizeEx(file, &length) ||
        length.QuadPart <= 0 || length.QuadPart > maxComponent) return {};
    std::vector<char> bytes(static_cast<size_t>(length.QuadPart));
    DWORD count{};
    if (!ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
        count != bytes.size()) return {};
    return bytes;
}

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
    const auto emit = [](void* context, const OcrWordView& word) {
        auto& run = *static_cast<Recognition*>(context);
        if (run.stopped() || run.items.size() == 12000) return false;
        auto text = wide(word.text);
        const auto nonspace = [](wchar_t ch) { return ch == L'\t' || !std::iswspace(ch); };
        const auto first = std::ranges::find_if(text, nonspace);
        if (first == text.end()) return true;
        const auto last = std::find_if(text.rbegin(), text.rend(), nonspace).base();
        text = std::wstring(first, last);
        if (!text.empty()) run.items.push_back({std::move(text), run.source({
            static_cast<float>(word.left), static_cast<float>(word.top),
            static_cast<float>(word.right), static_cast<float>(word.bottom)}), word.newLine});
        return true;
    };
    const auto cancel = [](void* context) { return static_cast<Recognition*>(context)->stopped(); };
    if (!localOcrAvailable(request.external)) return {{}, L"OCR 程序不可用。请在「设置 → 高级与扩展」重新选择。"};
    const auto file = openComponent(request.external);
    const auto expected = _wcsicmp(request.external.filename().c_str(), L"IppOCR.exe") == 0 ?
        ippOcrHash : localOcrHash;
    if (!trusted(componentBytes(file.get()), expected)) return {{}, L"OCR 版本校验失败，请重新选择已验证的程序。"};
    const int code = runLocalOcr(request, pixels, &run, emit, cancel);
    if (code == 1) return {{}, L"OCR 识别失败。请检查模型文件和运行库。"};
    if (code == 2 || run.stopped()) return {};
    if (code) return {{}, L"无法识别这张图的文字。"};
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

std::vector<char> verifiedOcrPackage(const std::filesystem::path& path) {
    // v0.1.0 portable release. Extract only from the bytes checked here.
    constexpr auto digest = "1fa02af0a63391facc7ea7f5e0d1291c90606db1b7e156f2293007456761621d";
    const auto file = openComponent(path);
    auto bytes = componentBytes(file.get());
    if (!trusted(bytes, digest)) return {};
    return bytes;
}

std::wstring visionText(std::span<const VisionItem> words) {
    std::wstring result;
    for (const auto& word : words) {
        if (word.text.empty()) continue;
        if (!result.empty()) {
            if (word.newLine) result += L"\r\n";
            else if (!(cjk(result.back()) && cjk(word.text.front()))) result += L' ';
        }
        result += word.text;
    }
    return result;
}

} // namespace ippview
