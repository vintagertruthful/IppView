#pragma once
#include "app_jobs.h"
#include "viewer_cpu.h"
#include "launch.h"
#include "animation.h"
#include "animation_bar.h"
#include "chrome_glyph.h"
#include "chrome_theme.h"
#include "command_rules.h"
#include "compare.h"
#include "picks.h"
#include "context_menu.h"
#include "detail_queue.h"
#include "image_editor.h"
#include "live_photo.h"
#include "navigator_window.h"
#include "ocr_side_pane.h"
#include "open_plan.h"
#include "preferences.h"
#include "reading_progress.h"
#include "preview_cache.h"
#include "settings_window.h"
#include "thumbnail_strip.h"
#include "vision.h"
#include "webtoon.h"
#include "win_handle.h"
#include "window_rules.h"
#include "updates.h"
#include "update_bubble.h"
#include "worker.h"
#include <shellapi.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <deque>
#include <memory>
#include <optional>
#include <utility>

namespace ippview::viewer {

using Clock = std::chrono::steady_clock;

inline constexpr UINT imageReady = WM_APP + 1;
inline constexpr UINT folderReady = WM_APP + 2;
inline constexpr UINT detailReady = WM_APP + 3;
inline constexpr UINT graphicsReady = WM_APP + 4;
inline constexpr UINT diskPreviewWritten = WM_APP + 5;
inline constexpr UINT pngCacheReady = WM_APP + 6;
inline constexpr UINT animationFrameReady = WM_APP + 7;
inline constexpr UINT quickImageReady = WM_APP + 8;
inline constexpr UINT refreshColorPreview = WM_APP + 9;
inline constexpr UINT cachedPngReady = WM_APP + 10;
inline constexpr UINT readingPaintReady = WM_APP + 11;
inline constexpr UINT webtoonLayoutReady = WM_APP + 12;
inline constexpr UINT webtoonPixelsReady = WM_APP + 13;
inline constexpr UINT archiveReady = WM_APP + 14;
inline constexpr UINT archiveExtracted = WM_APP + 15;
inline constexpr UINT archivePasswordRequired = WM_APP + 16;
inline constexpr UINT qrReady = WM_APP + 17;
inline constexpr UINT ocrReady = WM_APP + 18;
inline constexpr UINT ocrPaneUpdate = WM_APP + 20;
inline constexpr UINT ocrPaneClose = WM_APP + 21;
inline constexpr UINT diskRegionWritten = WM_APP + 23;
inline constexpr UINT exportFinished = WM_APP + 24;
inline constexpr UINT sourceRevisionReady = WM_APP + 25;
inline constexpr UINT livePhotoReady = WM_APP + 30;
inline constexpr UINT liveClipReady = WM_APP + 31;
inline constexpr UINT liveClipClosed = WM_APP + 32;
inline constexpr UINT smokeSetEmbeddedIcc = WM_APP + 33;
inline constexpr UINT smokeSnapshotCanvas = WM_APP + 34;
inline constexpr UINT titlePaintReady = WM_APP + 36;
inline constexpr UINT smokeTitlePointer = WM_APP + 37;
inline constexpr UINT rotateSaved = WM_APP + 38;

inline bool hasLongAspect(Point size) { return size.x > 0 && size.y >= size.x * 2.5f; }

inline constexpr int borderlessTitleHoverDip = 26;
inline constexpr int borderlessTitleHeightDip = 32;
inline constexpr int borderlessMinWidth = 248, borderlessMinHeight = 132;
inline constexpr int frameLockButton = 3101, frameExitButton = 3102;
inline constexpr std::uintmax_t MiB = 1024 * 1024;
inline constexpr auto archivePreviewLimit = 8 * MiB;
inline constexpr wchar_t mainClass[] = L"IppView.Viewer";
inline constexpr wchar_t canvasClass[] = L"IppView.Canvas";
inline constexpr wchar_t firstFrameClass[] = L"IppView.FirstFrame";
inline constexpr wchar_t toolbarClass[] = L"IppView.Toolbar";
inline constexpr wchar_t borderlessScrollClass[] = L"IppView.BorderlessScroll";
inline constexpr wchar_t borderlessTitleClass[] = L"IppView.BorderlessTitle";
inline constexpr wchar_t appName[] = L"IppView";
inline constexpr wchar_t viewerTitle[] = L"IppView 图片查看器";

struct Tool {
    Command command;
    const wchar_t* name;
    Glyph glyph;
    int gapBefore{};
};

inline constexpr std::array toolbar{
    Tool{Open, L"打开文件", Glyph::OpenFile},
    Tool{Previous, L"上一张", Glyph::Previous, 10}, Tool{Next, L"下一张", Glyph::Next},
    Tool{ZoomOut, L"缩小", Glyph::Minus, 13}, Tool{ZoomIn, L"放大", Glyph::Plus},
    Tool{Fit, L"适应窗口", Glyph::Fit}, Tool{Actual, L"实际大小", Glyph::Actual},
    Tool{RotateLeft, L"向左旋转", Glyph::RotateLeft, 13},
    Tool{RotateRight, L"向右旋转", Glyph::RotateRight},
    Tool{ToggleThumbnails, L"目录缩略图带", Glyph::Thumbnails, 13},
    Tool{Options, L"设置", Glyph::Settings, 16},
    Tool{SlideShow, L"播放幻灯片", Glyph::Play},
    Tool{ImageInfo, L"图片信息", Glyph::Info},
    Tool{Fullscreen, L"全屏", Glyph::Fullscreen},
};

inline constexpr std::array galleryCaption{
    Tool{RotateLeft, L"向左旋转", Glyph::RotateLeft},
    Tool{RotateRight, L"向右旋转", Glyph::RotateRight},
    Tool{DeletePicture, L"删除图片", Glyph::Delete},
    Tool{PrintPicture, L"打印图片", Glyph::Print},
    Tool{SharePicture, L"分享", Glyph::Share},
};

inline constexpr int zoomSliderMax = 1000;

inline constexpr std::array captionCommands{CaptionMinimize, CaptionMaximize, Exit};
inline constexpr std::array captionNames{L"最小化", L"最大化", L"关闭窗口"};
inline constexpr std::array captionHits{HTMINBUTTON, HTMAXBUTTON, HTCLOSE};

struct Palette : ChromePalette {
    OverviewStyle overview;
    COLORREF prompt, promptHint;
};

inline constexpr Palette light{lightChrome,
    {RGB(250, 250, 251), RGB(208, 213, 220), RGB(0, 98, 187)}, RGB(83, 83, 83), RGB(101, 101, 101)};
inline constexpr Palette dark{darkChrome,
    {RGB(36, 36, 36), RGB(65, 65, 65), RGB(89, 179, 255)}, RGB(185, 185, 185), RGB(157, 157, 157)};

inline constexpr std::uint64_t ippStillCpuCacheBudget = 48ull * MiB;
inline constexpr std::uint64_t ippStillGpuDetailBudget = nativeRegionByteLimit * 3;

enum class IppStillDetailLayer { None, Active, Gpu, Cpu, Native, Decode };

struct IppStillDetailKey {
    std::uint64_t epoch{};
    DetailRegion detail;
    bool embeddedIcc{}, linear{};
    bool operator==(const IppStillDetailKey&) const = default;
};

struct IppStillCachedDetail {
    IppStillDetailKey key;
    std::uint64_t generation{}, bytes{};
    std::shared_ptr<const PixelBuffer> pixels;
};

struct IppStillDetailIntent {
    DetailRegion needed;
    Rect frame;
    float scale{};
    int turns{};
    bool flipX{}, flipY{};
    bool operator==(const IppStillDetailIntent&) const = default;
};

struct IppStillDetailDiagnostics {
    std::uint64_t submitted{}, cancelled{}, completed{}, staleDiscarded{}, discardedAfterUpload{}, staleSubmitted{};
    std::uint64_t activeHits{}, gpuHits{}, cpuHits{}, nativeHits{}, decodes{};
    std::uint64_t interaction{}, presentedInteraction{}, cpuPeak{}, gpuPeak{};
    unsigned pendingPeak{};
    double interactionMs{}, workMs{};
    Clock::time_point submittedAt{}, uploadStartedAt{}, uploadedAt{};
    IppStillDetailLayer layer{};
};

void fill(HDC dc, const RECT& rect, COLORREF color);
void drawText(HDC dc, HFONT font, COLORREF color, const wchar_t* text, RECT rect, UINT flags);
std::wstring fileSize(std::uintmax_t bytes);
Paths fileDropPaths(HDROP drop);
COLORREF readingPanelBackground(bool darkTheme, bool highContrast);
const char* ippStillDetailLayerName(IppStillDetailLayer layer);

class App {
public:
    App(GraphicsPreference graphics, bool jpegQuarterPreview, bool archivePreRender)
        : graphicsPreference_(graphics), jpegQuarterPreview_(jpegQuarterPreview), archivePreRender_(archivePreRender) {}
    int runMessageLoop();
    void prepareStartup(bool startupImage, bool diagnostics, ViewerCpuBudget budget);
    bool init(HINSTANCE instance, bool diagnostics);
    void open(fs::path file, OpenOptions options = {});
    void drop(Paths paths);
    void startSmoke(SmokeOptions options, const Paths& paths);
    void sizeSmokeCanvas();
    void beginDropHover();
    void endDropHover();
    int restoreViewerPlacement(int show);

    static LRESULT CALLBACK mainProc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK canvasProc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK firstFrameProc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK toolbarProc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK borderlessScrollProc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK borderlessTitleProc(HWND window, UINT message, WPARAM wp, LPARAM lp);

private:
    friend struct AppChecks; // build-kit/check_core_review.cpp
    HWND window{}, canvas{};
    int smokeExit{};
    bool shuttingDown_{};
    void checkSmoke();
    void submitForeground(PreviewRequest foreground, bool preserveView);
    void applyImage();
    void applyQuickImage();
    void requestGainMap();
    void applyGainMap(CompletedPreview& completed);
    void applyCachedPng();
    void applyFolder();
    void applyDetail();
    void command(Command command);
    bool key(const MSG& message);
    void compareSdr(UINT key);
    bool showingPreviewNotice() const;
    bool nextMessage(MSG& message);
    void wheel(int delta, bool ctrl, Point pointer);
    void layout(bool resizeWindow = false);
    void paintCanvas(HDC dc);
    CanvasMotion canvasMotion() const;
    bool drawCanvas(std::optional<POINT> layeredOrigin = {}, ResizeCanvas output = {});
    void framePresented(float opacity);
    void paintCanvasFallback(HDC dc, RECT rect);
    void paintChrome(HDC dc, std::optional<RECT> proposed = {});
    void paintButton(HWND button, HDC dc);
    void paintButton(HWND button, HDC dc, RECT rect);
    void mouseDown(Point point);
    void mouseMove(Point point);
    void mouseUp();
    void updateTheme();
    void updateDisplayProfile(bool force = false);
    void syncCanvasComposition();
    HWND canvasWindow() const { return renderer_ && renderer_->transparent() ? window : canvas; }
    void invalidateCanvas() const { if (canvas) InvalidateRect(canvasWindow(), nullptr, FALSE); }
    bool canvasChecker() const;
    void updateShortcutLabels();
    void dpiChanged();
    void menu(POINT point, bool quick = false);
    void trackMenu(HMENU menu, POINT point, bool alignRight = false);

    GraphicsPreference graphicsPreference_;
    const bool jpegQuarterPreview_;
    const bool archivePreRender_;
    using VisionWorker = LatestWorker<VisionRequest, VisionResult>;
    using ImageWorker = PreviewCache::Worker;
    using CachedPngWorker = LatestWorker<CachedPngRequest, DecodedPreview>;
    using GraphicsWorker = LatestWorker<GraphicsRequest, GraphicsDevice>;
    using FolderWorker = LatestWorker<FolderRequest, FolderResult>;
    using ArchiveWorker = LatestWorker<ArchiveScanRequest, ArchiveScanResult>;
    using ArchiveExtractWorker = LatestWorker<ArchiveExtractRequest, ArchiveStatus>;
    using ExportWorker = LatestWorker<FullPictureExport, ExportResult>;
    using RotateSaveWorker = LatestWorker<RotateSaveRequest, RotateSaveResult>;
    using SourceRevisionWorker = LatestWorker<SourceRevisionRequest, std::optional<SourceRevision>>;
    using DetailWorker = LatestWorker<RegionRequest, RegionResult>;
    using PngCacheWorker = LatestWorker<PngCacheRequest, std::shared_ptr<PngRowCache>>;
    using DiskCacheWorker = LatestWorker<DiskCacheWrite, bool>;
    using AnimationWorker = LatestWorker<AnimationRequest, AnimationFrame>;
    std::unique_ptr<Renderer> renderer_;
    std::unique_ptr<NavigatorWindow> navigator_;
    std::unique_ptr<ImageWorker> images_;
    std::unique_ptr<ImageWorker> quickImages_;
    std::unique_ptr<CachedPngWorker> cachedPngWorker_;
    std::unique_ptr<GraphicsWorker> graphics_;
    std::optional<GraphicsDevice> preparedGraphics_;
    PreviewHandoff handoff_;
    std::optional<DecodedPreview> quickFitPreview_;
    HMONITOR graphicsMonitor_{};
    bool graphicsPending_{}, dropHover_{}, fileDialogOpen_{};
    std::unique_ptr<FolderWorker> folders_;
    std::unique_ptr<DetailWorker> details_;
    std::unique_ptr<PngCacheWorker> pngCache_;
    std::unique_ptr<DiskCacheWorker> diskPreviewWriter_, diskRegionWriter_;
    std::optional<DiskCacheWrite> pendingDiskPreview_;
    std::unique_ptr<AnimationWorker> animationWorker_;
    std::unique_ptr<AnimationBar> animationBar_;
    std::unique_ptr<ThumbnailStrip> thumbnailStrip_;
    std::array<HWND, toolbar.size()> buttons_{};
    std::array<HWND, galleryCaption.size()> galleryButtons_{};
    std::array<std::wstring, toolbar.size()> toolLabels_;
    std::wstring browseFeedback_;
    bool menuLoop_{}, dropCue_{}, toolbarHiding_{};
    ULONGLONG toolbarFadeAt_{};
    BYTE toolbarAlpha_{};
    int toolbarTop_{};
    HWND overflowBottom_{}, overflowAlbum_{}, canvasOpen_{}, canvasPaste_{}, canvasLocate_{}, canvasRead_{};
    ULONGLONG resizeCueLastSeen_{};
    float resizeCueOpacity_{};
    HWND bar_{}, zoomSlider_{}, tooltips_{}, captionPin_{}, captionMore_{}, pressedCaption_{};
    HWND firstFrame_{};
    std::shared_ptr<const PixelBuffer> firstFramePixels_;
    std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(&DeleteObject)> firstFrameAlphaBitmap_{nullptr, DeleteObject};
    std::optional<Image> cachedPngSource_;
    Point firstFrameImageSize_{};
    std::array<HWND, captionCommands.size()> captionButtons_{};
    std::array<ChromeControlPlacement, galleryCaption.size() + captionCommands.size() + 3> captionLayout_{};
    std::array<ChromeControlPlacement, toolbar.size() + 2> bottomLayout_{};
    HWND resizeFocus_{};
    int captionHeight_{}, captionPinLeft_{};
    int galleryCaptionRight_{};
    HWND outsideTitle_{}, insideTitle_{}, bottomGrip_{}, readingPanel_{}, readingPopup_{}, readingTooltip_{}, readingReminder_{}, readingActivePanel_{};
    struct ReadingButtons {
        HWND width{}, lock{}, borderless{}, exit{};
    } readingButtons_;
    std::array<HWND, 3> visionButtons_{};
    HWND hdrButton_{};
    HWND folderSortButton_{};
    int readingGroupStart_{};
    std::shared_ptr<const PixelBuffer> visionPreview_;
    std::unique_ptr<VisionWorker> qrWorker_, ocrWorker_;
    std::vector<VisionItem> qrResults_, ocrWords_;
    OcrSidePane ocrPane_;
    int ocrDockWidth_{};
    bool ocrLayoutQueued_{};
    ImageRegion visionQrArea_{};
    std::weak_ptr<const PixelBuffer> visionQrPreview_;
    std::optional<size_t> qrVisible_, visionAnchor_, visionEnd_, visionChapterPage_, ocrChapterPage_, visionCropPage_;
    bool visionCrop_{};
    std::optional<Point> visionCropStart_;
    Rect visionCropBox_{};
    bool visionSelecting_{}, visionOcrPending_{}, visionOpenQr_{};
    bool presentingVision_{};
    HWND hovered_{};
    HFONT font_{}, titleFont_{}, metaFont_{}, headingFont_{};
    float dpi_ = 1;
    Palette colors_ = light;
    HMONITOR displayMonitor_{};
    UINT compareSdr_{}; // Held virtual key, independent of modifier release order.
    bool hdrRequested_{};
    fs::path displayProfile_;
    bool systemDisplayColor_{};
    COLORREF canvasInk_{}, canvasHint_{};
    bool highContrast_{};
    bool darkMode_{};
    ViewerCpuBudget cpuBudget_;
    bool limitedCpu_{};
    bool registeredDropTarget_{};
    bool loading_{}, scanning_{};
    bool holdBrowseFrame_{};
    bool selectingFolder_{};
    bool folderScanDeferred_{};
    bool browseAhead_{};
    bool fullscreen_{}, borderless_{}, dragging_{}, seeking_{}, externalOverview_{}, movingOverview_{}, overviewMoved_{};
    bool liveResize_{}, sizingFrame_{};
    std::optional<std::pair<Point, View>> resizeZoomStart_;
    bool titleRevealed_{}, revealBottom_{}, frameLocked_{};
    Point borderlessFit_{};
    bool resizingToPicture_{};
    BYTE titleOpacity_{}, titleFadeFrom_{}, presentedTitleAlpha_{};
    HWND presentedTitle_{};
    bool presentedTitleAbove_{};
    UINT titleTimerPeriod_{};
    std::optional<POINT> smokeTitlePointer_;
    DibSurface titleSurface_;
    bool titlePaintQueued_{};
    ULONGLONG lastTitleHover_{}, titleFadeAt_{};
    std::optional<POINT> windowDragOffset_;
    POINT windowDragStart_{};
    fs::path configPath_;
    RECT normalWindowBounds_{};
    bool trackViewerPlacement_{}, restoringViewerPlacement_{};
    void saveViewerPlacement();
    Preferences prefs_, appliedPrefs_, savedPrefs_;
    std::unique_ptr<SettingsWindow> settings_;
    UpdateSession updates_;
    UpdateBubble updateBubble_;
    Clock::time_point updateFirstIdle_{}, noticeTick_{};
    std::chrono::milliseconds noticeLeft_{};
    HWND updateOwner_{};
    void scheduleUpdateCheck();
    void updateAction(UpdateAction action, HWND owner, bool automatic = false);
    void refreshUpdates();
    void updateTick();
    void layoutUpdateBubble();
    void chooseUpdateBubble(BubbleChoice choice);
    ImageEditor editor_;
    StyledContextMenu* activeContextMenu_{};
    int wheelRemainder_{};
    Point dragLast_{}, overviewGrab_{};
    WINDOWPLACEMENT placement_{sizeof(WINDOWPLACEMENT)};
    LONG_PTR savedStyle_{};
    View view_{};
    std::optional<View> savedView_, beforeWidth_, savedBeforeWidth_, beforeReading_;
    std::optional<double> readingTarget_;
    std::unique_ptr<Webtoon> webtoon_;
    std::optional<ReadingHistory> history_;
    std::optional<FileRevision> progressSource_;
    std::optional<ReadingMark> resumeChapter_;
    std::uint64_t progressEpoch_{};
    enum class ProgressSave { Idle, Pending, Retry };
    ProgressSave progressSave_{};
    bool offerProgress_{}, wholeChapter_{};
    std::vector<ReadingTileDraw> webtoonDraw_;
    std::optional<float> webtoonWidth_;
    std::wstring webtoonTitle_;
    bool skipAutoReading_{}, openingDefaultWebtoon_{};
    HWND borderlessScroll_{};
    RECT scrollThumb_{};
    bool scrollHover_{};
    std::optional<float> readingGrab_;
    ULONGLONG lastReadingTick_{};
    bool carryReading_{}, readingCheckPending_{}, readingHint_{}, readingLocked_{};
    HWND readingMenuOpen_{};
    HWND readingHover_{}, readingTipOwner_{};
    std::optional<POINT> readingTipSuppressedAt_;
    ULONGLONG readingHoverAt_{}, readingTipFadeAt_{}, readingTipSwitchUntil_{};
    ULONGLONG readingRevealAt_{}, readingLeftAt_{}, readingDirectAt_{};
    BYTE readingBodyAlpha_{255};
    std::optional<Point> readingToolGrab_, readingDragCenter_;
    RECT readingPanelBounds_{};
    POINT readingReminderTip_{};
    std::optional<Rect> readingNavigatorBounds_;
    bool readingExpanded_{}, readingRevealBlocked_{};
    HWND readingKeyboardFocus_{};
    ULONGLONG readingReminderUntil_{};
    bool readingPaintQueued_{}, readingReminderPressed_{};
    std::shared_ptr<const PixelBuffer> clipboardSource_;
    Image image_;
    PreviewCache previewCache_;
    ULONGLONG preloadNativeUntil_{};
    fs::path current_, folder_;
    ArchiveImage activeArchive_;
    std::unique_ptr<ArchiveWorker> archiveWorker_;
    std::unique_ptr<ArchiveExtractWorker> archiveExtractWorker_;
    std::unique_ptr<ExportWorker> exportWorker_;
    std::unique_ptr<RotateSaveWorker> rotateSaveWorker_;
    std::optional<RotateSaveRequest> pendingRotateSave_;
    std::deque<RotateSaveRequest> rotateSaveQueue_;
    std::shared_ptr<WinHandle> rotateSaveDone_;
    fs::path rotateSaveActivePath_;
    bool rotateSaveInFlight_{};
    bool retryRotateSaveAfterLoad_{};
    std::unique_ptr<SourceRevisionWorker> sourceRevisionWorker_;
    std::optional<SourceRevision> sourceRevision_, pendingSourceRevision_;
    bool sourceRevisionPending_{};
    void resetSourceRevision();
    void checkSourceRevision();
    void applySourceRevision();
    bool archiveScanning_{}, extractingArchive_{};
    unsigned archiveCodePage_{};
    std::uint64_t archiveEpoch_{};
    ArchiveStatus archiveProblem_{ArchiveStatus::Invalid};
    bool archivePromptQueued_{};
    unsigned page_{};
    Paths files_;
    size_t index_{};
    int browseDirection_ = 1;
    std::int64_t pendingBrowseSteps_{};
    bool awaitingBrowseFrame_{};
    ULONGLONG browseReadyAt_{};
    std::wstring error_;
    std::chrono::duration<double, std::milli> decodeTime_{};
    DecodeTiming decodeTiming_{};
    std::shared_ptr<ArchivePreviewNotice> archivePreview_;
    double archiveThumbnailMs_{};
    double resultDispatchMs_{}, dropGraphicsLeadMs_{};
    Clock::time_point openStart_;
    Clock::time_point graphicsRequestedAt_;
    Clock::time_point lastZoom_;
    // view_ always holds the exact wheel target. Only drawing interpolates,
    // so dropped frames never change a later anchor or request extra crops.
    struct WheelZoom {
        View from, frame;
        Clock::time_point start, sampled, next;
        Clock::duration duration, interval;
        bool zoomIn;
    };
    std::optional<WheelZoom> wheelZoom_;
    // A borderless wheel gesture moves the window as well as the picture.
    // Keep its target separate from the transform of the last sized frame.
    struct FrameZoom {
        float from, target;
        Point screen, pixel;
        Clock::time_point start, next;
        Clock::duration interval;
    };
    std::optional<FrameZoom> frameZoom_;
    void advanceFrameZoom(Clock::time_point now);
    bool wheelFramePending_{};
    WinHandle frameTimer_;
    void ensureFrameTimer();
    Clock::duration panInterval_{};
    Clock::time_point nextPanFrame_{}, armedFrame_{};
    bool panPending_{};
    void panChanged();
    void presentPanFrame(Clock::time_point now);
    Clock::time_point viewMotionUntil_{};
    double presentedMs_{};
    double previewPresentedMs_{}, previewHandoffMs_{};
    double quickFitDecodeMs_{};
    unsigned quickFitWidth_{}, quickFitHeight_{};
    unsigned cachedPngWidth_{}, cachedPngHeight_{};
    bool pngCacheStarted_{};
    unsigned pngCacheAttempts_{};
    unsigned pngDiskDetailMisses_{}, diskDetailHits_{};
    bool diskPreviewHit_{};
    bool animationPlaying_{}, animationEnded_{}, animationRequestPending_{};
    unsigned animationIndex_{}, animationDelay_{};
    std::uint64_t animationSession_{};
    Clock::time_point animationDue_{};
    std::optional<AnimationFrame> pendingAnimationFrame_;
    std::optional<unsigned> animationSeekTarget_;
    size_t decodedBytes_{};
    std::optional<PendingDetail> pendingDetail_;
    std::shared_ptr<JpegDetailCache> jpegDetail_;
    std::optional<DetailRegion> activeDetail_;
    std::optional<ImageRegion> lastDetailView_;
    ImageRegion readingBand_{};
    std::shared_ptr<const PixelBuffer> readingPixels_;
    Clock::time_point detailBlendStart_{};
    RECT infoLabel_{}, zoomLabel_{};
    HWND zoomInput_{}, liveVideo_{};
    std::optional<LivePhoto> livePhoto_;
    std::unique_ptr<LatestWorker<LivePhotoProbe, std::optional<LivePhoto>>> liveProbe_;
    std::unique_ptr<LatestWorker<LiveClipRequest, std::shared_ptr<LiveClip>>> liveClip_;
    bool liveClipPreparing_{};
    bool liveAutoplay_{};
    std::array<int, 5> barDividers_{};
    unsigned barDividerCount_{};
    bool slideshow_{};
    FileSharing fileSharing_;
    bool toolbarVisible_{};
    bool trackingCanvas_{};
    std::optional<Point> edgePointer_;
    std::optional<unsigned> pressedEdge_;
    std::array<float, 2> edgeOpacity_{}, edgeTarget_{};
    SmokeOptions smoke_;
    bool smokeResizeCapture_{};
    FILE* smokeDetailEvents_{};
    std::uint64_t smokeFrameCount_{};
    std::uint64_t smokeJpegDetailRequests_{};
    unsigned smokeReadingFrames_{}, smokeReadingCovered_{}, smokeReadingRequests_{};
    double smokeReadingOffset_{}, smokeReadingDecodeMs_{};
    bool smokePreviewReused_{};
    std::optional<DetailRegion> smokeBgraRegion_;
    IppStillDetailStatus ippStillDetailStatus_{};
    bool ippStillDetailReusedSource_{};
    std::uint64_t ippStillDetailEpoch_{}, ippStillUploadedEpoch_{};
    std::uint64_t ippStillCpuBytes_{};
    std::vector<IppStillCachedDetail> ippStillCpuDetails_;
    IppStillDetailDiagnostics ippStillDetailStats_;
    std::optional<IppStillDetailIntent> ippStillDetailIntent_;
    Clock::time_point ippStillDetailIntentAt_{};
    IppStillDetailLayer ippStillInteractionLayer_{};
    std::uint64_t smokeSubmittedDetailGeneration_{}, smokePresentedDetailGeneration_{};
    SIZE smokeFrameSize_{};
    Clock::time_point smokeDeadline_;
    Clock::time_point smokeDetailStart_;
    Clock::time_point smokeDisplayChange_{};
    double smokeDisplayFrameMs_{};
    double smokeDetailMs_{};
    bool smokeDetailRequested_{}, detailPresented_{};

    int dip(int value) const { return static_cast<int>(std::lround(value * dpi_)); }
    bool hasImage() const { return renderer_ && renderer_->hasImage(); }
    bool canOutputHdr() const;
    bool showHdrSwitch() const;
    void setHdrRequested(bool enabled);
    PictureSource pictureSource() const { return {hasImage(), !current_.empty(), bool(activeArchive_)}; }
    bool hasSourceFile() const { return pictureSource().hasFile(); }
    bool canExtractArchiveItem() const {
        return activeArchive_ && canExtractOriginal(loading_, extractingArchive_, [&] {
            return activeArchive_.item().status == ArchiveStatus::Ok;
        });
    }
    size_t collectionSize() const { return activeArchive_ ? (picks_.filtered ? picks_.archiveRanks.size() : activeArchive_.archive->images.size()) : files_.size(); }
    std::wstring pictureFilename() const;
    DecodeRequest collectionRequest(size_t index) const;
    DecodeRequest currentRequest() const;
    void openCollectionIndex(size_t index, unsigned page = 0);
    std::optional<size_t> matchingRawJpegIndex() const;
    void requestArchive(fs::path path, unsigned codePage = 0, std::int64_t selectPosition = -1,
                        ArchiveSecret password = {});
    void promptCurrentArchive(bool manual = false);
    void applyArchive();
    void cancelArchiveScan();
    void applyArchiveExtract();
    Point canvasSize() const;
    Point imageSize() const { return {static_cast<float>(image_.width), static_cast<float>(image_.height)}; }
    Point wheelPoint(LPARAM coordinates) const;
    bool inWebtoon() const { return webtoon_ && webtoon_->active(); }
    bool reading() const { return inWebtoon() || view_.mode == ZoomMode::Reading; }
    bool isPhotoshopReading() const {
        return !inWebtoon() && view_.mode == ZoomMode::Reading &&
               (image_.regionDecoder == RegionDecoder::Photoshop || image_.photoshopSource != PhotoshopSource::None);
    }
    bool canStartWebtoon() const;
    bool commandAvailable(Command id) const {
        if (id == WebtoonReading && picks_.filtered) return false;
        if (id >= ComparePin && id <= InspectPixel && inWebtoon()) return false;
        if (compare_.bitmap && compare_.activeA()) {
            switch (id) {
            case TogglePick: case ImageInfo: case DeletePicture: case RenamePicture: case EditPicture:
            case ExportPicture: case SaveOriginal: case CompressPicture: case CopyPicture: case CopyOriginal:
            case CopyResolution: case CopyName: case CopyFullPath: case CopyDirectory: case SharePicture:
            case ShareWithWindows: case PrintPicture: case DesktopPicture: case FileLocation: case OpenWith:
            case RotateLeft: case RotateRight: case FlipHorizontal: case FlipVertical: case InspectPixel:
            case ScanQr: case RecognizeText: case RecognizeRegion: return false;
            default: break;
            }
        }
        if (id == CompressPicture && (!prefs_.compressionEnabled || !hasImage() || loading_ || exportWorker_ ||
            current_.empty() || image_.previewOnly() || image_.animationFrames > 1 || image_.fileBytes < 2)) return false;
        return CommandMode{bool(activeArchive_), inWebtoon()}.allows(id);
    }
    void appendCommandItem(HMENU parent, Command id, const wchar_t* translated, bool enabled, bool marked) const;
    void beginWebtoon(bool automatic = false);
    void leaveWebtoon(bool openSelected);
    void applyWebtoonLayout();
    void reorderWebtoon();
    void syncWebtoonGeometry(bool keepCenter = false);
    void syncWebtoonPosition();
    float activeWebtoonPageWidth() const;
    double readingOffset() const;
    double readingLimit() const;
    void setReadingOffset(double offset);
    void considerReading(const Image& image, bool ready);
    void beginReading(Point image);
    void endReading();
    void resetProgress();
    void loadReadingProgress(bool offer, bool wholeChapter);
    std::optional<ReadingKey> progressKey(bool chapter) const;
    std::optional<ReadingMark> readingMark() const;
    void restoreChapterProgress();
    void scheduleProgress();
    void flushProgress(bool fromTimer = false);
    void clearProgress(Command action);
    void layoutReadingHint();
    auto readingTools() const {
        return std::array{visionButtons_[0], visionButtons_[1], visionButtons_[2], hdrButton_,
                          folderSortButton_, canvasRead_, readingButtons_.width, readingButtons_.lock,
                          readingButtons_.borderless, readingButtons_.exit};
    }
    bool showsReadingGrip() const {
        return readingActivePanel_ && !readingExpanded_ && !visionCrop_ &&
               (reading() || prefs_.readingTools != ReadingToolsMode::Timed);
    }
    bool canSortFolder() const;
    void openFolderSort();
    void dismissReadingHint();
    void updateReadingUi();
    Rect readingToolsArea() const;
    std::pair<Point, ReadingEdge> readingDock() const;
    Rect readingGripBounds() const;
    Rect readingStripBounds(int width, int height) const;
    void positionReadingPanel(HWND panel, Rect bounds);
    void moveReadingTools(HWND panel, POINT client);
    void finishReadingDrag(bool save);
    void setReadingExpanded(bool expanded);
    void suppressReadingReveal();
    bool focusReadingTool(bool reverse);
    void hideReadingTooltip(bool suppress = false);
    void showReadingTooltip(HWND button, bool animate);
    std::wstring readingTooltipText(HWND button) const;
    bool isReadingButton(HWND button) const;
    void clearVision(bool retainPreview = false);
    void queueOcrLayout();
    void placeOcrPane();
    void hideOcrPane();
    int ocrPaneWidth(int width) const;
    void scheduleVision();
    std::optional<VisionRequest> visionInput(std::optional<ImageRegion> area, bool preferRegion,
                                             std::optional<size_t> page = {}) const;
    void startVision(bool ocr, bool manual, std::optional<ImageRegion> region = {}, std::optional<size_t> page = {});
    void beginVisionCrop();
    bool cancelVisionCrop();
    Rect visionCropBounds() const;
    bool pressVisionCrop(Point point);
    void moveVisionCrop(Point point);
    void finishVisionCrop(Point point);
    void applyVision(bool ocr);
    void showQr();
    bool endVisionSelection();
    Rect visionRect(Rect source, const WebtoonVisionPage* chapter) const;
    std::optional<size_t> visionWordAt(Point position) const;
    std::wstring selectedVisionText() const;
    std::vector<VisionMark> visionMarks() const;
    void hideReadingReminder();
    void placeReadingBubble(HWND& bubble, HWND button, const std::wstring& text, bool reminder, BYTE alpha);
    void presentReadingOverlay(HWND overlay, BYTE alpha, HDC print = nullptr, FILE* snapshot = nullptr);
    void invalidateReadingOverlay();
    int readingControlsTop() const { return dip(borderless_ ? 38 : 12); }
    void paintReadingPanel(HDC dc, RECT rect);
    void openReadingWidths();
    void chooseReadingWidth(ReadingWidth width);
    void setReadingWidth(ReadingWidth width);
    void saveReadingWidth();
    float readingBottom() const;
    std::optional<ReadingScrollbar> readingScrollbar() const;
    void stopReadingScroll();
    void scrollReading(double amount, bool smooth);
    void tickReadingScroll();
    bool pressReadingScrollbar(Point point);
    bool dragReadingScrollbar(Point point);
    bool releaseReadingScrollbar();
    std::optional<Overview> overview() const;
    bool wantsNavigator() const;
    void syncNavigator();
    void moveOverview(Point point);
    ImageRegion visibleSource(Point viewport) const;
    ImageRegion sourceRegion(Rect client, Point viewport, const WebtoonVisionPage* chapter = nullptr) const;
    float previewDensity() const;
    bool expensivePngDetail() const;
    bool viewInMotion() const { return viewMotionUntil_ != Clock::time_point{}; }
    bool deferProgressiveDetail() const { return image_.progressiveJpeg && !reading() && viewInMotion(); }
    bool panHeld() const { return viewMotionUntil_ == Clock::time_point::max(); }
    void beginViewMotion();
    bool cancelViewMotion();
    void finishViewMotion();
    void scheduleDetail(UINT delay = 0, bool allowLarge = true);
    RegionRequest regionRequest(ImageRegion area) const;
    void activateCachedDetail(DetailRegion region, IppStillDetailLayer layer);
    void queueDetail(DetailRegion requested, DetailRegion needed, ImageRegion visible,
                     DetailPlanFlags flags, bool cachedRows, UINT delay);
    void clearIppStillDetailCache();
    bool ippStillSourceCurrent() const;
    void invalidateIppStillSource();
    bool reuseIppStillCpuDetail(DetailRegion requested, DetailRegion needed, bool moving);
    void cacheIppStillCpuDetail(const RegionRequest& request, DetailRegion detail, PixelBuffer pixels);
    bool uploadDetail(const PixelBuffer& pixels, DetailRegion detail, std::uint64_t generation);
    void noteIppStillDetailIntent(DetailRegion needed, float scale, bool moving);
    void presentIppStillDetail();
    void schedulePngCache();
    void cancelPngCache();
    void clearSourceCaches();
    DiskCacheOptions configuredDiskCache() const;
    void submitDiskWrite(DiskCacheWrite write, bool region = false);
    void applyPngCache();
    void startAnimation();
    void stopAnimation();
    void animationAction(AnimationAction action, unsigned index);
    void seekAnimation(unsigned index, bool play = false);
    void syncAnimationBar();
    bool presentAnimationFrame(AnimationFrame& frame);
    void requestAnimationFrame(std::optional<unsigned> target = {});
    void applyAnimationFrame();
    void advanceAnimation();
    void requestDetail();
    void cancelDetailRequest();
    void clearDetail(bool retain = false);
    void invalidateBar();
    void layoutToolbar(int width, int height);
    void setSlideshow(bool playing);
    float currentZoom() const;
    void setSliderZoom(int position);
    RECT zoomTrack() const;
    RECT zoomTrack(RECT client) const;
    void paintZoomSlider(HDC dc);
    void paintZoomSlider(HDC dc, RECT client);
    bool thumbnailStripVisible() const;
    bool canShowThumbnailStrip() const { return !inWebtoon() && collectionSize() != 0 && !fullscreen_ && !borderless_ && !IsIconic(window); }
    void updateThumbnailStrip();
    bool overlayToolbar() const { return fullscreen_ || (prefs_.toolbar == ToolbarMode::Overlay &&
                                        !(thumbnailStripVisible() && prefs_.pinThumbnails)); }
    void showOverlayToolbar();
    void hideOverlayToolbar();
    void seek(Point point);
    void seekTarget(Point target);
    void choose();
    void navigate(std::int64_t steps);
    void cancelQueuedBrowse();
    void scheduleQueuedBrowse();
    void finishBrowseFrame();
    bool deferGraphicsForPreview() const;
    void startGraphics(bool diagnostics = false);
    void cancelGraphicsPreparation();
    void cancelQuickImage();
    void showQuickImage(DecodedPreview preview);
    void completeImage(CompletedPreview completed);
    void applyGraphics();
    void commitImage(CompletedPreview completed, bool graphicsAvailable = true);
    void showFirstFrame(const DecodedPreview& decoded, bool allowAlpha = false);
    void hideFirstFrame();
    void paintFirstFrame(HDC dc);
    std::optional<size_t> adjacentIndex(int step) const;
    DecodeRequest previewRequest(const fs::path& file, unsigned page, bool preserveView = false) const;
    void rememberPreview(DecodeRequest request, DecodedPreview preview, bool preload,
                         std::optional<PreviewTexture> texture = {});
    void releasePreloadedNative();
    void schedulePreload();
    void preloadAdjacent();
    const View& displayView() const { return wheelZoom_ ? wheelZoom_->frame : view_; }
    void advanceWheelZoom(Clock::time_point now);
    void zoom(float multiplier, Point point, int wheelDelta = 0);
    void setMode(ZoomMode mode);
    void toggleFullscreen();
    void toggleBorderless();
    bool fitBorderlessFrame(float requestedScale = 0, std::optional<Point> anchor = {});
    Rect borderlessPicture() const;
    bool sizeBorderlessFrame(WPARAM edge, RECT& frame) const;
    void hoverBorderless(Point point);
    void toggleFrameLock();
    void saveWindowState();
    void restoreWindow();
    void updateFrameCorners();
    bool usesCompactFrame() const { return !highContrast_ && !fullscreen_ && !borderless_; }
    bool paintsResizeChrome() const { return liveResize_ && (roundedDragCanvasSize_ || roundedDragActive_); }
    void layoutResizeChrome();
    void layoutCaption(int proposedWidth = 0);
    void paintCaption(HDC dc, int proposedWidth = 0);
    bool presentRoundedDrag(const RECT& bounds);
    ChromeSurface roundedDragFrame_;
    std::optional<RECT> resizeBackdrop_;
    bool paintResizeBackdrop(HDC dc) const;
    void restoreResizeFrame();
    void scaleWithWindow(Point before, Point after);
    bool dragFallback_{};
    std::optional<Point> roundedDragCanvasSize_;
    bool roundedDragActive_{}, submittingRoundedDrag_{}, dragToolbarVisible_{};
    std::array<ChromeControlPlacement, 3> canvasActions(RECT area) const;
    void layoutCanvasActions();
    void paintDropCue(HDC dc, RECT rect);
    void updateResizeCue();
    void showBrowseFeedback(const wchar_t* text);
    void startToolbarFade(bool hide);
    void tickToolbarFade();
    int resizeBorder() const;
    HWND captionButton(WPARAM hit) const;
    void releaseCaptionButton(const POINT* screen);
    void updateBorderlessTitle(bool repaint = false);
    void invalidateBorderlessTitle();
    bool presentBorderlessTitle(HWND title, BYTE alpha, bool repaint, bool above);
    struct TitleLayout { RECT bounds; bool above; };
    TitleLayout borderlessTitleLayout(POINT origin, bool bottom) const;
    bool setTitleTimer(UINT period);
    bool overOutsideTitle(POINT cursor) const;
    void updateBorderlessScroll();
    bool borderlessScrollEligible(Point oriented) const;
    void syncBorderlessText();
    void revealBorderlessTitle(bool bottom = false);
    void hideBorderlessTitle();
    void tickBorderlessTitle();
    void setTitleTarget(bool visible, ULONGLONG now);
    void paintBorderlessTitle(HWND title, HDC dc);
    LRESULT borderlessResizeHit(POINT screen) const;
    void startWindowDrag(POINT screen);
    void moveWindowDrag(POINT screen);
    void stopWindowDrag();
    bool applySettings();
    void openSettings(bool showUpdates = false);
    LRESULT appMessage(UINT message, WPARAM wp, LPARAM lp);
    LRESULT windowMessage(UINT message, WPARAM wp, LPARAM lp);
    LRESULT calculateClientArea(WPARAM wp, LPARAM lp);
    LRESULT nonClientHitTest(WPARAM wp, LPARAM lp);
    void onWindowPosition(UINT flags);
    void onDisplayChange();
    RECT captionRect() const;
    void paintWindowFrame() const;
    void beginResize();
    void endResize();
    void onSize(WPARAM sizeType);
    void onTimer(UINT_PTR id);
    void shutdown();
    // An animated zoom owns its final crop. Other refreshes may request a timed crop.
    void refresh(std::optional<UINT> detailDelay = 0, bool repaintButtons = true);
    void viewportChanged();
    void resetImageView();
    void cancelPreload();
    void cancelPreviewWork();
    void syncButtons();
    void scanAfterFirstFrame();
    void rescanFolderOrder(bool reportExplorerFallback = false);
    bool canNavigate(unsigned side) const;
    std::optional<unsigned> edgeAt(Point point) const;
    void updateEdgePointer(std::optional<Point> point);
    void updateEdgeTargets();
    bool pressEdge(Point point);
    bool releaseEdge(std::optional<Point> point);
    float detailOpacity() const;
    void animateCanvas();
    CompareState compare_;
    void compareCommand(Command id);
    void endCompare();
    void prepareCompare(CanvasAppearance& appearance);
    void compareZoom(float multiplier, Point point, bool wheelInput);
    void compareMode(ZoomMode mode);
    void comparePan(Point delta);
    bool compareActive() const;
    void checkCompare();
    std::wstring compareTitle() const;

    SessionPicks picks_;
    bool canPick() const;
    bool currentPicked() const;
    void togglePick();
    void togglePickedOnly();
    void clearPicks();
    void copyPickedPaths();
    std::vector<PickSource> pickedSources() const;
    void refreshPickedView();
    size_t visibleArchiveRank() const;
    std::wstring pickStatus() const;

    HWND pixelTip_{};
    std::wstring pixelLabel_;
    void toggleInspector();
    void inspectPoint(Point point, bool copy);
    void endInspector();
    std::wstring diagnosticSummary() const;
    void info();
    void save();
    void copy();
    void paste();
    PixelBuffer snapshot() const;
    void editPicture();
    FullPictureExport preparePictureExport() const;
    void compressPicture();
    void outputPicture(Command id);
    void applyPictureExport();
    void scheduleRotateSave();
    void flushRotateSave();
    void submitNextRotateSave();
    void cancelPendingRotateSave();
    void applyRotateSave();
    void drainRotateSaves();
    bool confirmPreviewExport(const PixelBuffer& pixels);
    void prepareFileChange();
    void renamePicture();
    void removePicture();
    void warn(const wchar_t* message) const;
    void reportFileError(std::wstring_view message, DWORD error);
    void freeFonts();
    void beginZoomInput();
    void closeZoomInput(bool apply, bool refocus);
    void resetLivePhoto();
    void probeLivePhoto();
    bool canPlayLivePhoto() const;
    void playLivePhoto();
    static LRESULT CALLBACK zoomInputProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    bool checked(Command command) const;
    void pointerOverToolbar();
    void setToolHover(HWND button);
    static LRESULT CALLBACK toolProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK readingPopupProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK zoomSliderProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
};

} // namespace ippview::viewer
