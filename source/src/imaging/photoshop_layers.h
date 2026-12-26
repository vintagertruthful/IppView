#pragma once

#include "image.h"

namespace ippview {

struct PhotoshopLayerInfo {
    std::wstring name;
    unsigned depth{};
    bool group{}, visible{}, clipped{}, unsupported{};
    unsigned opacity{255};
};

struct PhotoshopLayers {
    unsigned width{}, height{};
    // Top to bottom, with a group immediately before its descendants.
    std::vector<PhotoshopLayerInfo> layers;
    bool canRender{};

    static std::shared_ptr<const PhotoshopLayers> open(const std::filesystem::path& path,
        const std::atomic<std::uint64_t>& latest, std::uint64_t generation);

    // Use zero limits for a native-size export. Pixels are straight BGRA
    // in the document's original RGB space, without an ICC conversion.
    PixelBuffer render(std::span<const std::uint8_t> visible, std::optional<size_t> solo,
        unsigned maxWidth, unsigned maxHeight, const std::atomic<std::uint64_t>& latest,
        std::uint64_t generation) const;

private:
    struct Source;
    std::shared_ptr<const Source> source_;
};

} // namespace ippview
