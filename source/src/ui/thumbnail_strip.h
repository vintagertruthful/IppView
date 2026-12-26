#pragma once

#include "file_interaction.h"
#include "image_actions.h"
#include "worker.h"

#include <array>
#include <functional>
#include <list>

namespace ippview {

struct ThumbnailColors {
    COLORREF surface, border, text, muted, selected;
};

class ThumbnailStrip {
public:
    ThumbnailStrip(HWND owner, std::function<size_t()> count, std::function<DecodeRequest(size_t)> source,
                   std::function<void(size_t)> pick, std::function<void(POINT)> hover,
                   std::function<void(const std::filesystem::path&)> sourceChanged);
    ~ThumbnailStrip();
    void layout(const RECT& box, float dpi, bool visible, bool pinned);
    void theme(ThumbnailColors colors, bool highContrast);
    void refreshLanguage();
    void reset();
    void invalidate(size_t index);
    void update(size_t selected, bool autoExif, bool embeddedIcc, bool ready, const PixelBuffer* current,
                PictureRevision displayed);
    void confirmDisplayed(size_t index, PictureRevision displayed, FileRevision revision);
    void checkFileRevisions();
    void pauseFileRefresh(bool pause);
    void hover();
    void dismiss();
    bool wheelAt(POINT screen, int delta);
    bool visible() const { return visible_; }
    size_t selected() const { return selected_; }
    void paintPinned(HDC dc, const RECT& box);

private:
    struct Entry {
        size_t index{};
        unsigned width{}, height{};
        HBITMAP bitmap{};
        std::optional<FileRevision> revision, candidate;
        std::optional<PictureRevision> displayed;
        ~Entry();
    };
    struct Request {
        DecodeRequest image;
        size_t index{};
        std::uint64_t generation{};
    };
    struct Scrollbar {
        RECT track, thumb;
    };
    struct Result {
        PixelBuffer pixels;
        std::optional<FileRevision> revision;
        bool matchesDisplayed{};
    };
    struct RefreshItem {
        Request request;
        std::optional<FileRevision> revision, candidate;
        std::optional<PictureRevision> displayed;
    };
    struct RefreshBatch {
        std::vector<RefreshItem> items;
        std::uint64_t generation{};
    };
    using Worker = LatestWorker<Request, Result>;
    using RefreshWorker = LatestWorker<RefreshBatch, std::vector<Result>>;
    struct Slot {
        std::unique_ptr<Worker> worker;
        std::optional<size_t> pending;
        void cancel() {
            if (std::exchange(pending, std::nullopt)) worker->cancel();
        }
    };

    HWND owner_{}, window_{};
    HFONT font_{};
    std::function<size_t()> count_;
    std::function<DecodeRequest(size_t)> source_;
    std::function<void(size_t)> pick_;
    std::function<void(POINT)> hover_;
    std::function<void(const std::filesystem::path&)> sourceChanged_;
    std::array<Slot, 2> slots_;
    std::unique_ptr<RefreshWorker> refreshWorker_;
    std::list<Entry> entries_;
    std::optional<size_t> pressed_;
    std::optional<int> scrollGrab_;
    size_t selected_{};
    int viewport_{};
    double scroll_{};
    float dpi_{1};
    bool visible_{}, ready_{}, autoExif_{true}, pinned_{true}, highContrast_{}, revealed_{};
    bool embeddedIcc_{true};
    bool refreshPending_{}, resizePaused_{}, scrolling_{};
    BYTE opacity_{}, fadeFrom_{};
    ULONGLONG fadeAt_{}, nextRefresh_{};
    ThumbnailColors colors_{};

    int dip(int value) const;
    int step() const;
    double scrollLimit(int viewport) const;
    std::pair<size_t, size_t> visibleRange(int viewport, double scroll) const;
    int tileLeft(size_t index, double scroll) const;
    void scrollTo(double position);
    bool create();
    void setOpacity(BYTE opacity);
    void tick();
    std::optional<size_t> tileAt(POINT point) const;
    std::optional<Scrollbar> scrollbar() const;
    std::optional<Scrollbar> scrollbar(const RECT& client, int viewport, double scroll) const;
    void dragScrollbar(int x);
    void arrange(bool revealSelected = false);
    void wheel(int delta);
    void cancel();
    void cancelRefresh();
    Request thumbnailRequest(size_t index) const;
    void requestNext();
    void consume();
    void consumeRefresh();
    static Result loadThumbnail(const Request& request, const std::atomic<std::uint64_t>& latest,
                                std::optional<FileRevision> expected = {});
    Entry* find(size_t index);
    bool remember(size_t index, const PixelBuffer& pixels, std::optional<FileRevision> revision = {});
    void paint(HDC dc, const RECT& client, int viewport, double scroll);
    void paintWindow(HDC dc);
    static LRESULT CALLBACK procedure(HWND, UINT, WPARAM, LPARAM);
};

} // namespace ippview
