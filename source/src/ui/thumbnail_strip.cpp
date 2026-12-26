#include "localization.h"
#include "thumbnail_strip.h"
#include "file_interaction.h"
#include "image_format.h"
#include "chrome_glyph.h"
#include "chrome_theme.h"
#include "ui_font.h"

#include <shellapi.h>
#include <windowsx.h>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace ippview {
namespace {

constexpr wchar_t className[] = L"IppView.ThumbnailStrip";
constexpr UINT thumbnailReady = WM_APP + 1;
constexpr UINT thumbnailRefreshReady = WM_APP + 2;
constexpr UINT_PTR fadeTimer = 1;
constexpr UINT_PTR scrollTimer = 2;
constexpr ULONGLONG refreshInterval = 650;
constexpr size_t cacheLimit = 64;

struct BackgroundPriority {
    HANDLE thread = GetCurrentThread();
    bool active = SetThreadPriority(thread, THREAD_MODE_BACKGROUND_BEGIN) != FALSE;
    ~BackgroundPriority() { if (active) SetThreadPriority(thread, THREAD_MODE_BACKGROUND_END); }
};

bool canLoadSecondThumbnail(const DecodeRequest& image) {
    if (image.archive || !sameImageExtension(L".jpg", image.path.extension().native())) return false;
    DWORD_PTR process{}, system{};
    MEMORYSTATUSEX memory{sizeof(memory)};
    return GetProcessAffinityMask(GetCurrentProcess(), &process, &system) && std::popcount(process) > 4 &&
           GlobalMemoryStatusEx(&memory) && memory.dwMemoryLoad < 85 &&
           memory.ullAvailPhys >= 512ull << 20 && memory.ullAvailPageFile >= 512ull << 20;
}

void fill(HDC dc, const RECT& r, COLORREF color) {
    const HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &r, brush);
    DeleteObject(brush);
}

COLORREF mix(COLORREF surface, COLORREF ink, unsigned percent) {
    const auto channel = [percent](unsigned a, unsigned b) { return (a * (100 - percent) + b * percent + 50) / 100; };
    return RGB(channel(GetRValue(surface), GetRValue(ink)), channel(GetGValue(surface), GetGValue(ink)),
               channel(GetBValue(surface), GetBValue(ink)));
}

} // namespace

ThumbnailStrip::ThumbnailStrip(HWND owner, std::function<size_t()> count, std::function<DecodeRequest(size_t)> source,
                               std::function<void(size_t)> pick, std::function<void(POINT)> hover,
                               std::function<void(const std::filesystem::path&)> sourceChanged)
    : owner_(owner), count_(std::move(count)), source_(std::move(source)), pick_(std::move(pick)),
      hover_(std::move(hover)), sourceChanged_(std::move(sourceChanged)) {}

ThumbnailStrip::Entry::~Entry() {
    if (bitmap) DeleteObject(bitmap);
}

ThumbnailStrip::~ThumbnailStrip() {
    cancel();
    refreshWorker_.reset();
    for (auto& slot : slots_) slot.worker.reset();
    if (IsWindow(window_)) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
}

int ThumbnailStrip::dip(int value) const { return static_cast<int>(std::lround(value * dpi_)); }
int ThumbnailStrip::step() const { return dip(112); }

double ThumbnailStrip::scrollLimit(int viewport) const {
    return std::max(0.0, static_cast<double>(count_()) * step() - dip(5) - viewport);
}

std::pair<size_t, size_t> ThumbnailStrip::visibleRange(int viewport, double scroll) const {
    const double position = std::round(scroll);
    const auto first = std::min(count_(), static_cast<size_t>(position / step()));
    const auto end = std::min(count_(), static_cast<size_t>(std::ceil((position + viewport) / step())));
    return {first, end};
}

int ThumbnailStrip::tileLeft(size_t index, double scroll) const {
    return dip(8) + static_cast<int>(static_cast<double>(index) * step() - std::round(scroll));
}

void ThumbnailStrip::scrollTo(double position) {
    const auto clamped = std::clamp(position, 0.0, scrollLimit(viewport_));
    if (std::exchange(scroll_, clamped) == clamped) return;
    // Repaint cached tiles immediately, but don't start decoding every range
    // crossed by a wheel burst or a scrollbar drag.
    scrolling_ = SetTimer(window_, scrollTimer, 65, nullptr) != 0;
    cancelRefresh();
    arrange();
}

bool ThumbnailStrip::create() {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc = procedure;
    cls.hInstance = instance;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = className;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    window_ = CreateWindowExW(0, className, tr(L"目录缩略图带"), WS_CHILD | WS_CLIPSIBLINGS,
                              0, 0, 1, 1, owner_, nullptr, instance, this);
    if (!window_) return false;
    DragAcceptFiles(window_, TRUE);
    return true;
}

void ThumbnailStrip::layout(const RECT& box, float dpi, bool visible, bool pinned) {
    if (!visible) {
        if (std::exchange(visible_, false)) {
            cancel();
            cancelRefresh();
            // Hiding the strip does not change its collection. reset(), DPI
            // and decode option changes still invalidate the bounded cache.
            if (GetCapture() == window_) ReleaseCapture();
            KillTimer(window_, fadeTimer);
            revealed_ = false;
            setOpacity(0);
        }
        return;
    }
    if (!window_ && !create()) return;
    if (dpi != dpi_ || !font_) {
        dpi_ = dpi;
        if (font_) DeleteObject(font_);
        font_ = createUiFont(dip(12));
        cancel();
        cancelRefresh();
        entries_.clear();
    }
    const bool opening = !std::exchange(visible_, true);
    if (opening) ready_ = false; // update() supplies the current thumbnail before scheduling work.
    SetWindowPos(window_, HWND_TOP, box.left, box.top, box.right - box.left, box.bottom - box.top,
                 SWP_NOACTIVATE);
    if (opening || pinned != pinned_) {
        KillTimer(window_, fadeTimer);
        pinned_ = pinned;
        revealed_ = pinned;
        const auto style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
        SetWindowLongPtrW(window_, GWL_EXSTYLE, pinned ? style & ~WS_EX_LAYERED : style | WS_EX_LAYERED);
        setOpacity(pinned ? 255 : 0);
    }
    arrange(opening);
}

void ThumbnailStrip::refreshLanguage() {
    if (window_) SetWindowTextW(window_, tr(L"目录缩略图带"));
}

void ThumbnailStrip::theme(ThumbnailColors colors, bool highContrast) {
    colors_ = colors;
    highContrast_ = highContrast;
    if (visible_) InvalidateRect(window_, nullptr, FALSE);
}

void ThumbnailStrip::setOpacity(BYTE opacity) {
    opacity_ = opacity;
    if (!opacity) {
        ShowWindow(window_, SW_HIDE);
        cancel();
        cancelRefresh();
        return;
    }
    if (!pinned_) SetLayeredWindowAttributes(window_, 0, opacity, LWA_ALPHA);
    if (!IsWindowVisible(window_)) {
        ShowWindow(window_, SW_SHOWNOACTIVATE);
        requestNext();
    }
}

void ThumbnailStrip::hover() {
    if (visible_ && !pinned_) tick();
}

void ThumbnailStrip::dismiss() {
    if (!visible_ || pinned_) return;
    KillTimer(window_, fadeTimer);
    revealed_ = false;
    setOpacity(0);
}

void ThumbnailStrip::tick() {
    POINT cursor{};
    RECT zone{};
    GetWindowRect(window_, &zone);
    zone.top -= dip(14);
    zone.bottom += dip(40);
    const bool pointerNear = GetCapture() == window_ ||
        (GetCursorPos(&cursor) && PtInRect(&zone, cursor) && GetAncestor(WindowFromPoint(cursor), GA_ROOT) == owner_);
    const auto now = GetTickCount64();
    if (std::exchange(revealed_, pointerNear) != pointerNear) {
        fadeFrom_ = opacity_;
        fadeAt_ = now;
    }
    const BYTE next = highContrast_ ? (pointerNear ? 255 : 0) : overlayFadeOpacity(fadeFrom_, pointerNear, now - fadeAt_);
    if (next != opacity_) setOpacity(next);
    KillTimer(window_, fadeTimer);
    if (pointerNear || next) SetTimer(window_, fadeTimer, (next == 255 && pointerNear) ? 80 : 16, nullptr);
}

void ThumbnailStrip::reset() {
    cancel();
    cancelRefresh();
    if (window_ && GetCapture() == window_) ReleaseCapture();
    scrollGrab_.reset();
    pressed_.reset();
    entries_.clear();
    scroll_ = 0;
    selected_ = std::numeric_limits<size_t>::max();
    ready_ = false;
}

void ThumbnailStrip::invalidate(size_t index) {
    for (auto& slot : slots_) if (slot.pending == index) slot.cancel();
    entries_.remove_if([index](const Entry& entry) { return entry.index == index; });
}

void ThumbnailStrip::update(size_t selected, bool autoExif, bool embeddedIcc, bool ready, const PixelBuffer* current,
                            PictureRevision displayed) {
    if (autoExif_ != autoExif || embeddedIcc_ != embeddedIcc) {
        autoExif_ = autoExif;
        embeddedIcc_ = embeddedIcc;
        reset();
    }
    const bool changed = selected_ != selected;
    selected_ = selected;
    ready_ = ready;
    if (!visible_) return;
    if (!ready_) {
        // Don't restart visible neighbours on every click. arrange() drops
        // off-screen work and requestNext() waits for the foreground image.
        for (auto& slot : slots_) if (slot.pending == selected_) slot.cancel();
        cancelRefresh();
    }
    if (current && !current->bgra.empty() && selected_ < count_()) {
        const auto* cached = find(selected_);
        // Navigator pixels already belong to this file version. Let the
        // revision worker establish the full file identity without a decode.
        if ((!cached || !cached->bitmap) && remember(selected_, *current))
            find(selected_)->displayed = displayed;
    }
    arrange(changed);
}

void ThumbnailStrip::confirmDisplayed(size_t index, PictureRevision displayed, FileRevision revision) {
    if (auto* entry = find(index); entry && entry->displayed == displayed) {
        entry->revision = revision;
        entry->displayed.reset();
        entry->candidate.reset();
    }
}

void ThumbnailStrip::arrange(bool revealSelected) {
    RECT client{};
    GetClientRect(window_, &client);
    viewport_ = std::max(0L, client.right - dip(16));
    if (revealSelected && selected_ < count_()) {
        const double left = static_cast<double>(selected_) * step();
        const double right = left + step() - dip(5);
        scroll_ = std::min(left, std::max(scroll_, right - viewport_));
    }
    scroll_ = std::clamp(scroll_, 0.0, scrollLimit(viewport_));
    const auto [first, end] = visibleRange(viewport_, scroll_);
    for (auto& slot : slots_)
        if (slot.pending && (*slot.pending + 1 < first || *slot.pending > end)) slot.cancel();
    InvalidateRect(window_, nullptr, FALSE);
    requestNext();
}

std::optional<ThumbnailStrip::Scrollbar> ThumbnailStrip::scrollbar() const {
    RECT client{};
    GetClientRect(window_, &client);
    return scrollbar(client, viewport_, scroll_);
}

std::optional<ThumbnailStrip::Scrollbar> ThumbnailStrip::scrollbar(const RECT& client, int viewport, double scroll) const {
    const double limit = scrollLimit(viewport);
    if (!limit) return {};
    const RECT track{dip(8), client.bottom - dip(14), client.right - dip(8), client.bottom - dip(2)};
    const LONG width = track.right - track.left;
    if (width <= dip(24)) return {};
    const LONG thumbWidth = std::clamp(static_cast<LONG>(static_cast<double>(width) * viewport / (limit + viewport)),
                                      static_cast<LONG>(dip(24)), width - 1);
    const LONG offset = static_cast<LONG>(std::lround((width - thumbWidth) * scroll / limit));
    const LONG x = track.left + offset;
    return Scrollbar{track, {x, track.top, x + thumbWidth, track.bottom}};
}

void ThumbnailStrip::dragScrollbar(int x) {
    const auto bar = scrollbar();
    if (!scrollGrab_ || !bar) return;
    const LONG travel = (bar->track.right - bar->track.left) - (bar->thumb.right - bar->thumb.left);
    const LONG position = std::clamp(x - *scrollGrab_ - bar->track.left, 0L, travel);
    scrollTo(static_cast<double>(position) / travel * scrollLimit(viewport_));
}

void ThumbnailStrip::wheel(int delta) {
    scrollTo(scroll_ - static_cast<double>(delta) * 3 * step() / WHEEL_DELTA);
}

bool ThumbnailStrip::wheelAt(POINT screen, int delta) {
    if (!opacity_) return false;
    RECT box{};
    if (!GetWindowRect(window_, &box) || !PtInRect(&box, screen)) return false;
    wheel(delta);
    return true;
}

void ThumbnailStrip::cancel() {
    if (std::exchange(scrolling_, false)) KillTimer(window_, scrollTimer);
    for (auto& slot : slots_) slot.cancel();
}

void ThumbnailStrip::cancelRefresh() {
    if (std::exchange(refreshPending_, false)) refreshWorker_->cancel();
}

void ThumbnailStrip::pauseFileRefresh(bool pause) {
    resizePaused_ = pause;
    if (pause) {
        cancel();
        cancelRefresh();
    } else {
        requestNext();
    }
}

ThumbnailStrip::Entry* ThumbnailStrip::find(size_t index) {
    const auto found = std::ranges::find(entries_, index, &Entry::index);
    return found == entries_.end() ? nullptr : &*found;
}

bool ThumbnailStrip::remember(size_t index, const PixelBuffer& pixels, std::optional<FileRevision> revision) {
    auto* entry = find(index);
    if (!entry) {
        const auto [first, end] = visibleRange(viewport_, scroll_);
        if (entries_.size() >= std::max(cacheLimit, end - first + 2)) {
            const auto outside = std::ranges::find_if(entries_, [first, end](const Entry& cached) {
                return cached.index + 1 < first || cached.index > end;
            });
            entries_.erase(outside != entries_.end() ? outside : entries_.begin());
        }
        entry = &entries_.emplace_back();
        entry->index = index;
    }
    if (pixels.bgra.empty()) {
        if (!entry->bitmap) entry->revision = revision;
        return false;
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(pixels.width);
    info.bmiHeader.biHeight = -static_cast<LONG>(pixels.height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* data{};
    const auto bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0);
    if (!bitmap) return false;
    std::memcpy(data, pixels.bgra.data(), pixels.bgra.size());
    if (entry->bitmap) DeleteObject(entry->bitmap);
    entry->bitmap = bitmap;
    entry->width = pixels.width;
    entry->height = pixels.height;
    entry->revision = revision;
    entry->candidate.reset();
    entry->displayed.reset();
    return true;
}

ThumbnailStrip::Request ThumbnailStrip::thumbnailRequest(size_t index) const {
    auto request = source_(index);
    request.maxWidth = static_cast<unsigned>(std::min(256, dip(104)));
    request.maxHeight = static_cast<unsigned>(std::min(160, dip(68)));
    request.autoExif = autoExif_;
    request.cachePngRows = request.diskCache = request.advancedColor = request.retainIppStillSource = false;
    request.jpegFitWidth = request.jpegFitHeight = 0;
    request.embeddedIcc = embeddedIcc_;
    request.speculative = request.thumbnail = true;
    request.rawMode = RawMode::EmbeddedOnly;
    return {std::move(request), index};
}

ThumbnailStrip::Result ThumbnailStrip::loadThumbnail(const Request& request, const std::atomic<std::uint64_t>& latest,
                                                      std::optional<FileRevision> expected) {
    if (latest.load(std::memory_order_relaxed) != request.generation) return {};
    auto image = request.image;
    image.generation = request.generation;
    if (image.archive) {
        if (image.archive.archive->solid || image.archive.item().size > 16ull * 1024 * 1024 ||
            (image.archive.item().encrypted && !image.archive.password)) return {};
        return {decode(image, latest).image.preview, {}};
    }
    if (!allowBackgroundRead(image.path)) return {};
    const auto revision = fileRevision(image.path);
    if (expected && revision != expected) return {};
    auto pixels = decode(image, latest).image.preview;
    // Attribute reads can succeed while an editor temporarily denies data
    // reads. Only cache a decode failure for a readable, stable file.
    if (fileRevision(image.path, pixels.bgra.empty() ? GENERIC_READ : FILE_READ_ATTRIBUTES) != revision) return {};
    return {std::move(pixels), revision};
}

void ThumbnailStrip::requestNext() {
    if (!opacity_ || !ready_ || resizePaused_ || scrolling_ || viewport_ <= 0) return;
    const auto [first, end] = visibleRange(viewport_, scroll_);
    const auto scheduled = [&](size_t index) {
        return find(index) || std::ranges::any_of(slots_, [index](const Slot& s) { return s.pending == index; });
    };
    size_t next = first;
    for (auto& slot : slots_) {
        if (slot.pending) continue;
        while (next < end && scheduled(next)) ++next;
        const bool second = &slot != &slots_.front();
        // Only overlap visible JPEGs. Keep speculative neighbours and archive
        // reads serial, even when a worker finishes out of order.
        if (next == end) {
            if (second || slots_.back().pending) return;
            if (next >= count_() || scheduled(next)) {
                if (!first || scheduled(first - 1)) return;
                next = first - 1;
            }
        }
        auto request = thumbnailRequest(next);
        if (second && !canLoadSecondThumbnail(request.image)) return;
        if (!slot.worker) try {
            slot.worker = std::make_unique<Worker>(window_, thumbnailReady, [](const Request& request, const auto& latest) {
                const BackgroundPriority priority;
                return loadThumbnail(request, latest);
            });
        } catch (const std::exception&) {
            return;
        }
        slot.pending = next;
        slot.worker->submit(std::move(request));
        if (next < first || next >= end) return;
    }
}

void ThumbnailStrip::consume() {
    bool changed{};
    for (auto& slot : slots_) {
        if (!slot.pending) continue;
        auto result = slot.worker->take();
        if (!result) continue;
        slot.pending.reset();
        if (visible_ && !find(result->first.index)) {
            remember(result->first.index, result->second.pixels, result->second.revision);
            changed = true;
        }
    }
    if (visible_) {
        if (changed) InvalidateRect(window_, nullptr, FALSE);
        requestNext();
    }
}

void ThumbnailStrip::checkFileRevisions() {
    const auto now = GetTickCount64();
    if (!opacity_ || !ready_ || resizePaused_ || scrolling_ || refreshPending_ || now < nextRefresh_) return;
    nextRefresh_ = now + refreshInterval;
    RefreshBatch batch;
    const auto [first, end] = visibleRange(viewport_, scroll_);
    for (auto& entry : entries_) {
        if (entry.index < first || entry.index >= end || entry.index == selected_) continue;
        auto request = thumbnailRequest(entry.index);
        if (!request.image.archive && !request.image.path.empty())
            batch.items.push_back({std::move(request), entry.revision, entry.candidate, entry.displayed});
    }
    if (batch.items.empty()) return;
    if (!refreshWorker_) {
        try {
            refreshWorker_ = std::make_unique<RefreshWorker>(window_, thumbnailRefreshReady,
                [](const RefreshBatch& batch, const auto& latest) {
                    const BackgroundPriority priority;
                    std::vector<Result> results;
                    results.reserve(batch.items.size());
                    for (const auto& item : batch.items) {
                        if (latest.load(std::memory_order_relaxed) != batch.generation) break;
                        auto result = Result{};
                        const auto& path = item.request.image.path;
                        if (allowBackgroundRead(path)) result.revision = fileRevision(path);
                        if (item.displayed && result.revision && result.revision->bytes == item.displayed->bytes &&
                            result.revision->modified == static_cast<std::uint64_t>(item.displayed->modified.time_since_epoch().count()))
                            result.matchesDisplayed = true;
                        // Keep the old tile while an editor replaces or writes the file.
                        else if (result.revision && result.revision != item.revision && result.revision == item.candidate) {
                            auto request = item.request;
                            request.generation = batch.generation;
                            result = loadThumbnail(request, latest, result.revision);
                        }
                        results.push_back(std::move(result));
                    }
                    return results;
                });
        } catch (const std::exception&) {
            return;
        }
    }
    refreshWorker_->submit(std::move(batch));
    refreshPending_ = true;
}

void ThumbnailStrip::consumeRefresh() {
    auto finished = refreshWorker_->take();
    if (!finished) return;
    refreshPending_ = false;
    if (!opacity_ || !ready_ || resizePaused_) return;
    const auto& [batch, results] = *finished;
    const auto [first, end] = visibleRange(viewport_, scroll_);
    bool updated{};
    for (size_t i = 0; i < results.size(); ++i) {
        const auto& item = batch.items[i];
        const auto index = item.request.index;
        if (index < first || index >= end || index == selected_) continue;
        auto* entry = find(index);
        if (!entry || entry->revision != item.revision || entry->candidate != item.candidate ||
            entry->displayed != item.displayed) continue;
        const auto& result = results[i];
        if (result.pixels.bgra.empty()) {
            // A stable but unreadable replacement must not be decoded again
            // on every poll. Keep the old tile until the file changes again.
            if (result.matchesDisplayed || (result.revision && result.revision == item.candidate)) {
                entry->revision = result.revision;
                entry->displayed.reset();
                entry->candidate.reset();
                if (!result.matchesDisplayed) sourceChanged_(item.request.image.path);
            } else entry->candidate = result.revision == entry->revision ? std::nullopt : result.revision;
        } else if (remember(index, result.pixels, result.revision)) {
            sourceChanged_(item.request.image.path);
            updated = true;
        }
    }
    if (updated) InvalidateRect(window_, nullptr, FALSE);
}

void ThumbnailStrip::paintPinned(HDC dc, const RECT& box) {
    if (!visible_ || !pinned_ || IsRectEmpty(&box)) return;
    if (const int saved = SaveDC(dc)) {
        IntersectClipRect(dc, box.left, box.top, box.right, box.bottom);
        OffsetViewportOrgEx(dc, box.left, box.top, nullptr);
        const RECT client{0, 0, box.right - box.left, box.bottom - box.top};
        const int viewport = std::max(0L, client.right - dip(16));
        paint(dc, client, viewport, std::min(scroll_, scrollLimit(viewport)));
        RestoreDC(dc, saved);
    }
}

void ThumbnailStrip::paintWindow(HDC dc) {
    RECT client{};
    GetClientRect(window_, &client);
    paint(dc, client, viewport_, scroll_);
}

void ThumbnailStrip::paint(HDC dc, const RECT& client, int viewport, double scroll) {
    fill(dc, client, colors_.surface);
    fill(dc, {0, 0, client.right, 1}, colors_.border);
    const HDC source = CreateCompatibleDC(dc);
    const auto oldFont = SelectObject(dc, font_ ? static_cast<HGDIOBJ>(font_) : GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dc, TRANSPARENT);
    const auto [first, end] = visibleRange(viewport, scroll);
    const int unclipped = SaveDC(dc);
    if (unclipped) IntersectClipRect(dc, dip(8), 0, client.right - dip(8), client.bottom);
    for (size_t i = first; i < end; ++i) {
        const int x = tileLeft(i, scroll);
        const RECT tile{x, dip(5), x + step() - dip(5), client.bottom - dip(17)};
        if (i == selected_)
            roundChrome(dc, tile, dip(ui::buttonDiameter), colors_.selected, colors_.selected);
        const LONG center = (tile.left + tile.right) / 2;
        const RECT art{center - dip(44), tile.top + dip(3), center + dip(44), tile.top + dip(75)};
        roundChrome(dc, art, dip(8), colors_.border, colors_.border);
        if (const auto* entry = find(i); entry && entry->bitmap && source && art.bottom > art.top) {
            const double scale = std::min((art.right - art.left) / static_cast<double>(entry->width),
                                          (art.bottom - art.top) / static_cast<double>(entry->height));
            const int width = std::max(1, static_cast<int>(entry->width * scale));
            const int height = std::max(1, static_cast<int>(entry->height * scale));
            const auto bitmap = SelectObject(source, entry->bitmap);
            AlphaBlend(dc, (art.left + art.right - width) / 2, (art.top + art.bottom - height) / 2,
                       width, height, source, 0, 0, entry->width, entry->height, {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
            SelectObject(source, bitmap);
        }
        RECT label{tile.left + dip(3), art.bottom, tile.right - dip(3), tile.bottom - dip(2)};
        SetTextColor(dc, i == selected_ ? colors_.text : colors_.muted);
        const auto entry = source_(i);
        const auto name = entry.archive ? std::wstring(entry.archive.item().basename()) : entry.path.filename().native();
        DrawTextW(dc, name.c_str(), -1, &label,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    if (unclipped) RestoreDC(dc, unclipped);
    if (const auto bar = scrollbar(client, viewport, scroll)) {
        RECT track = bar->track;
        RECT thumb = bar->thumb;
        InflateRect(&track, 0, -dip(4));
        InflateRect(&thumb, 0, -dip(3));
        fill(dc, track, colors_.border);
        fill(dc, thumb, highContrast_ ? colors_.text : mix(colors_.surface, colors_.text, scrollGrab_ ? 46 : 29));
    }
    SelectObject(dc, oldFont);
    if (source) DeleteDC(source);
}

std::optional<size_t> ThumbnailStrip::tileAt(POINT point) const {
    RECT client{};
    GetClientRect(window_, &client);
    const int offset = point.x - dip(8);
    if (offset < 0 || offset >= viewport_ || point.y < dip(5) || point.y >= client.bottom - dip(17)) return {};
    const auto index = static_cast<size_t>((offset + std::round(scroll_)) / step());
    if (index >= count_() || point.x >= tileLeft(index, scroll_) + step() - dip(5)) return {};
    return index;
}

LRESULT CALLBACK ThumbnailStrip::procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* self = reinterpret_cast<ThumbnailStrip*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_NCHITTEST: {
        const auto hit = SendMessageW(self->owner_, msg, wp, lp);
        if (hit >= HTLEFT && hit <= HTBOTTOMRIGHT) return HTTRANSPARENT;
        break;
    }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER:
        if (wp == fadeTimer) self->tick();
        if (wp == scrollTimer) {
            KillTimer(hwnd, scrollTimer);
            self->scrolling_ = false;
            self->requestNext();
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(hwnd, &paint);
        if (!IsRectEmpty(&paint.rcPaint))
            paintBuffered(dc, paint.rcPaint, [&](HDC buffer) { self->paintWindow(buffer); });
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_PRINTCLIENT: self->paintWindow(reinterpret_cast<HDC>(wp)); return 0;
    case WM_MOUSEWHEEL:
        if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) return SendMessageW(self->owner_, msg, wp, lp);
        self->wheel(GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    case WM_MOUSEHWHEEL: self->wheel(-GET_WHEEL_DELTA_WPARAM(wp)); return 0;
    case WM_LBUTTONDOWN: {
        const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (const auto bar = self->scrollbar(); bar && PtInRect(&bar->track, point)) {
            self->scrollGrab_ = PtInRect(&bar->thumb, point) ? point.x - bar->thumb.left :
                                (bar->thumb.right - bar->thumb.left) / 2;
            SetCapture(hwnd);
            self->dragScrollbar(point.x);
            InvalidateRect(hwnd, &bar->track, FALSE);
            return 0;
        }
        self->pressed_ = self->tileAt(point);
        if (self->pressed_) SetCapture(hwnd);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (self->scrollGrab_) self->dragScrollbar(GET_X_LPARAM(lp));
        else if (!self->pressed_) {
            POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (ClientToScreen(hwnd, &point)) self->hover_(point);
        }
        return 0;
    case WM_LBUTTONUP: {
        if (self->scrollGrab_) {
            self->dragScrollbar(GET_X_LPARAM(lp));
            self->scrollGrab_.reset();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        const auto pressed = std::exchange(self->pressed_, std::nullopt);
        if (GetCapture() == hwnd) ReleaseCapture();
        if (pressed && self->tileAt({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) == pressed) self->pick_(*pressed);
        return 0;
    }
    case WM_CANCELMODE:
        if (GetCapture() == hwnd) ReleaseCapture();
        [[fallthrough]];
    case WM_CAPTURECHANGED:
        self->pressed_.reset();
        if (std::exchange(self->scrollGrab_, std::nullopt)) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case thumbnailReady: self->consume(); return 0;
    case thumbnailRefreshReady: self->consumeRefresh(); return 0;
    case WM_DROPFILES: case WM_CONTEXTMENU:
        return SendMessageW(self->owner_, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace ippview
