#include "webtoon.h"
#include <cmath>

#include <numeric>
#include <ranges>
#include <unordered_map>

namespace ippview {

namespace {
constexpr std::uint64_t textureBudget = 64ull * 1024 * 1024;
constexpr unsigned tileByteLimit = 6 * 1024 * 1024;

bool currentPage(const RegionRequest& source, const ArchiveImage& archive) {
    if (archive) return archiveUnchanged(*archive.archive);
    std::error_code error;
    return std::filesystem::file_size(source.path, error) == source.fileBytes && !error &&
           std::filesystem::last_write_time(source.path, error) == source.modified && !error;
}
} // namespace

struct Webtoon::Chapter {
    std::atomic<std::uint64_t> total{}, inspected{}, verified{}, decoded{}, reused{}, limited{}, damaged{};
    std::atomic<std::uint64_t> headerMs{}, verifyMs{};
    std::atomic<ArchiveStatus> status{ArchiveStatus::Ok};
    // UI thread only. Tile requests exclude the initial page qualification.
    std::uint64_t tileRequests{}, tileReuses{}, tileEvictions{}, tileMissFrames{}, tilePeakBytes{};
    HWND window{};
    UINT message{};

    // Owned first by measure(), then by the single pixel worker. Only counters cross to the UI.
    ArchiveImage member;
    std::shared_ptr<const ArchiveData> bytes;
    RegionRequest header;
    struct Raster {
        size_t page;
        std::shared_ptr<const PixelBuffer> pixels;
    };
    std::vector<Raster> rasters;
};

WebtoonProgress Webtoon::progress() const {
    if (!chapter_) return {};
    const auto& c = *chapter_;
    return {c.total.load(), c.inspected.load(), c.verified.load(), c.decoded.load(), c.reused.load(),
            c.limited.load(), c.damaged.load(), c.headerMs.load(), c.verifyMs.load(), c.status.load(),
            c.tileRequests, c.tileReuses, c.tileEvictions, c.tileMissFrames, c.tilePeakBytes};
}

Webtoon::Webtoon(HWND window, UINT layoutReady, UINT pixelsReady)
    : layouts_(window, layoutReady, measure), pixels_(window, pixelsReady,
        [](const TileRequest& request, const std::atomic<std::uint64_t>& latest) {
            if (!request.revalidate) return decodeTile(request, latest);
            // Returning to a previously evicted region must still check its source off the UI thread.
            const bool unchanged = currentPage(request.source, request.archive);
            if (!unchanged && request.archive && latest.load() == request.generation)
                request.chapter->status = ArchiveStatus::Changed;
            return TileResult{{}, unchanged};
        }),
      window_(window), layoutReady_(layoutReady) {}

void Webtoon::start(std::filesystem::path path, bool autoExif, bool embeddedIcc,
                    const std::vector<std::filesystem::path>& files, ArchiveImage archive) {
    reset();
    active_ = true;
    autoExif_ = autoExif;
    embeddedIcc_ = embeddedIcc;
    chapter_ = std::make_shared<Chapter>();
    chapter_->window = window_;
    chapter_->message = layoutReady_;
    // An empty folder snapshot means the first browser scan is still running.
    if (archive || !files.empty())
        layouts_.submit({std::move(path), autoExif, embeddedIcc, 0, std::move(archive), files, chapter_});
}

void Webtoon::reset() {
    layouts_.cancel();
    pixels_.cancel();
    cache_.clear();
    chapter_.reset();
    plan_.clear();
    pages_.clear();
    order_.clear();
    pending_.reset();
    jumpPage_.reset();
    startIndex_.reset();
    total_ = offset_ = 0;
    horizontal_ = width_ = 0;
    relative_ = false;
    direction_ = 1;
    scrollStep_ = 0;
    active_ = false;
}

std::vector<Webtoon::Page> Webtoon::measure(const LayoutRequest& request, const std::atomic<std::uint64_t>& latest) {
    std::vector<Page> pages;
    auto& c = *request.chapter;
    const auto started = GetTickCount64();
    auto notified = started;
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    const auto notify = [&] {
        const auto now = GetTickCount64();
        if (now - notified < 100 || cancelled()) return;
        notified = now;
        PostMessageW(c.window, c.message, 0, 0);
    };
    if (request.archive) {
        const auto& archive = *request.archive.archive;
        const auto candidate = [](const ArchiveItem& item) { return isWebtoonPath(archiveSaveName(item.name)); };
        c.total = std::ranges::count_if(archive.images, candidate);
        const auto visit = [&](const ArchiveImage& entry, const ArchiveBytes& prefix) {
            if (cancelled() || entry.item().size > archiveEntryLimit) return;
            if (archiveNeedsPassword(prefix.status)) c.status = prefix.status;
            std::optional<RegionRequest> header;
            if (prefix.status == ArchiveStatus::Ok && prefix.data && !prefix.data->empty()) {
                header = inspectWebtoonPage(archive.path, request.autoExif, false, *prefix.data, entry.item().size);
            } else {
                header.emplace();
                header->path = archive.path;
                header->webtoonLimited = prefix.status == ArchiveStatus::TooLarge;
            }
            if (header) {
                header->embeddedIcc = request.embeddedIcc;
                pages.push_back({std::move(*header), 0, entry});
            }
            ++c.inspected;
            notify();
        };
        if (!visitArchivePrefixes(request.archive, latest, request.generation, visit)) {
            if (c.status == ArchiveStatus::Ok)
                c.status = archiveUnchanged(archive) ? ArchiveStatus::Invalid : ArchiveStatus::Changed;
            return {};
        }
        if (c.status != ArchiveStatus::Ok || cancelled()) return {};
        // Some archive readers omit oversized members entirely from the prefix stream.
        auto entry = request.archive;
        for (entry.index = 0; entry.index < archive.images.size(); ++entry.index) {
            if (cancelled()) return {};
            if (entry.item().size <= archiveEntryLimit || !candidate(entry.item())) continue;
            RegionRequest limited;
            limited.path = archive.path;
            limited.webtoonLimited = true;
            pages.push_back({std::move(limited), 0, entry});
            ++c.inspected;
        }
        // Tail metadata can be outside the prefix. Finish the sequential visitor before
        // asking the same reader for a complete member, and recheck animation status.
        for (auto& page : pages) {
            if (cancelled()) return {};
            if (page.source.width || page.source.webtoonLimited || page.source.fileBytes <= archivePrefixLimit) continue;
            auto input = readArchiveImage(page.archive, latest, request.generation);
            if (archiveNeedsPassword(input.status) || input.status == ArchiveStatus::Changed) {
                c.status = input.status;
                return {};
            }
            if (!input.data || input.data->empty()) continue;
            auto header = inspectWebtoonPage(archive.path, request.autoExif, false, *input.data);
            if (header) {
                header->embeddedIcc = request.embeddedIcc;
                page.source = std::move(*header);
                if (page.archive == request.archive && page.source.width) {
                    c.member = page.archive;
                    c.bytes = std::move(input.data);
                }
            } else page.archive = {};
            notify();
        }
        std::erase_if(pages, [](const Page& page) { return !page.archive; });
    } else {
        c.total = std::ranges::count_if(request.files, isWebtoonPath);
        if (c.total < 2) return {};
        for (const auto& path : request.files) {
            if (cancelled()) return {};
            if (!isWebtoonPath(path)) continue;
            auto source = inspectWebtoonPage(path, request.autoExif, request.embeddedIcc);
            if (source) pages.push_back({std::move(*source)});
            ++c.inspected;
            notify();
        }
    }
    const auto headersDone = GetTickCount64();
    c.headerMs = headersDone - started;
    for (auto& page : pages) {
        if (page.source.webtoonLimited) {
            page.source.width = page.source.height = 0;
            ++c.limited;
        } else if (!page.source.width || !page.source.height) {
            page.damaged = true;
            ++c.damaged;
        }
    }
    // A header alone never qualifies a chapter. Verify two actual decodes, starting
    // near the selected member. Remaining pages are checked when first requested.
    const auto first = std::ranges::find_if(pages, [&](const Page& page) {
        return request.archive ? page.archive == request.archive : page.source.path == request.path;
    });
    const auto start = static_cast<size_t>(first - pages.begin());
    for (size_t i = 0; i < pages.size() && c.verified < 2; ++i) {
        if (cancelled()) return {};
        const auto id = (start + i) % pages.size();
        auto& page = pages[id];
        const auto& s = page.source;
        if (page.damaged || s.webtoonLimited) continue;
        const bool whole = usesWebtoonRaster(s.decoder);
        const Tile sample = whole ? Tile{id, 0, 1, std::min(3072u, s.width), 1} :
            Tile{id, 0, s.height, std::min(96u, s.width), std::min(96u, s.height)};
        auto result = decodeTile({s, sample, request.autoExif, request.embeddedIcc, request.generation,
                                  page.archive, request.chapter}, latest);
        if (cancelled() || c.status != ArchiveStatus::Ok) return {};
        if (result.pixels.bgra.empty()) {
            page.damaged = true;
            ++c.damaged;
        } else {
            result.rememberSource(page);
            page.verified = true;
            ++c.verified;
        }
        notify();
    }
    c.verifyMs = GetTickCount64() - headersDone;
    if (c.verified < 2) return {};
    return pages;
}

bool Webtoon::applyLayout(const std::vector<std::filesystem::path>& files, const ArchiveImage& archive,
                          bool requireSelectedPage) {
    auto result = layouts_.take();
    if (!result) return false;
    pages_ = std::move(result->second);
    if (!pages_.empty()) {
        // A completed folder scan already gave us the right order unless
        // another sort finished while the layout worker was reading headers.
        if (!archive && result->first.files == files) {
            order_.resize(pages_.size());
            std::iota(order_.begin(), order_.end(), size_t{});
            updateHeights();
        } else reorder(files, archive);
        // Removing animated members may shift the original ordinal.
        const auto& start = result->first.path;
        const auto match = std::ranges::find_if(order_, [&](size_t id) {
            const auto& page = pages_[id];
            if (archive) return page.archive == archive;
            return CompareStringOrdinal(page.source.path.c_str(), -1, start.c_str(), -1, TRUE) == CSTR_EQUAL;
        });
        // Automatic entry must never substitute the first page for the file the user opened.
        if (requireSelectedPage && (match == order_.end() || !pages_[*match].verified)) {
            pages_.clear();
            order_.clear();
            return true;
        }
        startIndex_ = match == order_.end() ? 0 : static_cast<size_t>(match - order_.begin());
    }
    return true;
}

bool Webtoon::reorder(const std::vector<std::filesystem::path>& files, const ArchiveImage& archive) {
    if (pages_.empty()) return false;
    std::vector<size_t> next(archive ? archive.archive->images.size() : files.size(), pages_.size());
    if (archive) {
        for (size_t id = 0; id < pages_.size(); ++id) {
            auto& entry = pages_[id].archive;
            entry.order = archive.order;
            next[entry.rank()] = id;
        }
    } else {
        std::unordered_map<std::wstring_view, size_t> ranks;
        ranks.reserve(files.size());
        for (size_t i = 0; i < files.size(); ++i) ranks.emplace(files[i].native(), i);
        for (size_t id = 0; id < pages_.size(); ++id) {
            const auto rank = ranks.find(pages_[id].source.path.native());
            // A rescan may omit a removed file. Keep the existing chapter's slot.
            if (rank == ranks.end() || next[rank->second] != pages_.size()) next.push_back(id);
            else next[rank->second] = id;
        }
    }
    std::erase(next, pages_.size());
    if (next == order_) return false;
    double within{};
    if (ready()) {
        const auto current = selected();
        within = offset_ - top(current) * width_;
        jumpPage_ = static_cast<size_t>(std::ranges::find(next, order_[current]) - next.begin());
    }
    order_ = std::move(next);
    updateHeights();
    if (jumpPage_) offset_ = std::clamp(top(*jumpPage_) * width_ + within, 0.0, limit());
    pan(0);
    return true;
}

void Webtoon::updateHeights() {
    total_ = 0;
    for (const auto id : order_) {
        auto& page = pages_[id];
        const double unit = relative_ ? referenceWidth : static_cast<double>(page.source.width);
        total_ += page.source.width ? page.source.height / unit : 1.25;
        page.end = total_;
    }
}

Webtoon::TileResult Webtoon::decodeTile(const TileRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto& source = request.source;
    const auto& tile = request.tile;
    auto& c = *request.chapter;
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    const auto stale = [&] {
        if (cancelled()) return true;
        if (currentPage(source, request.archive)) return false;
        if (request.archive) c.status = ArchiveStatus::Changed;
        return true;
    };
    if (stale()) return {};
    auto region = source;
    const bool whole = usesWebtoonRaster(source.decoder);
    if (whole) {
        const auto hit = std::ranges::find(c.rasters, tile.page, &Chapter::Raster::page);
        if (hit != c.rasters.end()) {
            std::rotate(hit, hit + 1, c.rasters.end());
            region.memorySource = c.rasters.back().pixels;
            ++c.reused;
        }
    }
    if (request.archive && !region.memorySource) {
        if (c.member != request.archive || !c.bytes) {
            c.bytes.reset();
            c.header = {};
            auto input = readArchiveImage(request.archive, latest, request.generation, archiveEntryLimit, true);
            if (archiveNeedsPassword(input.status) || input.status == ArchiveStatus::Changed) c.status = input.status;
            if (input.status != ArchiveStatus::Ok || !input.data || input.data->size() != source.fileBytes) return {};
            c.member = request.archive;
            c.bytes = std::move(input.data);
        }
        if (!c.header.width) {
            auto header = inspectWebtoonPage(source.path, request.autoExif, request.embeddedIcc, *c.bytes);
            if (!header || header->decoder != source.decoder || header->width != source.width ||
                header->height != source.height || header->exifOrientation != source.exifOrientation ||
                header->webtoonLimited) return {};
            c.header = std::move(*header);
        }
        region = c.header;
        region.archiveData = c.bytes;
        region.photoshopSource = source.photoshopSource;
        region.photoshopWhiteMatte = source.photoshopWhiteMatte;
    }
    if (cancelled()) return {};
    if (whole) {
        if (!region.memorySource) {
            const auto bytes = static_cast<std::uint64_t>(source.width) * source.height * 4;
            if (bytes > webtoonPageByteLimit) return {};
            if (c.rasters.size() == 2) c.rasters.erase(c.rasters.begin());
            if (!c.rasters.empty() && c.rasters.back().pixels->bgra.size() > webtoonPageByteLimit - bytes)
                c.rasters.clear();
            region.generation = request.generation;
            ++c.decoded;
            auto pixels = readWebtoonPixels(region, latest);
            if (pixels.width != source.width || pixels.height != source.height || pixels.bgra.size() != bytes ||
                stale()) return {};
            region.memorySource = std::make_shared<PixelBuffer>(std::move(pixels));
            c.rasters.push_back({tile.page, region.memorySource});
            if (request.archive) c.bytes.reset();
        }
    } else if (tile.height == source.height &&
               (source.decoder == RegionDecoder::Png || source.decoder == RegionDecoder::Jpeg)) {
        DecodeRequest preview{.path = source.path, .maxWidth = tile.width, .maxHeight = tile.outputHeight,
            .generation = request.generation, .autoExif = request.autoExif, .cachePngRows = false,
            .embeddedIcc = request.embeddedIcc, .archive = request.archive,
            .verifiedArchiveData = region.archiveData,
            .formatHint = source.decoder == RegionDecoder::Png ? L".png" : L".jpg"};
        auto result = decode(preview, latest);
        if (result.image.width != source.width || result.image.height != source.height ||
            result.image.animationFrames > 1 || stale()) return {};
        return {std::move(result.image.preview)};
    }
    region.region = {tile.x, tile.y, tile.sourceWidth ? tile.sourceWidth : source.width, tile.height};
    region.outputWidth = tile.width;
    region.outputHeight = tile.outputHeight;
    region.generation = request.generation;
    auto result = readImageRegion(region, latest);
    if (stale()) return {};
    return {std::move(result.pixels), false, result.photoshopSource, result.photoshopWhiteMatte};
}

bool Webtoon::applyPixels(Renderer& renderer) {
    auto result = pixels_.take();
    if (!result) return false;
    pending_.reset();
    if (std::ranges::find(plan_, result->first.tile) == plan_.end()) return false;
    if (result->first.revalidate) {
        const auto cached = std::ranges::find(cache_, result->first.tile, &CachedTile::tile);
        if (cached == cache_.end()) return true;
        if (result->second.reused) {
            cached->reservedForReturn = false;
            ++chapter_->tileReuses;
            return true;
        }
        cache_.erase(cached);
    }
    const auto& pixels = result->second.pixels;
    auto& page = pages_[result->first.tile.page];
    if (pixels.bgra.empty()) {
        if (!page.damaged) ++chapter_->damaged;
        page.damaged = true;
    } else if (!page.verified) {
        result->second.rememberSource(page);
        page.verified = true;
        ++chapter_->verified;
    }
    cache_.push_back({result->first.tile, pixels.bgra.empty() ? Renderer::Bitmap{} : renderer.uploadReadingTile(pixels)});
    return true;
}

float Webtoon::pageWidth(size_t rank) const {
    const auto native = atRank(rank).source.width;
    return relative_ && native ? static_cast<float>(static_cast<double>(native) * width_ / referenceWidth) : width_;
}

float Webtoon::pageLeft(size_t rank) const {
    const float center = (canvas_.x - pageWidth(rank)) / 2;
    const float limit = std::max(0.0f, -center);
    return std::round(center + std::clamp(horizontal_, -limit, limit));
}

void Webtoon::resize(Point canvas, float width, bool keepCenter, bool relative) {
    const bool atEnd = canvas_.y != canvas.y && limit() > 0 && offset_ >= limit();
    auto position = width_ > 0 ? (offset_ + (keepCenter ? canvas_.y / 2 : 0)) / width_ : 0.0;
    if (relative_ != relative) {
        relative_ = relative;
        // The cumulative page heights change when switching between a fixed
        // width and a zoom percentage. Keep the same row of the same page.
        if (ready()) {
            const auto rank = pageAt(position);
            const auto span = atRank(rank).end - top(rank);
            const auto fraction = span > 0 ? (position - top(rank)) / span : 0;
            updateHeights();
            position = top(rank) + fraction * (atRank(rank).end - top(rank));
        }
    }
    canvas_ = canvas;
    width_ = std::max(1.0f, width);
    if (startIndex_) {
        jumpPage_ = std::exchange(startIndex_, std::nullopt);
        offset_ = std::clamp(top(*jumpPage_) * width_, 0.0, limit());
    } else offset_ = atEnd ? limit() : std::clamp(position * width_ - (keepCenter ? canvas_.y / 2 : 0), 0.0, limit());
    pan(0);
}

size_t Webtoon::pageAt(double position) const {
    const auto it = std::ranges::upper_bound(order_, position, {}, [&](size_t id) { return pages_[id].end; });
    return std::min(static_cast<size_t>(it - order_.begin()), size() - 1);
}

size_t Webtoon::selected() const {
    // Several short pages may fit at once. A jump stays selected until the next scroll.
    if (jumpPage_) return *jumpPage_;
    return pageAt((offset_ + canvas_.y * 0.5) / std::max(1.0f, width_));
}

std::optional<WebtoonPosition> Webtoon::position(size_t rank) const {
    if (rank >= size() || width_ <= 0) return {};
    const auto& page = atRank(rank);
    if (page.damaged || !page.source.width || page.end <= top(rank)) return {};
    const auto at = (offset_ + (jumpPage_ ? 0.0 : canvas_.y * 0.5)) / width_;
    const auto y = std::clamp((at - top(rank)) / (page.end - top(rank)), 0.0, 1.0);
    const auto width = pageWidth(rank);
    const auto limit = std::max(0.0f, (width - canvas_.x) / 2);
    const double x = 0.5 - std::clamp(horizontal_, -limit, limit) / width;
    return WebtoonPosition{page.source, page.archive, x, y, jumpPage_.has_value()};
}

bool Webtoon::restore(size_t rank, double x, double y, bool jumped) {
    if (!position(rank) || !std::isfinite(x) || !std::isfinite(y) || x < 0 || x > 1 || y < 0 || y > 1)
        return false;
    startIndex_.reset();
    if (jumped) jumpPage_ = rank;
    else jumpPage_.reset();
    setOffset((top(rank) + y * (atRank(rank).end - top(rank))) * width_ - (jumped ? 0.0 : canvas_.y * 0.5));
    horizontal_ = static_cast<float>((0.5 - x) * pageWidth(rank));
    pan(0);
    return true;
}

std::wstring Webtoon::label() const {
    if (!ready()) return {};
    const auto index = selected();
    const auto& page = atRank(index);
    return (page.archive ? std::wstring(page.archive.item().basename()) : page.source.path.filename().native()) + L"  (" +
        std::to_wstring(index + 1) + L"/" + std::to_wstring(size()) + L")";
}

void Webtoon::setOffset(double offset) {
    const auto next = std::clamp(offset, 0.0, limit());
    if (next != offset_) {
        direction_ = next < offset_ ? -1 : 1;
        scrollStep_ = std::abs(next - offset_);
    }
    offset_ = next;
}

void Webtoon::scroll(double offset) {
    jumpPage_.reset();
    setOffset(offset);
}

bool Webtoon::canJump(int step) const {
    if (!ready()) return false;
    const auto page = selected();
    return step < 0 ? page > 0 : page + 1 < size();
}

void Webtoon::jump(int step) {
    if (!canJump(step)) return;
    const auto page = selected();
    jumpPage_ = step < 0 ? page - 1 : page + 1;
    setOffset(top(*jumpPage_) * width_);
}

void Webtoon::pan(float delta) {
    const float overflow = std::max(0.0f, (width() - canvas_.x) / 2);
    horizontal_ = std::clamp(horizontal_ + delta, -overflow, overflow);
}

std::optional<WebtoonVisionPage> Webtoon::visionPage(std::optional<size_t> requested) const {
    if (!ready() || width_ <= 0) return {};
    const auto index = requested.value_or(selected());
    if (index >= size()) return {};
    const auto& page = atRank(index);
    const auto& source = page.source;
    if (page.damaged || !source.width || !source.height) return {};
    const float left = pageLeft(index);
    const float upper = static_cast<float>(top(index) * width_ - offset_);
    const Rect target{left, upper, left + std::max(1.0f, std::round(pageWidth(index))),
                      static_cast<float>(page.end * width_ - offset_)};
    const auto range = [](float first, float last, float start, float size, unsigned extent) {
        if (size <= 0) return std::pair{0u, 0u};
        const float scale = static_cast<float>(extent) / size;
        const auto a = static_cast<unsigned>(std::clamp(std::floor((first - start) * scale), 0.0f, static_cast<float>(extent)));
        const auto b = static_cast<unsigned>(std::clamp(std::ceil((last - start) * scale), 0.0f, static_cast<float>(extent)));
        return std::pair{a, b};
    };
    const auto [x0,x1] = range(0, canvas_.x, target.left, target.width(), source.width);
    const auto [y0,y1] = range(0, canvas_.y, target.top, target.height(), source.height);
    if (x0 == x1 || y0 == y1) return {};
    return WebtoonVisionPage{source, page.archive, {x0, y0, x1 - x0, y1 - y0}, target, index};
}

std::optional<WebtoonVisionPage> Webtoon::visionPageAt(Point point) const {
    if (!ready() || width_ <= 0 || point.y < 0 || point.y >= canvas_.y) return {};
    auto page = visionPage(pageAt((offset_ + point.y) / width_));
    if (!page || !page->destination.contains(point)) return {};
    return page;
}

void Webtoon::trimTiles(std::uint64_t reserved) {
    // Account for the whole plan first, including uploads that have not finished.
    // Keep up to two extra textures for reversals, never extending the read-ahead range.
    auto idle = std::partition(cache_.begin(), cache_.end(), [&](const CachedTile& entry) {
        return std::ranges::find(plan_, entry.tile) != plan_.end();
    });
    std::partition(idle, cache_.end(), [](const CachedTile& entry) { return !entry.reservedForReturn; });
    auto keep = idle;
    std::uint64_t extra{};
    for (auto it = idle; it != cache_.end() && keep - idle < 2; ++it) {
        const auto& tile = it->tile;
        const auto bytes = tile.bytes();
        if (!it->bitmap || reserved + extra + bytes > textureBudget || extra + bytes > 2ull * tileByteLimit) continue;
        extra += bytes;
        it->reservedForReturn = true;
        if (keep != it) *keep = std::move(*it);
        ++keep;
    }
    chapter_->tilePeakBytes = std::max(chapter_->tilePeakBytes, reserved + extra);
    chapter_->tileEvictions += static_cast<std::uint64_t>(cache_.end() - keep);
    cache_.erase(keep, cache_.end());
}

void Webtoon::collect(Renderer& renderer, std::vector<ReadingTileDraw>& draw, bool limitedCpu) {
    draw.clear();
    plan_.clear();
    if (!ready() || canvas_.x <= 0 || canvas_.y <= 0) return;
    const auto first = pageAt(offset_ / width_);
    const auto last = pageAt((offset_ + canvas_.y) / width_);
    const unsigned bitmapLimit = renderer.bitmapLimit();
    if (!bitmapLimit) return;
    std::uint64_t reserved{};
    const auto visit = [&](size_t index, double from, double to, bool visible) {
        const auto& page = atRank(index);
        const auto& source = page.source;
        const float displayWidth = pageWidth(index);
        const float left = pageLeft(index);
        const float right = left + std::max(1.0f, std::round(displayWidth));
        const double y = top(index) * width_ - offset_;
        const double end = page.end * width_ - offset_;
        if (!source.width || page.damaged) {
            if (visible) draw.push_back({{left, static_cast<float>(std::round(y)), right,
                static_cast<float>(std::round(end))}, nullptr, true});
            return;
        }
        const double scale = static_cast<double>(displayWidth) / source.width;
        const bool document = source.decoder == RegionDecoder::Photoshop;
        const auto bucket = static_cast<unsigned>(std::max(128.0f, std::ceil(displayWidth / 128) * 128));
        // A wide document can span many screens. Tile in both axes and retain
        // native detail at 1:1 without reserving textures for offscreen columns.
        const double screenPixels = static_cast<double>(canvas_.x) * canvas_.y;
        const auto budgetWidth = static_cast<unsigned>(std::clamp(std::ceil(displayWidth * std::sqrt(
            (textureBudget / 8.0) / screenPixels)), 1.0, static_cast<double>(bucket)));
        const unsigned rasterWidth = document ? std::min(source.width, budgetWidth) :
            std::min({source.width, bucket, bitmapLimit, 3072u});
        const double density = static_cast<double>(rasterWidth) / source.width;
        const bool split = document && rasterWidth > std::min(bitmapLimit, 3072u);
        const unsigned edge = std::min(bitmapLimit, 768u);
        const unsigned columns = split ? static_cast<unsigned>(std::floor(edge / density)) : source.width;
        const unsigned tileRows = split ? edge : std::min({2048u, bitmapLimit, tileByteLimit / 4 / rasterWidth});
        const unsigned rows = static_cast<unsigned>(std::min<double>(source.height, std::floor(tileRows / density)));
        if (to <= y || from >= end) return;
        const double horizontalScale = static_cast<double>(right - left) / source.width;
        const unsigned firstColumn = static_cast<unsigned>(std::max(0.0, -left / horizontalScale)) / columns * columns;
        const unsigned lastColumn = static_cast<unsigned>(std::clamp(std::ceil((canvas_.x - left) / horizontalScale),
                                                                      0.0, static_cast<double>(source.width)));
        const unsigned start = static_cast<unsigned>(std::max(0.0, std::floor((from - y) / scale))) / rows * rows;
        const auto append = [&](unsigned row, unsigned x) {
            const unsigned height = std::min(rows, source.height - row);
            const bool cachedPage = usesWebtoonRaster(source.decoder);
            const auto scaled = cachedPage ? webtoonRasterRow(row + height, source.width, rasterWidth) -
                webtoonRasterRow(row, source.width, rasterWidth) : static_cast<unsigned>(std::lround(height * density));
            const unsigned rasterHeight = std::clamp(scaled, 1u, tileRows);
            const unsigned width = std::min(columns, source.width - x);
            const unsigned outputWidth = split ? std::max(1u, static_cast<unsigned>(std::lround(width * density))) :
                rasterWidth;
            const Tile tile{order_[index], row, height, outputWidth, rasterHeight, x, width};
            if (!visible && std::ranges::find(plan_, tile) != plan_.end()) return;
            const CachedTile* existing{};
            if (reserved + tile.bytes() <= textureBudget) {
                reserved += tile.bytes();
                plan_.push_back(tile);
                const auto found = std::ranges::find(cache_, tile, &CachedTile::tile);
                if (found != cache_.end() && !found->reservedForReturn) existing = &*found;
            }
            if (visible) {
                const float tileTop = static_cast<float>(std::round(y + row * scale));
                const float tileBottom = static_cast<float>(std::round(row + height == source.height ?
                    end : y + (row + height) * scale));
                const float tileLeft = left + static_cast<float>(std::round(x * horizontalScale));
                const float tileRight = left + static_cast<float>(std::round((x + width) * horizontalScale));
                draw.push_back({{tileLeft, tileTop, tileRight, tileBottom}, existing ? existing->bitmap.Get() : nullptr,
                    existing && !existing->bitmap});
            }
        };
        const unsigned lastRow = static_cast<unsigned>(std::min<double>(source.height,
            std::ceil((to - y) / scale)));
        if (start >= lastRow) return;
        if (!visible && from < 0) {
            for (unsigned row = (lastRow - 1) / rows * rows;; row -= rows) {
                for (unsigned x = firstColumn; x < lastColumn; x += columns) append(row, x);
                if (row <= start || reserved >= textureBudget - tileByteLimit) break;
            }
        } else {
            for (unsigned row = start; row < lastRow; row += rows) {
                for (unsigned x = firstColumn; x < lastColumn; x += columns) append(row, x);
                if (!visible && reserved >= textureBudget - tileByteLimit) break;
            }
        }
    };
    for (size_t index = first; index <= last; ++index) visit(index, 0, canvas_.y, true);
    const auto visibleCount = plan_.size();
    // Reserve visible tiles first. Spend the rest in the scrolling direction,
    // keeping a short return path without heating both sides of the chapter.
    const double ahead = limitedCpu ? canvas_.y * .75 :
        canvas_.y + std::min<double>(canvas_.y, scrollStep_ * 8);
    const double behind = canvas_.y * (limitedCpu ? .25 : .5);
    const auto before = [&] {
        const auto bound = first > 2 ? first - 2 : 0;
        for (size_t i = first + 1; i > bound;) { --i; visit(i, -(direction_ < 0 ? ahead : behind), 0, false); }
    };
    const auto after = [&] {
        const auto bound = std::min(last + 4, size());
        for (size_t i = last; i < bound; ++i) visit(i, canvas_.y, canvas_.y + (direction_ < 0 ? behind : ahead), false);
    };
    if (direction_ < 0) { before(); after(); }
    else { after(); before(); }
    trimTiles(reserved);
    const auto missing = std::ranges::find_if(plan_, [&](const Tile& tile) {
        const auto found = std::ranges::find(cache_, tile, &CachedTile::tile);
        return found == cache_.end() || found->reservedForReturn;
    });
    if (missing < plan_.begin() + visibleCount) ++chapter_->tileMissFrames;
    if (pending_) {
        const auto where = std::ranges::find(plan_, *pending_);
        if (where != plan_.end() &&
            (missing == plan_.end() || missing >= plan_.begin() + visibleCount || where < plan_.begin() + visibleCount)) return;
        pixels_.cancel();
        pending_.reset();
    }
    if (missing != plan_.end()) {
        pending_ = *missing;
        const auto& page = pages_[missing->page];
        const auto reuse = std::ranges::find(cache_, *missing, &CachedTile::tile) != cache_.end();
        if (!reuse) ++chapter_->tileRequests;
        pixels_.submit({page.source, *missing, autoExif_, embeddedIcc_, 0, page.archive, chapter_, reuse});
    }
}

} // namespace ippview
