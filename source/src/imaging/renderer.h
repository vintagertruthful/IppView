#pragma once

#include "image.h"
#include "view.h"

#include <d2d1_1.h>
#include <dwrite.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <array>
#include <optional>

namespace ippview {

struct ChromePalette;

struct ReadingTileDraw {
    Rect destination;
    ID2D1Bitmap1* bitmap{};
    bool failed{};
};

struct VisionMark { Rect rectangle; bool selected{}, qr{}, region{}; };

enum class ReadingEdge { Top, Left, Right, Bottom };
struct ReadingGrip {
    Rect rectangle;
    ReadingEdge edge;
    bool marked{};
    bool operator==(const ReadingGrip&) const = default;
};

struct OverviewStyle {
    COLORREF background{};
    COLORREF border{};
    COLORREF indicator{};
    bool operator==(const OverviewStyle&) const = default;
};

enum class CanvasMotion { Still, Moving, Wheel, Pan };

// Borrowed for exactly one draw on the UI thread. Both panes use the same
// pixel width, even when an odd column is left for the central divider.
inline Point compareViewport(Point canvas, bool split) {
    return {split ? std::max(1.f, std::floor(canvas.x / 2)) : canvas.x, canvas.y};
}

struct ComparisonDraw {
    ID2D1Bitmap1* reference{};
    View view;
    Point source;
    bool split{}, showA{}, leftActive{}, checker{}, managed{};
    std::wstring leftLabel, rightLabel;
};

struct CanvasAppearance {
    COLORREF background{};
    bool checker{}, shadow{};
    bool canvasChecker{};
    UINT titleHoverHeight{};
    bool dropCue{};
    float resizeCueOpacity{};
    std::optional<ReadingScrollbar> readingScrollbar;
    bool webtoon{};
    std::span<const ReadingTileDraw> readingTiles;
    std::span<const VisionMark> visionMarks;
    std::optional<ReadingGrip> readingGrip;
    bool alpha{}, pixels{};
    float dpiScale{1};
    std::optional<Overview> overview;
    OverviewStyle overviewStyle{};
    float detailOpacity{1};
    std::array<float, 2> navigationOpacity{};
    bool dark{}, highContrast{}, manageDisplay{};
    bool liveResize{};
    CanvasMotion motion{CanvasMotion::Still};
    std::optional<ComparisonDraw> comparison;

    bool needsCanvasOverlay() const {
        return !visionMarks.empty() || dropCue || resizeCueOpacity || navigationOpacity[0] || navigationOpacity[1];
    }
    bool hasControls() const { return readingScrollbar || overview || readingGrip; }
};

inline constexpr std::array<std::uint32_t, 2> checkerColors(bool dark) {
    return dark ? std::array{0xff34363cu, 0xff292b31u} : std::array{0xffe7e8ebu, 0xfff4f4f5u};
}

template<class Draw>
void drawImageShadow(Rect image, float dpiScale, Draw&& draw) {
    const float step = std::max(1.0f, std::round(dpiScale * 2));
    image = pixelBounds(image);
    for (int ring = 0; ring < 5; ++ring) {
        const float inside = ring * step;
        const float outside = inside + step;
        const float alpha = (5 - ring) * 0.042f;
        draw(Rect{image.left - outside, image.top - outside, image.right + outside, image.top - inside}, alpha);
        draw(Rect{image.left - outside, image.bottom + inside, image.right + outside, image.bottom + outside}, alpha);
        draw(Rect{image.left - outside, image.top - inside, image.left - inside, image.bottom + inside}, alpha);
        draw(Rect{image.right + inside, image.top - inside, image.right + outside, image.bottom + inside}, alpha);
    }
}

enum class GraphicsPreference { LowPower, System, Warp };

struct GraphicsMemory {
    size_t beforeDevice{};
    size_t afterDevice{};
    size_t afterSwapChain{};
    size_t afterD2D{};
    size_t afterUpload{};
    size_t afterFirstPresent{};
};

struct GraphicsTiming {
    double deviceMs{}, swapChainMs{}, d2dMs{}, uploadMs{}, drawMs{}, presentMs{};
};

struct GraphicsDevice {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    bool warp{};
    size_t beforeBytes{}, afterBytes{};
    double creationMs{};
};

struct DisplayColor {
    bool advanced{}, hdr{};
    float sdrWhite{80}, peakNits{};
    bool operator==(const DisplayColor&) const = default;
};

class Renderer {
public:
    using Bitmap = Microsoft::WRL::ComPtr<ID2D1Bitmap1>;

    explicit Renderer(HWND canvas, GraphicsPreference preference) : canvas_(canvas), preference_(preference) {}
    ~Renderer();
    bool ready() const { return context_ && (swap_ || layeredWindow_) && brush_; }
    static GraphicsDevice createDevice(GraphicsPreference preference, HMONITOR monitor, bool diagnostics);
    bool prepare();
    bool prepare(GraphicsDevice device);
    bool setImage(const PixelBuffer& pixels);
    void setLinearImage(const PixelBuffer& pixels);
    Bitmap uploadReadingTile(const PixelBuffer& pixels) { return upload(pixels); }
    UINT bitmapLimit() { return prepare() ? context_->GetMaximumBitmapSize() : 0; }
    void setFitImage(const PixelBuffer& pixels, Rect destination);
    bool canCacheBitmap() const { return (cacheBitmap_ || warp_) && !linearBitmap_; }
    Bitmap takeBitmap() { return std::move(image_); }
    Bitmap shareStillBitmap() const { return image_; }
    std::uint64_t deviceGeneration() const { return deviceGeneration_; }
    void restoreBitmap(Bitmap bitmap) { image_ = std::move(bitmap); }
    bool updateFrame(const PixelBuffer& pixels);
    PixelBuffer snapshot() const;
    void requestCanvasSnapshot();
    PixelBuffer takeCanvasSnapshot();
    bool setDetail(const PixelBuffer& pixels, DetailRegion location, std::uint64_t generation = 0,
                   std::uint64_t textureBudget = 0, bool keepPrevious = true, bool readingPair = false);
    void releaseReadingPair() { previousDetail_ = {}; }
    bool hasDetail() const { return detail_.bitmap != nullptr; }
    std::uint64_t detailGeneration() const { return detail_.generation; }
    std::uint64_t detailTextureBytes() const { return detail_.bytes() + previousDetail_.bytes() + olderDetail_.bytes(); }
    std::uint64_t detailUploadPeakBytes() const { return detailUploadPeakBytes_; }
    std::optional<DetailRegion> reuseDetail(DetailRegion needed, bool moving);
    void clearDetail() { detail_ = {}; previousDetail_ = {}; olderDetail_ = {}; }
    void suspendDetail();
    void clearImage() {
        clearDetail();
        fitImage_.Reset();
        image_.Reset();
        linearBitmap_.Reset();
        hdrImage_ = linearImageActive_ = floatFailed_ = false;
        hdrTransfer_ = 0;
        sample_.reset();
    }
    bool hasImage() const { return image_.Get() != nullptr; }
    bool usesWarp() const { return warp_; }
    void enableDiagnostics() { diagnostics_ = true; }
    const GraphicsMemory& memory() const { return memory_; }
    const GraphicsTiming& timing() const { return timing_; }
    const std::wstring& adapter() const { return adapter_; }
    bool canUseLayeredCanvas() const;
    bool setLayeredWindow(HWND window);
    bool transparent() const { return layeredWindow_ != nullptr; }
    bool composedPan() const { return pan_.root != nullptr; }
    bool composed() const { return composition_ != nullptr; }
    bool compositionCovers(RECT rect) const {
        return compositionVisible_ && !compositionContentDirty_ &&
               compositionViewport_.cx >= rect.right && compositionViewport_.cy >= rect.bottom;
    }
    void hidePresentation();
    void setDisplayProfile(std::filesystem::path file);
    void setDisplayColor(DisplayColor color) {
        if (displayColor_ != color) floatFailed_ = false;
        displayColor_ = color;
    }
    void setHdrEnabled(bool enabled) { hdrEnabled_ = enabled; }
    bool needsLinearPixels() const { return displayColor_.advanced || hasDisplayProfile(); }
    bool usingLinearImage() const { return linearImageActive_; }
    Point effectivePreviewPixelSize() const {
        auto* bitmap = linearImageActive_ ? linearBitmap_.Get() : image_.Get();
        if (!bitmap) return {};
        const auto size = bitmap->GetPixelSize();
        return {static_cast<float>(size.width), static_cast<float>(size.height)};
    }
    bool usingHdrOutput() const { return floatOutput() && linearImageActive_ && hdrImage_; }
    bool usingHdrToneMap() const { return usingHdrOutput() && sourcePeakNits_ > displayColor_.peakNits; }
    bool hdrRenderFailed() const { return hdrImage_ && (!linearBitmap_ || floatFailed_); }
    const wchar_t* hdrTransfer() const {
        if (!hdrImage_) return L"none";
        return hdrTransfer_ == 16 ? L"PQ" : hdrTransfer_ == 18 ? L"HLG" : L"other";
    }
    bool hasLinearImage() const { return linearBitmap_ != nullptr; }
    bool imageDependsOnDisplay() const { return linearBitmap_ && displayAdaptive_; }
    bool floatOutput() const { return floatChain_ && !transparent(); }
    float sourcePeakNits() const { return linearBitmap_ && hdrImage_ ? sourcePeakNits_ : 0; }
    const std::optional<std::array<float, 4>>& sample() const { return sample_; }
    DisplayColor displayColor() const { return displayColor_; }
    bool hasDisplayProfile() const { return !displayProfile_.empty() && !displayProfileFailed_; }
    bool usingDisplayProfile() const { return displayProfileActive_; }
    bool draw(const View& view, Point image, const CanvasAppearance& appearance);

private:
    friend struct RendererChecks; // build-kit/check_core_review.cpp
    struct DetailBitmap {
        DetailRegion region{};
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
        Bitmap linear;
        std::uint64_t generation{};

        std::uint64_t bytes() const {
            if (!bitmap) return 0;
            const auto size = bitmap->GetPixelSize();
            const auto linearSize = linear ? linear->GetPixelSize() : D2D1_SIZE_U{};
            return std::uint64_t{size.width} * size.height * 4 +
                   std::uint64_t{linearSize.width} * linearSize.height * 8;
        }
    };

    struct ReadingPill {
        Rect box;
        COLORREF color{};
        float opacity{};
    };
    std::array<ReadingPill, 2> readingPills(const CanvasAppearance& appearance) const;
    void drawReadingPill(ReadingPill pill);

    struct PanLayers {
        Microsoft::WRL::ComPtr<IDCompositionVisual> root, background, preview, detail;
        struct Control {
            Microsoft::WRL::ComPtr<IDCompositionVisual> visual;
            float width{}, height{};
        };
        std::array<Control, 2> scrollbar;
        Control grip, panel, indicator;
        std::optional<ReadingGrip> gripStyle;
        std::optional<Overview> overview;
        OverviewStyle overviewStyle;
        float dpiScale{};
        bool dark{}, highContrast{}, active{};
        Bitmap source, crop;
        std::uint64_t cropGeneration{};
        COLORREF color{};
        bool managed{};
    };
    template<class Draw>
    bool setPanSurface(IDCompositionVisual* visual, D2D1_SIZE_U size, bool alpha, Draw drawContent);
    bool setPanControls(const CanvasAppearance& appearance, std::uint64_t budget);
    bool setPanContent(IDCompositionVisual* visual, ID2D1Bitmap1* source, COLORREF background);
    bool presentPan(Point canvas, Rect destination, float scale, const CanvasAppearance& appearance);
    bool startWith(const GraphicsDevice& device);
    bool createPresentation(IDXGIFactory2* factory);
    bool createComposedPresentation(IDXGIFactory2* factory, const DXGI_SWAP_CHAIN_DESC1& description);
    bool resetPresentationBuffers(UINT width, UINT height, DXGI_FORMAT format);
    bool restoreCompositionRoot();
    bool presentComposed(SIZE viewport);
    void releaseComposition();
    bool resizeLayered(UINT width, UINT height);
    bool presentLayered(UINT titleHoverHeight);
    void releaseLayered();
    bool buildDisplayTransform(bool linearSource);
    bool setPresentationFormat(bool floating);
    bool prepareLinearEffect();
    bool drawFrame(const View& view, Point image, const CanvasAppearance& appearance, RECT client, bool floating);
    D2D1_COLOR_F uiColor(D2D1_COLOR_F color) const;
    void sampleOutput();
    bool resize(UINT width, UINT height, bool keepBuffers);
    void drawChecker(Rect destination, bool dark, float dpiScale);
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> upload(const PixelBuffer& pixels);
    Bitmap uploadLinear(const LinearPixels& pixels);
    static bool uploadRows(ID2D1Bitmap1* bitmap, const PixelBuffer& pixels);
    void drawBitmap(ID2D1Bitmap1* bitmap, Rect destination, const View& view, D2D1_INTERPOLATION_MODE interpolation,
                    float opacity = 1);
    void drawOverviewPanel(const Overview& overview, OverviewStyle style, const View& view, float dpiScale);
    void drawOverviewIndicator(const Overview& overview, OverviewStyle style, float dpiScale);
    void drawReadingGrip(const CanvasAppearance& appearance, const ChromePalette& palette);
    void drawNavigation(Point canvas, const CanvasAppearance& appearance, const ChromePalette& palette);
    void setBrushColor(COLORREF color, float opacity = 1);
    void drawReadingTiles(Point canvas, const CanvasAppearance& appearance);
    void drawComparison(const View& view, Point canvas, Point image, const CanvasAppearance& appearance,
                        D2D1_COLOR_F background);
    void drawImage(const View& view, Point canvas, Point image, const CanvasAppearance& appearance, D2D1_COLOR_F background,
                   ID2D1Bitmap1* reference = nullptr);
    void drawOverlays(const View& view, Point canvas, const CanvasAppearance& appearance);

    HWND canvas_;
    HWND layeredWindow_{};
    UINT width_{};
    UINT height_{};
    bool warp_{};
    bool cacheBitmap_{};
    bool diagnostics_{};
    GraphicsPreference preference_;
    bool checkerDark_{};
    GraphicsMemory memory_{};
    GraphicsTiming timing_{};
    std::wstring adapter_;
    Microsoft::WRL::ComPtr<ID3D11Device> d3d_;
    std::uint64_t deviceGeneration_{};
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> composition_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> compositionTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> compositionVisual_;
    PanLayers pan_;
    bool panUnavailable_{};
    SIZE compositionViewport_{};
    bool compositionVisible_{}, compositionContentDirty_{};
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> surface_;
    Bitmap layeredReadback_;
    PixelBuffer canvasSnapshot_;
    bool captureCanvas_{};
    HDC layeredDc_{};
    HBITMAP layeredDib_{};
    HGDIOBJ layeredOldBitmap_{};
    void* layeredPixels_{};
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> image_;
    Bitmap linearBitmap_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> fitImage_;
    DetailBitmap detail_, previousDetail_, olderDetail_;
    std::uint64_t detailUploadPeakBytes_{};
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> compareFont_;
    Microsoft::WRL::ComPtr<ID2D1BitmapBrush1> checkerBrush_;
    std::filesystem::path displayProfile_;
    Microsoft::WRL::ComPtr<ID2D1Effect> displayTransform_, displayOpacity_;
    Microsoft::WRL::ComPtr<ID2D1Effect> nativeWhite_, nativeToneMap_;
    DisplayColor displayColor_;
    bool floatChain_{}, floatFailed_{}, hdrImage_{}, linearImageActive_{}, displaySourceLinear_{}, hdrEnabled_{};
    bool displayAdaptive_{};
    unsigned hdrTransfer_{};
    float sourcePeakNits_{}, checkerWhite_{};
    std::optional<std::array<float, 4>> sample_;
    bool displayProfileActive_{}, displayProfileFailed_{};
};

} // namespace ippview
