// Compiled only into the optional layers executable. The viewer uses the same
// parser and compositor, with its stricter all-or-nothing fallback policy.
namespace {
std::wstring layerName(const PsdLayer& layer) {
    Input name{layer.unicodeName};
    const auto count = name.be(4);
    std::wstring result;
    if (count && count <= name.rest.size() / 2) {
        // "luni" stores the number of UTF-16 code units, not bytes.
        for (size_t i = 0; i < count && i < 1024; ++i) {
            const auto unit = static_cast<wchar_t>(name.be(2));
            if (!unit) break;
            result.push_back(unit);
        }
    }
    if (result.empty() && !layer.legacyName.empty()) {
        const auto legacy = text(layer.legacyName);
        wchar_t buffer[256]{};
        const int n = MultiByteToWideChar(CP_ACP, 0, legacy.data(), static_cast<int>(legacy.size()), buffer, 256);
        result.assign(buffer, n);
    }
    for (auto& c : result) if (c < L' ') c = L' ';
    return result;
}

bool supportedPlanes(PsdLayer& layer, size_t& compareBudget, const auto& cancelled) {
    PsdLayer::Planes planes{};
    if (!layer.collectPlanes(planes)) return false;
    for (const auto plane : planes) {
        if (plane.empty()) continue;
        const auto compression = Input{plane}.be(2);
        if (compression > 3) return false;
#ifndef IPPVIEW_STREAM_CODECS
        if (compression >= 2) return false;
#endif
    }
    if (layer.masked && !layer.mask.empty() && planes[0].empty()) return false;
    if (layer.maskFlags == 8) {
        // Photoshop may also store the shape's alpha as a generated vector
        // mask. Only suppress a second application for a byte-identical copy.
        auto mask = planes[0], alpha = planes[1];
        if (mask.size() != alpha.size() || mask.size() > compareBudget) return false;
        compareBudget -= mask.size();
        while (!mask.empty()) {
            const auto n = std::min<size_t>(mask.size(), 65536);
            if (cancelled() || std::memcmp(mask.data(), alpha.data(), n)) return false;
            mask = mask.subspan(n);
            alpha = alpha.subspan(n);
        }
        layer.masked = false;
    }
    return layer.divider || layer.box.empty() || (!planes[2].empty() && !planes[3].empty() && !planes[4].empty());
}
} // namespace

struct PhotoshopLayers::Source {
    PhotoshopFile file; // Owns all document, name and channel spans through the last worker's render.
    PhotoshopDocument doc;
    std::vector<PsdLayer> records;
    struct Range { size_t first, end; };
    std::vector<Range> ranges; // One bottom-up record interval per top-down UI row.
};

std::shared_ptr<const PhotoshopLayers> PhotoshopLayers::open(const std::filesystem::path& path,
        const std::atomic<std::uint64_t>& latest, std::uint64_t generation) {
    const auto cancelled = cancellationCheck(latest, generation);
    auto source = std::make_shared<Source>();
    auto& doc = source->doc;
    if (cancelled() || !doc.parse({source->file.open(path)}, false) || doc.info.layers > 2048) return {};
    auto& records = source->records;
    if (!readLayerRecords(doc, records, cancelled, true)) return {};

    auto result = std::make_shared<PhotoshopLayers>();
    result->width = doc.width;
    result->height = doc.height;
    const bool rgb = doc.info.channels >= 3 && doc.info.bits == 8 && doc.info.mode == 3;
    struct Parent { size_t row; bool needsBackdrop{}; };
    std::vector<Parent> parents;
    size_t compareBudget = webtoonPageByteLimit;
    for (size_t i = records.size(); i-- > 0;) {
        if (cancelled()) return {};
        auto& layer = records[i];
        if (layer.divider == 3) {
            if (parents.empty()) return {};
            const auto parent = parents.back();
            parents.pop_back();
            auto& range = source->ranges[parent.row];
            range.first = i;
            // An isolated group does not see the surrounding backdrop.
            // Flag the combination up front instead of losing the entire preview.
            auto& folder = records[range.end - 1];
            if (parent.needsBackdrop && folder.blend == "pass" && !folder.unsupported) {
                if (folder.masked || folder.opacity != 255)
                    folder.unsupported = result->layers[parent.row].unsupported = true;
                else if (!parents.empty()) parents.back().needsBackdrop = true;
            }
            continue;
        }
        const bool group = layer.divider != 0;
        const bool hasClips = i + 1 < records.size() && records[i + 1].clipped && !records[i + 1].divider;
        const bool orphan = layer.clipped && (group || !i || records[i - 1].divider == 3);
        layer.unsupported = layer.unsupported || !rgb || orphan || !supportedPlanes(layer, compareBudget, cancelled) ||
            (hasClips && (!layer.blendClips || layer.blend == "pass"));
        if (!parents.empty() && !layer.unsupported && layer.blend != "pass" && layer.blend != "norm")
            parents.back().needsBackdrop = true;
        const unsigned depth = static_cast<unsigned>(parents.size());
        if (group) {
            if (depth >= 64) return {};
            parents.push_back({result->layers.size()});
        } else if (!layer.unsupported) result->canRender = true;
        result->layers.push_back({layerName(layer), depth, group, !layer.hidden, layer.clipped,
                                  layer.unsupported, layer.opacity});
        source->ranges.push_back({i, i + 1});
        // Leave disabled clips in a valid chain so later clips still use the same base.
        if (orphan) layer.clipped = false;
    }
    if (!parents.empty() || cancelled()) return {};
    result->source_ = std::move(source);
    return result;
}

PixelBuffer PhotoshopLayers::render(std::span<const std::uint8_t> visible, std::optional<size_t> solo,
        unsigned maxWidth, unsigned maxHeight, const std::atomic<std::uint64_t>& latest,
        std::uint64_t generation) const {
    const auto cancelled = cancellationCheck(latest, generation);
    if (!canRender || !source_ || cancelled() || visible.size() != layers.size() ||
        (solo && (*solo >= layers.size() || layers[*solo].unsupported)) || (maxWidth == 0) != (maxHeight == 0))
        return {};
    unsigned w = width, h = height;
    if (maxWidth) {
        const double scale = std::min({1.0, double(maxWidth) / width, double(maxHeight) / height,
            std::sqrt(double(previewByteLimit / 4) / width / height)});
        w = std::max(1u, static_cast<unsigned>(width * scale));
        h = std::max(1u, static_cast<unsigned>(height * scale));
    }
    if (std::uint64_t{w} * h > compatiblePixelLimit) return {};

    // A solo group keeps its own mask and the visibility of its descendants.
    // A solo leaf is independent of hidden parents and of its clipping base.
    const auto& records = source_->records;
    const auto range = solo ? source_->ranges[*solo] : Source::Range{0, records.size()};
    std::vector<PsdLayer> selected(records.begin() + range.first, records.begin() + range.end);
    size_t row = solo.value_or(0);
    for (auto& layer : std::views::reverse(selected)) {
        if (layer.divider == 3) continue;
        const bool isolated = solo && *solo == row;
        layer.visible = (isolated || visible[row]) && layer.opacity != 0 && !layer.unsupported;
        if (isolated) layer.clipped = false;
        ++row;
    }
    CompatiblePixels pixels;
    if (!composeLayers(source_->doc, selected, {0, 0, width, height}, w, h, maxWidth != 0, pixels, cancelled))
        return {};
    return {pixels.w, pixels.h, std::move(pixels.bgra), {}, PixelAlpha::Straight};
}
