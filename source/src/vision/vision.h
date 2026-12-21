#pragma once
#include "image.h"
#include "view.h"
#include <atomic>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace ippview {

struct VisionItem {
    std::wstring text;
    Rect source;
    bool newLine{};
};
struct VisionRequest {
    std::shared_ptr<const PixelBuffer> preview;
    std::optional<RegionRequest> region;
    ImageRegion area;
    unsigned width{}, height{};
    View orientation;
    bool ocr{}, manual{};
    ArchiveImage archive;
    std::uint64_t generation{};
    std::optional<size_t> chapterPage;
    std::filesystem::path external;
};
struct VisionResult {
    std::vector<VisionItem> items;
    std::wstring error;
};
VisionResult recognizeImage(const VisionRequest& request, const std::atomic<std::uint64_t>& latest);
std::wstring visionText(std::span<const VisionItem> words);

bool localOcrAvailable(const std::filesystem::path& exe);
} // namespace ippview
