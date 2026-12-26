#pragma once
#include "vision.h"

namespace ippview {

enum class OcrStatus { Success, Invalid, Cancelled, Unavailable, Untrusted, RequiresUpgrade, LanguageMissing };

// The request and its cancellation counter outlive this synchronous call.
// Positions returned by the worker are in oriented input pixels.
struct OcrTask {
    const VisionRequest& request;
    const std::atomic<std::uint64_t>& latest;

    bool stopped() const { return latest.load(std::memory_order_relaxed) != request.generation; }
    OcrStatus run(const PixelBuffer& input, std::vector<VisionItem>& items) const;
    OcrStatus readResult(std::span<const std::uint8_t> buffer, unsigned width, unsigned height,
                         std::vector<VisionItem>& items) const;
};

enum class OcrVersion { Invalid, V010, V020, V021 };
// Size is a hint for the setup UI only. Installation always verifies the whole ZIP.
OcrVersion ocrPackageHint(const std::filesystem::path& path);
struct VerifiedOcrZip {
    std::vector<char> bytes;
    OcrVersion version{};
};
VerifiedOcrZip verifiedOcrPackage(const std::filesystem::path& path);
} // namespace ippview
