#pragma once

#include "renderer.h"
#include "worker.h"

namespace ippview {

struct WebtoonProgress {
    std::uint64_t total{}, inspected{}, verified{}, decoded{}, reused{}, limited{}, damaged{};
    std::uint64_t headerMs{}, verifyMs{};
    ArchiveStatus status{ArchiveStatus::Ok};
    std::uint64_t tileRequests{}, tileReuses{}, tileEvictions{}, tileMissFrames{}, tilePeakBytes{};
};

// Borrowed until the next chapter reset or reordering. Coordinates are fractions of this page.
struct WebtoonPosition {
    const RegionRequest& source;
    const ArchiveImage& archive;
    double x{}, y{};
    bool jumped{};
};

struct WebtoonVisionPage {
    RegionRequest source;
    ArchiveImage archive;
    ImageRegion visible;
    Rect destination;
    size_t index;
};

class Webtoon {
public:
    Webtoon(HWND window, UINT layoutReady, UINT pixelsReady);
    void start(std::filesystem::path path, bool autoExif, bool embeddedIcc,
               const std::vector<std::filesystem::path>& files, ArchiveImage archive);
    void reset();
    bool active() const { return active_; }
    bool ready() const { return !order_.empty(); }
    bool applyLayout(const std::vector<std::filesystem::path>& files, const ArchiveImage& archive,
                     bool requireSelectedPage = false);
    bool reorder(const std::vector<std::filesystem::path>& files, const ArchiveImage& archive);
    bool applyPixels(Renderer& renderer);
    // For per-page zoom the layout unit is the displayed width of a 1000 px source.
    static constexpr float referenceWidth = 1000;
    void resize(Point canvas, float width, bool keepCenter, bool relative);
    void scroll(double offset);
    void jump(int step);
    void pan(float delta);
    double limit() const { return std::max(0.0, total_ * width_ - canvas_.y); }
    double offset() const { return offset_; }
    float pageWidth(size_t rank) const;
    float layoutWidth() const { return width_; }
    float width() const { return ready() ? pageWidth(selected()) : width_; }
    unsigned nativeWidth() const { return ready() ? atRank(selected()).source.width : 0; }
    size_t size() const { return order_.size(); }
    size_t selected() const;
    WebtoonProgress progress() const;
    bool limited() const { return ready() && atRank(selected()).source.webtoonLimited; }
    bool damaged() const { return ready() && atRank(selected()).damaged; }
    std::optional<WebtoonPosition> position(size_t rank) const;
    bool restore(size_t rank, double x, double y, bool jumped);
    std::optional<WebtoonVisionPage> visionPage(std::optional<size_t> index = {}) const;
    std::optional<WebtoonVisionPage> visionPageAt(Point point) const;
    bool canJump(int step) const;
    const std::filesystem::path& path() const { return atRank(selected()).source.path; }
    ArchiveImage archivePage() const { return ready() ? atRank(selected()).archive : ArchiveImage{}; }
    std::wstring label() const;
    void collect(Renderer& renderer, std::vector<ReadingTileDraw>& draw, bool limitedCpu);

private:
    struct Chapter;
    struct LayoutRequest {
        std::filesystem::path path;
        bool autoExif{}, embeddedIcc{};
        std::uint64_t generation{};
        ArchiveImage archive;
        std::vector<std::filesystem::path> files;
        std::shared_ptr<Chapter> chapter;
    };
    struct Page {
        RegionRequest source;
        double end{};
        ArchiveImage archive;
        bool verified{}, damaged{};
    };
    struct Tile {
        size_t page{};
        unsigned y{}, height{}, width{}, outputHeight{};
        unsigned x{}, sourceWidth{};
        bool operator==(const Tile&) const = default;
        std::uint64_t bytes() const { return static_cast<std::uint64_t>(width) * outputHeight * 4 + 16 * 1024; }
    };
    struct TileRequest {
        RegionRequest source;
        Tile tile;
        bool autoExif{}, embeddedIcc{};
        std::uint64_t generation{};
        ArchiveImage archive;
        std::shared_ptr<Chapter> chapter;
        bool revalidate{};
    };
    struct TileResult {
        PixelBuffer pixels;
        bool reused{};
        PhotoshopSource photoshopSource{};
        bool photoshopWhiteMatte{};
        void rememberSource(Page& page) const {
            if (photoshopSource == PhotoshopSource::None) return;
            page.source.photoshopSource = photoshopSource;
            page.source.photoshopWhiteMatte = photoshopWhiteMatte;
        }
    };
    struct CachedTile {
        Tile tile;
        Renderer::Bitmap bitmap;
        bool reservedForReturn{};
    };
    static std::vector<Page> measure(const LayoutRequest& request, const std::atomic<std::uint64_t>& latest);
    static TileResult decodeTile(const TileRequest& request, const std::atomic<std::uint64_t>& latest);
    size_t pageAt(double position) const;
    const Page& atRank(size_t rank) const { return pages_[order_[rank]]; }
    double top(size_t rank) const { return rank ? atRank(rank - 1).end : 0.0; }
    float pageLeft(size_t rank) const;
    void updateHeights();
    void setOffset(double offset);
    void trimTiles(std::uint64_t reserved);

    LatestWorker<LayoutRequest, std::vector<Page>> layouts_;
    LatestWorker<TileRequest, TileResult> pixels_;
    // Tile::page always indexes pages_, including while the worker is decoding.
    // Only the rank-to-page table and cumulative heights change on a sort.
    std::vector<Page> pages_;
    std::vector<size_t> order_;
    HWND window_{};
    UINT layoutReady_{};
    std::shared_ptr<Chapter> chapter_;
    std::vector<Tile> plan_;
    std::vector<CachedTile> cache_;
    std::optional<Tile> pending_;
    std::optional<size_t> jumpPage_, startIndex_;
    Point canvas_{};
    double total_{}, offset_{};
    float width_{}, horizontal_{};
    bool relative_{};
    int direction_{1};
    double scrollStep_{};
    bool active_{}, autoExif_{}, embeddedIcc_{};
};

} // namespace ippview
