#include <initguid.h>
#include "renderer.h"
#include "chrome_theme.h"
#include "linear_color.h"
#include "windows_compat.h"
#include <d2d1effects.h>
#include <d2d1effects_2.h>

#include <d2d1_1helper.h>
#include <dxgi1_3.h>
#include <dxgi1_6.h>
#include <psapi.h>
#include <array>
#include <cmath>
#include <cstring>

namespace ippview {
namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
constexpr std::uint64_t layeredSurfaceLimit = 72ull * 1024 * 1024;

double elapsedMs(Clock::time_point start, Clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - start).count();
}

D2D1_COLOR_F d2dColor(COLORREF value) {
    return D2D1::ColorF(GetRValue(value) / 255.0f, GetGValue(value) / 255.0f, GetBValue(value) / 255.0f);
}

D2D1_RECT_F d2dRect(Rect r) {
    return D2D1::RectF(r.left, r.top, r.right, r.bottom);
}

bool setSwapColorSpace(IDXGISwapChain1* chain, bool floating) {
    ComPtr<IDXGISwapChain3> swap;
    const auto color = floating ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    UINT support{};
    return SUCCEEDED(chain->QueryInterface(IID_PPV_ARGS(&swap))) && SUCCEEDED(swap->CheckColorSpaceSupport(color, &support)) &&
        (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) && SUCCEEDED(swap->SetColorSpace1(color));
}

size_t privateBytes() {
    PROCESS_MEMORY_COUNTERS_EX memory{sizeof(PROCESS_MEMORY_COUNTERS_EX)};
    return GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))
        ? memory.PrivateUsage : 0;
}

ComPtr<IDXGIAdapter1> lowPowerAdapter(HMONITOR monitor) {
    if (!monitor) return {};
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
    ComPtr<IDXGIFactory6> preferences;
    if (!windows10BaselineForced()) factory.As(&preferences);
    ComPtr<IDXGIAdapter1> adapter;
    const auto next = [&](UINT index) {
        return preferences ?
            preferences->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_MINIMUM_POWER,
                                                   IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf())) :
            factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf());
    };
    for (UINT index = 0; SUCCEEDED(next(index)); ++index) {
        DXGI_ADAPTER_DESC1 description{};
        if (FAILED(adapter->GetDesc1(&description)) || (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        // A swap chain on an adapter that does not drive this screen can require cross-adapter copies.
        ComPtr<IDXGIOutput> output;
        for (UINT j = 0; SUCCEEDED(adapter->EnumOutputs(j, output.ReleaseAndGetAddressOf())); ++j) {
            DXGI_OUTPUT_DESC display{};
            if (SUCCEEDED(output->GetDesc(&display)) && display.AttachedToDesktop && display.Monitor == monitor)
                return adapter;
        }
    }
    return {};
}

} // namespace

bool Renderer::prepare() {
    if (ready()) return true;
    return prepare(createDevice(preference_, MonitorFromWindow(canvas_, MONITOR_DEFAULTTONEAREST), diagnostics_));
}

GraphicsDevice Renderer::createDevice(GraphicsPreference preference, HMONITOR monitor, bool diagnostics) {
    GraphicsDevice result;
    result.warp = preference == GraphicsPreference::Warp;
    if (diagnostics) result.beforeBytes = privateBytes();
    const auto started = diagnostics ? Clock::now() : Clock::time_point{};
    // The device may be created on a worker and handed to the UI. Its rendering context stays on the UI.
    const auto create = [&result](IDXGIAdapter* adapter, D3D_DRIVER_TYPE type) {
        if (FAILED(D3D11CreateDevice(adapter, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                D3D11_SDK_VERSION, result.device.ReleaseAndGetAddressOf(), nullptr, nullptr))) result.device.Reset();
    };
    if (preference == GraphicsPreference::LowPower) {
        const auto adapter = lowPowerAdapter(monitor);
        if (adapter) create(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN);
    }
    if (!result.device) create(nullptr, result.warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
    if (diagnostics) {
        result.creationMs = elapsedMs(started, Clock::now());
        result.afterBytes = privateBytes();
    }
    return result;
}

bool Renderer::prepare(GraphicsDevice device) {
    if (ready()) return true;
    if (startWith(device)) return true;
    auto reset = [this] {
        swap_.Reset();
        context_.Reset();
        brush_.Reset();
        d3d_.Reset();
    };
    reset();
    if (!device.warp) {
        device.device.Reset();
        if (startWith(createDevice(GraphicsPreference::Warp, nullptr, diagnostics_))) return true;
        reset();
    }
    return false;
}

bool Renderer::startWith(const GraphicsDevice& prepared) {
    if (!prepared.device) return false;
    ++deviceGeneration_;
    d3d_ = prepared.device;
    if (diagnostics_) {
        timing_.deviceMs = prepared.creationMs;
        memory_.beforeDevice = prepared.beforeBytes;
        memory_.afterDevice = prepared.afterBytes;
    }
    auto stageStart = diagnostics_ ? Clock::now() : Clock::time_point{};
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> swapFactory;
    if (FAILED(d3d_.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&swapFactory)))) return false;
    DXGI_ADAPTER_DESC descriptionAdapter{};
    if (SUCCEEDED(adapter->GetDesc(&descriptionAdapter))) adapter_ = descriptionAdapter.Description;

    if (!createPresentation(swapFactory.Get())) return false;
    if (diagnostics_) {
        timing_.swapChainMs = elapsedMs(stageStart, Clock::now());
        memory_.afterSwapChain = privateBytes();
        stageStart = Clock::now();
    }

    ComPtr<ID2D1Factory1> factory;
    const D2D1_FACTORY_OPTIONS options{};
    ComPtr<ID2D1Device> device;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                    &options, reinterpret_cast<void**>(factory.GetAddressOf()))) ||
        FAILED(factory->CreateDevice(dxgi.Get(), &device)) ||
        FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, context_.ReleaseAndGetAddressOf())) ||
        FAILED(context_->CreateSolidColorBrush(D2D1::ColorF(0), brush_.ReleaseAndGetAddressOf()))) return false;
    context_->SetDpi(96, 96);
    warp_ = prepared.warp;
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 architecture{};
    cacheBitmap_ = !warp_ && descriptionAdapter.DedicatedVideoMemory &&
        SUCCEEDED(d3d_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &architecture, sizeof(architecture))) &&
        !architecture.UnifiedMemoryArchitecture;
    if (diagnostics_) {
        timing_.d2dMs = elapsedMs(stageStart, Clock::now());
        memory_.afterD2D = privateBytes();
    }
    return true;
}

bool Renderer::createPresentation(IDXGIFactory2* factory) {
    releaseComposition();
    RECT client{};
    GetClientRect(canvas_, &client);
    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Width = static_cast<UINT>(std::max(1L, client.right));
    description.Height = static_cast<UINT>(std::max(1L, client.bottom));
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = 2;
    description.Scaling = DXGI_SCALING_STRETCH;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (!createComposedPresentation(factory, description)) {
        ComPtr<IDXGISwapChain1> swap;
        if (FAILED(factory->CreateSwapChainForHwnd(d3d_.Get(), canvas_, &description, nullptr, nullptr, &swap))) {
            description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            if (FAILED(factory->CreateSwapChainForHwnd(d3d_.Get(), canvas_, &description, nullptr, nullptr, &swap)))
                return false;
        }
        swap_ = std::move(swap);
    }
    factory->MakeWindowAssociation(canvas_, DXGI_MWA_NO_ALT_ENTER);
    if (context_) {
        context_->SetTarget(nullptr);
        context_->SetRenderingControls({D2D1_BUFFER_PRECISION_UNKNOWN, D2D1::SizeU(0, 0)});
    }
    surface_.Reset();
    floatChain_ = false;
    floatFailed_ = false;
    width_ = description.Width;
    height_ = description.Height;
    return true;
}

bool Renderer::createComposedPresentation(IDXGIFactory2* factory, const DXGI_SWAP_CHAIN_DESC1& base) {
    auto description = base;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDCompositionDevice> device;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<IDXGISwapChain1> chain;
    if (FAILED(d3d_.As(&dxgi)) || FAILED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&device))) ||
        FAILED(device->CreateTargetForHwnd(canvas_, FALSE, &target)) || FAILED(device->CreateVisual(&visual)) ||
        FAILED(factory->CreateSwapChainForComposition(d3d_.Get(), &description, nullptr, &chain)) ||
        FAILED(target->SetRoot(visual.Get())) || FAILED(device->Commit())) return false;
    composition_ = std::move(device);
    compositionTarget_ = std::move(target);
    compositionVisual_ = std::move(visual);
    compositionContentDirty_ = true;
    swap_ = std::move(chain);
    return true;
}

bool Renderer::resetPresentationBuffers(UINT width, UINT height, DXGI_FORMAT format) {
    if (!composed()) {
        context_->SetTarget(nullptr);
        surface_.Reset();
        return SUCCEEDED(swap_->ResizeBuffers(0, width, height, format, 0));
    }
    DXGI_SWAP_CHAIN_DESC1 description{};
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(swap_->GetDesc1(&description)) || FAILED(swap_->GetParent(IID_PPV_ARGS(&factory)))) return false;
    description.Width = width;
    description.Height = height;
    if (format != DXGI_FORMAT_UNKNOWN) description.Format = format;
    ComPtr<IDXGISwapChain1> replacement;
    if (FAILED(factory->CreateSwapChainForComposition(d3d_.Get(), &description, nullptr, &replacement))) return false;
    if (format == DXGI_FORMAT_UNKNOWN && floatChain_ && !setSwapColorSpace(replacement.Get(), true)) return false;
    // The visual keeps the old frame until the replacement has presented its first frame.
    context_->SetTarget(nullptr);
    surface_.Reset();
    swap_ = std::move(replacement);
    compositionContentDirty_ = true;
    return true;
}

bool Renderer::restoreCompositionRoot() {
    if (!pan_.root) return true;
    if (FAILED(compositionTarget_->SetRoot(compositionVisual_.Get()))) return false;
    pan_ = {};
    compositionContentDirty_ = true;
    return true;
}

bool Renderer::presentComposed(SIZE viewport) {
    if (pan_.root) {
        // WARP queues the settled image asynchronously. Switching the visual
        // first can expose the swap chain's last pre-drag frame. Wait only on
        // this handoff, never on individual mouse moves.
        ComPtr<IDXGIDevice2> device;
        if (SUCCEEDED(d3d_.As(&device))) {
            if (HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
                if (SUCCEEDED(device->EnqueueSetEvent(ready))) WaitForSingleObject(ready, 100);
                CloseHandle(ready);
            }
        }
        if (!restoreCompositionRoot()) return false;
    }
    if (!compositionContentDirty_ && viewport.cx == compositionViewport_.cx && viewport.cy == compositionViewport_.cy)
        return true;
    if (FAILED(compositionVisual_->SetTransform(D2D1::Matrix3x2F::Scale(
            static_cast<float>(viewport.cx) / width_, static_cast<float>(viewport.cy) / height_))) ||
        (compositionContentDirty_ && FAILED(compositionVisual_->SetContent(swap_.Get()))) ||
        FAILED(composition_->Commit())) return false;
    compositionViewport_ = viewport;
    compositionContentDirty_ = false;
    compositionVisible_ = true;
    return true;
}

void Renderer::hidePresentation() {
    if (!compositionVisible_ || !restoreCompositionRoot()) return;
    if (SUCCEEDED(compositionVisual_->SetContent(nullptr)) && SUCCEEDED(composition_->Commit())) {
        compositionVisible_ = false;
        compositionContentDirty_ = true;
    }
}

void Renderer::releaseComposition() {
    if (!composed()) return;
    compositionTarget_->SetRoot(nullptr);
    composition_->Commit();
    pan_ = {};
    compositionVisual_.Reset();
    compositionTarget_.Reset();
    composition_.Reset();
    compositionViewport_ = {};
    compositionVisible_ = compositionContentDirty_ = false;
}

Renderer::~Renderer() {
    releaseComposition();
    releaseLayered();
}

void Renderer::releaseLayered() {
    layeredReadback_.Reset();
    if (layeredOldBitmap_) SelectObject(layeredDc_, layeredOldBitmap_);
    if (layeredDib_) DeleteObject(layeredDib_);
    if (layeredDc_) DeleteDC(layeredDc_);
    layeredOldBitmap_ = nullptr;
    layeredDib_ = nullptr;
    layeredDc_ = nullptr;
    layeredPixels_ = nullptr;
}

bool Renderer::canUseLayeredCanvas() const {
    RECT client{};
    return GetClientRect(canvas_, &client) && client.right > 0 && client.bottom > 0 &&
           static_cast<std::uint64_t>(client.right) * client.bottom * 4 <= layeredSurfaceLimit;
}

bool Renderer::resizeLayered(UINT width, UINT height) {
    if (width == width_ && height == height_ && surface_ && layeredPixels_) return true;
    if (static_cast<std::uint64_t>(width) * height * 4 > layeredSurfaceLimit) return false;
    const auto size = D2D1::SizeU(width, height);
    const auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    const auto target = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, format, 96, 96);
    const auto staging = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format, 96, 96);
    Bitmap surface, readback;
    if (FAILED(context_->CreateBitmap(size, nullptr, 0, &target, &surface)) ||
        FAILED(context_->CreateBitmap(size, nullptr, 0, &staging, &readback))) return false;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(width);
    info.bmiHeader.biHeight = -static_cast<LONG>(height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    void* pixels{};
    const HBITMAP dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    const auto previous = dib ? SelectObject(dc, dib) : nullptr;
    if (!previous || previous == HGDI_ERROR) {
        if (dib) DeleteObject(dib);
        DeleteDC(dc);
        return false;
    }
    releaseLayered();
    layeredDc_ = dc;
    layeredDib_ = dib;
    layeredOldBitmap_ = previous;
    layeredPixels_ = pixels;
    layeredReadback_ = std::move(readback);
    surface_ = std::move(surface);
    context_->SetTarget(surface_.Get());
    width_ = width;
    height_ = height;
    return true;
}

bool Renderer::presentLayered(UINT titleHoverHeight) {
    if (FAILED(layeredReadback_->CopyFromBitmap(nullptr, surface_.Get(), nullptr))) return false;
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(layeredReadback_->Map(D2D1_MAP_OPTIONS_READ, &mapped))) return false;
    const size_t stride = width_ * 4;
    auto* output = static_cast<std::uint8_t*>(layeredPixels_);
    for (unsigned y = 0; y < height_; ++y)
        std::memcpy(output + y * stride, mapped.bits + static_cast<size_t>(y) * mapped.pitch, stride);
    layeredReadback_->Unmap();
    // Windows passes mouse input through alpha-zero pixels on a layered window.
    // Reserve the minimum alpha for the title reveal area, leaving the rest of the canvas unchanged.
    const size_t hoverPixels = static_cast<size_t>(width_) * std::min(height_, titleHoverHeight);
    auto* pixels = static_cast<std::uint32_t*>(layeredPixels_);
    for (size_t i = 0; i < hoverPixels; ++i)
        if ((pixels[i] >> 24) == 0) pixels[i] = 0x01000000;
    SIZE size{static_cast<LONG>(width_), static_cast<LONG>(height_)};
    POINT origin{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    return UpdateLayeredWindow(layeredWindow_, nullptr, nullptr, &size, layeredDc_, &origin, 0, &blend, ULW_ALPHA);
}

bool Renderer::setLayeredWindow(HWND window) {
    if (window == layeredWindow_) return true;
    if (!ready()) return false;
    if (window) {
        RECT rc{};
        GetClientRect(canvas_, &rc);
        if (rc.right <= 0 || rc.bottom <= 0) return false;
        // Force a new premultiplied surface even when the previous swap chain has the same size.
        if (!resizeLayered(static_cast<UINT>(rc.right), static_cast<UINT>(rc.bottom))) return false;
        layeredWindow_ = window;
        releaseComposition();
        swap_.Reset();
        ComPtr<ID3D11DeviceContext> deviceContext;
        d3d_->GetImmediateContext(&deviceContext);
        deviceContext->Flush();
        return true;
    }
    ComPtr<IDXGIDevice> device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(d3d_.As(&device)) || FAILED(device->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
    if (!createPresentation(factory.Get())) return false;
    releaseLayered();
    layeredWindow_ = nullptr;
    return true;
}

void Renderer::setDisplayProfile(std::filesystem::path file) {
    pan_.source.Reset();
    displayProfile_ = std::move(file);
    displayTransform_.Reset();
    displayOpacity_.Reset();
    displayProfileActive_ = displayProfileFailed_ = false;
}

bool Renderer::buildDisplayTransform(bool linearSource) {
    if (displayTransform_ && displaySourceLinear_ == linearSource) return true;
    displayTransform_.Reset();
    if (!hasDisplayProfile()) return false;
    ComPtr<ID2D1Effect> effect;
    ComPtr<ID2D1ColorContext> source, destination;
    if (FAILED(context_->CreateColorContext(linearSource ? D2D1_COLOR_SPACE_SCRGB : D2D1_COLOR_SPACE_SRGB,
                                           nullptr, 0, &source)) ||
        FAILED(context_->CreateColorContextFromFilename(displayProfile_.c_str(), &destination)) ||
        FAILED(context_->CreateEffect(CLSID_D2D1ColorManagement, &effect)) ||
        FAILED(effect->SetValue(D2D1_COLORMANAGEMENT_PROP_SOURCE_COLOR_CONTEXT, source.Get())) ||
        FAILED(effect->SetValue(D2D1_COLORMANAGEMENT_PROP_DESTINATION_COLOR_CONTEXT, destination.Get()))) {
        displayProfileFailed_ = true;
        return false;
    }
    displaySourceLinear_ = linearSource;
    displayTransform_ = std::move(effect);
    return true;
}

bool Renderer::setPresentationFormat(bool floating) {
    if (floating == floatChain_) return true;
    const auto format = floating ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    if (floating && (floatFailed_ || !context_->IsDxgiFormatSupported(format))) return false;
    if (!resetPresentationBuffers(width_, height_, format)) {
        if (floating) floatFailed_ = true;
        return false;
    }
    floatChain_ = floating;
    const bool set = setSwapColorSpace(swap_.Get(), floating);
    if (!set && floating) {
        floatFailed_ = true;
        setPresentationFormat(false);
        return false;
    }
    checkerBrush_.Reset();
    context_->SetRenderingControls({floating ? D2D1_BUFFER_PRECISION_16BPC_FLOAT : D2D1_BUFFER_PRECISION_UNKNOWN,
                                    D2D1::SizeU(0, 0)});
    return true;
}

bool Renderer::resize(UINT width, UINT height, bool keepBuffers) {
    if (!width || !height) return false;
    if (transparent()) return resizeLayered(width, height);
    if (!keepBuffers && (width != width_ || height != height_)) {
        if (resetPresentationBuffers(width, height, DXGI_FORMAT_UNKNOWN)) {
            width_ = width;
            height_ = height;
        } else if (!composed()) return false;
    }
    if (!surface_) {
        ComPtr<IDXGISurface> buffer;
        const auto properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(floatChain_ ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM,
                              D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&buffer))) ||
            FAILED(context_->CreateBitmapFromDxgiSurface(buffer.Get(), &properties, &surface_))) return false;
        context_->SetTarget(surface_.Get());
    }
    return true;
}

bool Renderer::setImage(const PixelBuffer& pixels) {
    clearImage();
    if (!prepare()) return false;
    const auto started = diagnostics_ ? Clock::now() : Clock::time_point{};
    image_ = upload(pixels);
    if (image_) setLinearImage(pixels);
    if (diagnostics_) {
        timing_.uploadMs = elapsedMs(started, Clock::now());
        memory_.afterUpload = privateBytes();
    }
    return image_ != nullptr;
}

bool Renderer::updateFrame(const PixelBuffer& pixels) {
    if (!image_) return false;
    const auto size = image_->GetPixelSize();
    if (size.width != pixels.width || size.height != pixels.height ||
        pixels.bgra.size() != static_cast<size_t>(size.width) * size.height * 4) return false;
    if (FAILED(image_->CopyFromMemory(nullptr, pixels.bgra.data(), pixels.width * 4))) return false;
    setLinearImage(pixels);
    return true;
}

void Renderer::setLinearImage(const PixelBuffer& pixels) {
    hdrImage_ = pixels.linear && pixels.linear->hdr;
    hdrTransfer_ = hdrImage_ ? pixels.linear->hdrTransfer : 0;
    if (!pixels.linear || !context_->IsDxgiFormatSupported(DXGI_FORMAT_R16G16B16A16_FLOAT)) {
        linearBitmap_.Reset();
        return;
    }
    const auto& linear = *pixels.linear;
    if (linearBitmap_) {
        const auto size = linearBitmap_->GetPixelSize();
        if (size.width != linear.width || size.height != linear.height ||
            FAILED(linearBitmap_->CopyFromMemory(nullptr, linear.rgba.data(), linear.width * 8))) linearBitmap_.Reset();
    }
    if (!linearBitmap_) {
        linearBitmap_ = uploadLinear(linear);
        if (!linearBitmap_) return;
    }
    displayAdaptive_ = linear.displayAdaptive;
    sourcePeakNits_ = linear.peakNits;
}

D2D1_COLOR_F Renderer::uiColor(D2D1_COLOR_F color) const {
    if (!floatOutput()) return color;
    const float gain = displayColor_.hdr ? displayColor_.sdrWhite / 80 : 1.0f;
    return {srgbToLinear(color.r) * gain, srgbToLinear(color.g) * gain, srgbToLinear(color.b) * gain, color.a};
}

void Renderer::setFitImage(const PixelBuffer& pixels, Rect destination) {
    const auto raster = pixelBounds(destination);
    if (raster.width() == pixels.width && raster.height() == pixels.height)
        fitImage_ = upload(pixels);
}

static PixelBuffer readBitmap(ID2D1DeviceContext* context, ID2D1Bitmap1* bitmap) {
    if (!context || !bitmap) return {};
    const auto size = bitmap->GetPixelSize();
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                    bitmap->GetPixelFormat(), 96, 96);
    ComPtr<ID2D1Bitmap1> staging;
    if (FAILED(context->CreateBitmap(size, nullptr, 0, &properties, &staging)) ||
        FAILED(staging->CopyFromBitmap(nullptr, bitmap, nullptr))) return {};
    const size_t stride = static_cast<size_t>(size.width) * 4;
    PixelBuffer pixels{size.width, size.height, std::vector<std::uint8_t>(stride * size.height)};
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(staging->Map(D2D1_MAP_OPTIONS_READ, &mapped))) return {};
    for (size_t y = 0; y < size.height; ++y)
        std::copy_n(mapped.bits + y * mapped.pitch, stride, pixels.bgra.data() + y * stride);
    staging->Unmap();
    return pixels;
}

PixelBuffer Renderer::snapshot() const { return readBitmap(context_.Get(), image_.Get()); }

void Renderer::requestCanvasSnapshot() {
    canvasSnapshot_ = {};
    captureCanvas_ = true;
}

PixelBuffer Renderer::takeCanvasSnapshot() {
    captureCanvas_ = false;
    return std::exchange(canvasSnapshot_, PixelBuffer{});
}

bool Renderer::setDetail(const PixelBuffer& pixels, DetailRegion location, std::uint64_t generation,
                         std::uint64_t textureBudget, bool keepPrevious, bool readingPair) {
    if (!context_ || pixels.width != location.width || pixels.height != location.height ||
        (pixels.linear && linearBitmap_ && (pixels.linear->hdr != hdrImage_ || pixels.linear->hdrTransfer != hdrTransfer_)) ||
        (linearImageActive_ && !pixels.linear)) return false;
    // The oldest slot cannot survive another upload. Release it before counting
    // the incoming bitmap against the upload budget.
    olderDetail_ = {};
    // The third band cannot join a reading pair. Drop it before uploading
    // the replacement so a reversal never temporarily holds three textures.
    if (readingPair) previousDetail_ = {};
    // A pair larger than the cache limit cannot survive the upload. Reuse the
    // existing SDR texture instead of allocating another one on each pan step.
    // During a reading grab, two scaled bands can share one ordinary 16 MiB
    // region budget. Native bands already reuse their decoded overlapping rows.
    const auto pairLimit = readingPair && !detail_.region.native() && !detail_.linear ?
        regionByteLimit : smallRegionByteLimit;
    const bool replace = !textureBudget && location.bytes() + detail_.bytes() > pairLimit;
    if ((replace || location.bytes() > regionByteLimit) && !pixels.linear) {
        previousDetail_ = {};
        if (detail_.bitmap && detail_.region.width == pixels.width && detail_.region.height == pixels.height) {
            // An upload can fail after writing some rows. Retire the old coordinates
            // before touching the texture, even if allocating a replacement fails too.
            auto bitmap = std::move(detail_.bitmap);
            detail_ = {};
            const bool copied = usesWarp() ?
                SUCCEEDED(bitmap->CopyFromMemory(nullptr, pixels.bgra.data(), pixels.width * 4)) :
                uploadRows(bitmap.Get(), pixels);
            if (copied) {
                detail_ = {location, std::move(bitmap), {}, generation};
                return true;
            }
        }
    }
    if (textureBudget) {
        const auto& linear = pixels.linear;
        const auto incoming = location.bytes() + (linear ? std::uint64_t{linear->width} * linear->height * 8 : 0);
        if (incoming > textureBudget) return false;
        if (detailTextureBytes() > textureBudget - incoming) previousDetail_ = {};
        if (detail_.bytes() > textureBudget - incoming) detail_ = {};
        detailUploadPeakBytes_ = std::max(detailUploadPeakBytes_, detailTextureBytes() + incoming);
    }
    auto linear = pixels.linear ? uploadLinear(*pixels.linear) : Bitmap{};
    if (linearImageActive_ && !linear) return false;
    auto bitmap = upload(pixels);
    if (!bitmap) return false;
    DetailBitmap uploaded{location, std::move(bitmap), std::move(linear), generation};
    // A return pan may cross an intermediate crop. On dedicated GPUs keep the
    // last three native SDR crops within one region's budget instead of creating
    // the same D2D bitmaps on every pass. Only IppStill supplies a texture budget.
    const bool panCache = textureBudget && cacheBitmap_ && !linearBitmap_ && !pixels.linear &&
        location.native() && detail_.region.native() && !detail_.linear;
    const auto limit = panCache ? regionByteLimit : pairLimit;
    if (keepPrevious && detail_.bitmap && detail_.bytes() + uploaded.bytes() <= limit) {
        if (panCache && previousDetail_.region.native() && !previousDetail_.linear &&
            detailTextureBytes() + uploaded.bytes() <= limit)
            olderDetail_ = std::move(previousDetail_);
        previousDetail_ = std::move(detail_);
    } else previousDetail_ = {};
    detail_ = std::move(uploaded);
    return true;
}

std::optional<DetailRegion> Renderer::reuseDetail(DetailRegion needed, bool moving) {
    if (!previousDetail_.bitmap || !previousDetail_.region.canServe(needed, moving)) {
        if (!olderDetail_.bitmap || !olderDetail_.region.canServe(needed, moving)) return {};
        std::swap(previousDetail_, olderDetail_);
    }
    std::swap(detail_, previousDetail_);
    return detail_.region;
}

void Renderer::suspendDetail() {
    olderDetail_ = {};
    if (detail_.bitmap && detail_.bytes() <= smallRegionByteLimit) previousDetail_ = std::move(detail_);
    else if (previousDetail_.bytes() > smallRegionByteLimit) previousDetail_ = {};
    detail_ = {};
}

bool Renderer::uploadRows(ID2D1Bitmap1* bitmap, const PixelBuffer& pixels) {
    const UINT stride = pixels.width * 4;
    constexpr UINT batchBytes = 2 * 1024 * 1024;
    const UINT rows = std::max(1u, batchBytes / stride);
    for (UINT top = 0; top < pixels.height; top += rows) {
        const D2D1_RECT_U band{0, top, pixels.width, std::min(pixels.height, top + rows)};
        if (FAILED(bitmap->CopyFromMemory(&band, pixels.bgra.data() + static_cast<size_t>(top) * stride, stride)))
            return false;
    }
    return true;
}

ComPtr<ID2D1Bitmap1> Renderer::upload(const PixelBuffer& pixels) {
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(context_->CreateBitmap(D2D1::SizeU(pixels.width, pixels.height), pixels.bgra.data(),
                                      pixels.width * 4, &properties, &bitmap))) return {};
    return bitmap;
}

Renderer::Bitmap Renderer::uploadLinear(const LinearPixels& pixels) {
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    Bitmap bitmap;
    if (FAILED(context_->CreateBitmap(D2D1::SizeU(pixels.width, pixels.height), pixels.rgba.data(),
                                      pixels.width * 8, &properties, &bitmap))) return {};
    return bitmap;
}

void Renderer::drawChecker(Rect destination, bool dark, float dpiScale) {
    const float white = floatOutput() ? displayColor_.sdrWhite : 0;
    if (!checkerBrush_ || dark != checkerDark_ || checkerWhite_ != white) {
        checkerBrush_.Reset();
        const auto [first, second] = checkerColors(dark);
        const std::array pixels{first, second, second, first};
        ComPtr<ID2D1Bitmap1> tile;
        if (floatOutput()) {
            std::array<std::uint16_t, 16> linear{};
            for (unsigned i = 0; i < 4; ++i) {
                const auto c = uiColor(D2D1::ColorF(pixels[i] & 0xffffff));
                linear[4*i] = floatToHalf(c.r);
                linear[4*i + 1] = floatToHalf(c.g);
                linear[4*i + 2] = floatToHalf(c.b);
                linear[4*i + 3] = floatToHalf(1);
            }
            const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
            if (FAILED(context_->CreateBitmap(D2D1::SizeU(2, 2), linear.data(), 16, &props, &tile))) return;
        } else {
            const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
            if (FAILED(context_->CreateBitmap(D2D1::SizeU(2, 2), pixels.data(), 8, &props, &tile))) return;
        }
        const auto brushProps = D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP,
                                                            D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        if (FAILED(context_->CreateBitmapBrush(tile.Get(), &brushProps, nullptr, &checkerBrush_))) return;
        checkerDark_ = dark;
        checkerWhite_ = white;
    }
    const float size = std::max(8.0f, std::round(12 * dpiScale));
    checkerBrush_->SetTransform(D2D1::Matrix3x2F::Scale(size, size));
    context_->FillRectangle(d2dRect(destination), checkerBrush_.Get());
}

bool Renderer::prepareLinearEffect() {
    if (hdrImage_) {
        if (!(displayColor_.peakNits >= 80 && sourcePeakNits_ > 0)) return false;
        if (sourcePeakNits_ <= displayColor_.peakNits) return true;
        return (nativeToneMap_ || SUCCEEDED(context_->CreateEffect(CLSID_D2D1HdrToneMap, &nativeToneMap_))) &&
            SUCCEEDED(nativeToneMap_->SetValue(D2D1_HDRTONEMAP_PROP_INPUT_MAX_LUMINANCE, sourcePeakNits_)) &&
            SUCCEEDED(nativeToneMap_->SetValue(D2D1_HDRTONEMAP_PROP_OUTPUT_MAX_LUMINANCE, displayColor_.peakNits)) &&
            SUCCEEDED(nativeToneMap_->SetValue(D2D1_HDRTONEMAP_PROP_DISPLAY_MODE, D2D1_HDRTONEMAP_DISPLAY_MODE_HDR));
    }
    if (!displayColor_.hdr || displayColor_.sdrWhite == 80) return true;
    // Only SDR content on an HDR FP16 target uses the same SDRWhite / 80 gain as the UI.
    return (nativeWhite_ || SUCCEEDED(context_->CreateEffect(CLSID_D2D1WhiteLevelAdjustment, &nativeWhite_))) &&
        SUCCEEDED(nativeWhite_->SetValue(D2D1_WHITELEVELADJUSTMENT_PROP_INPUT_WHITE_LEVEL, displayColor_.sdrWhite)) &&
        SUCCEEDED(nativeWhite_->SetValue(D2D1_WHITELEVELADJUSTMENT_PROP_OUTPUT_WHITE_LEVEL, 80.0f));
}

void Renderer::drawBitmap(ID2D1Bitmap1* bitmap, Rect destination, const View& view, D2D1_INTERPOLATION_MODE interpolation,
                          float opacity) {
    if (!view.turns && !view.flipX && !view.flipY && !displayProfileActive_ && !floatOutput()) {
        const auto target = d2dRect(destination);
        context_->DrawBitmap(bitmap, &target, opacity, interpolation);
        return;
    }
    const auto center = D2D1::Point2F((destination.left + destination.right) / 2,
                                     (destination.top + destination.bottom) / 2);
    if (view.turns % 2) {
        const float halfWidth = destination.height() / 2;
        const float halfHeight = destination.width() / 2;
        destination = {center.x - halfWidth, center.y - halfHeight, center.x + halfWidth, center.y + halfHeight};
    }
    const auto orient = D2D1::Matrix3x2F::Rotation(90.0f * view.turns, center) *
                        D2D1::Matrix3x2F::Scale(view.flipX ? -1.0f : 1.0f, view.flipY ? -1.0f : 1.0f, center);
    ID2D1Effect* output = displayProfileActive_ ? displayTransform_.Get() : nullptr;
    if (floatOutput() && (bitmap == linearBitmap_.Get() || bitmap == detail_.linear.Get())) {
        if (usingHdrToneMap()) output = nativeToneMap_.Get();
        else if (!hdrImage_ && displayColor_.hdr && displayColor_.sdrWhite != 80) output = nativeWhite_.Get();
    }
    D2D1::Matrix3x2F canvasTransform;
    context_->GetTransform(&canvasTransform);
    if (output) {
        output->SetInput(0, bitmap);
        if (opacity < 1.0f && (displayOpacity_ ||
            SUCCEEDED(context_->CreateEffect(CLSID_D2D1Opacity, &displayOpacity_)))) {
            displayOpacity_->SetInputEffect(0, output);
            displayOpacity_->SetValue(D2D1_OPACITY_PROP_OPACITY, opacity);
            output = displayOpacity_.Get();
        }
        const auto size = bitmap->GetSize();
        context_->SetTransform(D2D1::Matrix3x2F::Scale(destination.width() / size.width,
            destination.height() / size.height) * D2D1::Matrix3x2F::Translation(destination.left, destination.top) *
            orient * canvasTransform);
        context_->DrawImage(output, nullptr, nullptr, interpolation);
    } else {
        context_->SetTransform(orient * canvasTransform);
        const auto target = d2dRect(destination);
        context_->DrawBitmap(bitmap, &target, opacity, interpolation);
    }
    context_->SetTransform(canvasTransform);
}

void Renderer::setBrushColor(COLORREF color, float opacity) {
    auto ink = d2dColor(color);
    ink.a = opacity;
    brush_->SetColor(uiColor(ink));
}

void Renderer::drawOverviewPanel(const Overview& overview, OverviewStyle style, const View& view, float dpiScale) {
    const float radius = 8 * dpiScale;
    const auto outline = D2D1::RoundedRect(d2dRect(overview.panel), radius, radius);
    setBrushColor(style.background);
    context_->FillRoundedRectangle(outline, brush_.Get());
    setBrushColor(style.border);
    context_->DrawRoundedRectangle(outline, brush_.Get(), dpiScale);
    const float gripX = (overview.handle.left + overview.handle.right) / 2;
    const float gripY = (overview.handle.top + overview.handle.bottom) / 2;
    setBrushColor(style.indicator);
    for (int i : {-1, 0, 1})
        context_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(gripX + i * 5 * dpiScale, gripY), 1.2f * dpiScale, 1.2f * dpiScale), brush_.Get());
    drawBitmap(linearImageActive_ ? linearBitmap_.Get() : image_.Get(), overview.thumbnail, view,
               D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR);
}

void Renderer::drawOverviewIndicator(const Overview& overview, OverviewStyle style, float dpiScale) {
    setBrushColor(style.indicator);
    context_->DrawRectangle(d2dRect(overview.visible), brush_.Get(), 1.5f * dpiScale);
}

void Renderer::drawNavigation(Point canvas, const CanvasAppearance& appearance, const ChromePalette& palette) {
    const auto& opacity = appearance.navigationOpacity;
    const float dpiScale = appearance.dpiScale;
    const bool dark = appearance.dark, highContrast = appearance.highContrast;
    const float radius = edgeButtonRadius * dpiScale;
    for (unsigned side = 0; side < opacity.size(); ++side) {
        const float alpha = opacity[side];
        if (alpha <= 0) continue;
        const auto center = edgeButtonCenter(canvas, dpiScale, side);
        const auto circle = D2D1::Ellipse(D2D1::Point2F(center.x, center.y), radius, radius);
        const bool highlighted = alpha > 0.88f;
        if (!highContrast) {
            const auto shadow = D2D1::Ellipse(D2D1::Point2F(center.x, center.y + 2 * dpiScale), radius + dpiScale, radius + dpiScale);
            brush_->SetColor(uiColor(D2D1::ColorF(0, alpha * (dark ? .36f : .18f))));
            context_->FillEllipse(shadow, brush_.Get());
        }
        brush_->SetColor(uiColor(highContrast ? d2dColor(GetSysColor(highlighted ? COLOR_HIGHLIGHT : COLOR_BTNFACE))
                                     : D2D1::ColorF(dark ? 0x3C3C3C : 0xFFFFFF, alpha)));
        context_->FillEllipse(circle, brush_.Get());
        brush_->SetColor(uiColor(highContrast ? d2dColor(GetSysColor(COLOR_WINDOWTEXT))
                                     : D2D1::ColorF(dark ? 0x4A4A4A : 0xD5D8DE, alpha)));
        context_->DrawEllipse(circle, brush_.Get(), std::max(1.0f, dpiScale));
        const float direction = side == 0 ? -1.0f : 1.0f;
        const auto tip = D2D1::Point2F(center.x + direction * 3.0f * dpiScale, center.y);
        const float back = center.x - direction * 3.0f * dpiScale;
        const auto glyph = highContrast ? d2dColor(GetSysColor(highlighted ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT))
                                        : d2dColor(alpha >= .98f ? palette.accent : palette.text);
        brush_->SetColor(uiColor(glyph));
        context_->DrawLine(D2D1::Point2F(back, center.y - 5.5f * dpiScale), tip, brush_.Get(), 1.75f * dpiScale);
        context_->DrawLine(tip, D2D1::Point2F(back, center.y + 5.5f * dpiScale), brush_.Get(), 1.75f * dpiScale);
    }
}

void Renderer::drawReadingTiles(Point canvas, const CanvasAppearance& appearance) {
    const View upright{};
    const float dpiScale = appearance.dpiScale;
    const auto colors = chromePalette(appearance.dark, appearance.highContrast);
    for (const auto& tile : appearance.readingTiles) {
        const auto box = tile.destination;
        if (box.height() <= 0 || box.bottom <= 0 || box.top >= canvas.y) continue;
        if (tile.bitmap) {
            if (appearance.checker && !appearance.canvasChecker) drawChecker(box, appearance.dark, dpiScale);
            const auto size = tile.bitmap->GetPixelSize();
            const auto interpolation = appearance.pixels || (box.width() == size.width && box.height() == size.height) ?
                D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : box.width() < size.width ?
                D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC : D2D1_INTERPOLATION_MODE_CUBIC;
            // Keep adjacent tile edges on the same pixel boundary.
            context_->PushAxisAlignedClip(d2dRect(box), D2D1_ANTIALIAS_MODE_ALIASED);
            drawBitmap(tile.bitmap, box, upright, interpolation);
            context_->PopAxisAlignedClip();
        } else {
            setBrushColor(tile.failed ? colors.border : colors.chrome, appearance.highContrast || transparent() ? 1.0f : 0.88f);
            context_->FillRectangle(d2dRect(box), brush_.Get());
            const float margin = 12 * dpiScale;
            const float center = (box.top + box.bottom) / 2;
            if (box.height() > 4 * margin && box.width() > 8 * margin && center >= 0 && center < canvas.y) {
                setBrushColor(tile.failed ? colors.subtle : colors.border);
                const float x = (box.left + box.right) / 2;
                const float radius = margin / 2;
                if (tile.failed) {
                    context_->DrawLine({x - radius, center - radius}, {x + radius, center + radius}, brush_.Get(), dpiScale * 2);
                    context_->DrawLine({x - radius, center + radius}, {x + radius, center - radius}, brush_.Get(), dpiScale * 2);
                } else {
                    context_->FillRectangle({x - 4 * margin, center - dpiScale, x + 4 * margin, center + dpiScale}, brush_.Get());
                }
            }
        }
    }
}

// WARP runs the reconstruction shader on the CPU. During a drag the source
// pixels do not move relative to each other. Publish the two rasters once,
// then let the window compositor translate them together on each input.
template<class Draw>
bool Renderer::setPanSurface(IDCompositionVisual* visual, D2D1_SIZE_U size, bool alpha, Draw drawContent) {
    ComPtr<IDCompositionSurface> layer;
    if (FAILED(composition_->CreateSurface(size.width, size.height, DXGI_FORMAT_B8G8R8A8_UNORM,
                                         alpha ? DXGI_ALPHA_MODE_PREMULTIPLIED : DXGI_ALPHA_MODE_IGNORE,
                                         &layer))) return false;
    ComPtr<IDXGISurface> update;
    POINT offset{};
    if (FAILED(layer->BeginDraw(nullptr, IID_PPV_ARGS(&update), &offset))) return false;
    const auto properties = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, alpha ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
        96, 96);
    Bitmap target;
    bool ok = SUCCEEDED(context_->CreateBitmapFromDxgiSurface(update.Get(), &properties, &target));
    if (ok) {
        context_->SetTarget(target.Get());
        context_->BeginDraw();
        const Rect area{static_cast<float>(offset.x), static_cast<float>(offset.y),
                        offset.x + static_cast<float>(size.width), offset.y + static_cast<float>(size.height)};
        // A composition surface may share an atlas with unrelated content.
        context_->PushAxisAlignedClip(d2dRect(area), D2D1_ANTIALIAS_MODE_ALIASED);
        drawContent(area);
        context_->PopAxisAlignedClip();
        ok = SUCCEEDED(context_->EndDraw());
        if (displayTransform_) displayTransform_->SetInput(0, nullptr);
        context_->SetTarget(surface_.Get());
    }
    target.Reset();
    update.Reset();
    return SUCCEEDED(layer->EndDraw()) && ok && SUCCEEDED(visual->SetContent(layer.Get()));
}

bool Renderer::setPanContent(IDCompositionVisual* visual, ID2D1Bitmap1* source, COLORREF background) {
    const auto size = source ? source->GetPixelSize() : D2D1::SizeU(1, 1);
    return setPanSurface(visual, size, false, [&](Rect area) {
        context_->Clear(d2dColor(background));
        if (source) drawBitmap(source, area, View{}, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    });
}

std::array<Renderer::ReadingPill, 2> Renderer::readingPills(const CanvasAppearance& appearance) const {
    const auto& [track, thumb, active] = *appearance.readingScrollbar;
    const bool contrast = appearance.highContrast;
    const COLORREF surface = contrast ? GetSysColor(COLOR_WINDOW) : appearance.dark ? RGB(20, 20, 20) : RGB(255, 255, 255);
    const COLORREF ink = contrast ? GetSysColor(COLOR_WINDOWTEXT) : appearance.dark ? RGB(240, 240, 240) : RGB(28, 28, 28);
    const float center = (track.left + track.right) / 2, half = thumb.width() / 2 + appearance.dpiScale;
    return {ReadingPill{{center - half, track.top, center + half, track.bottom}, surface,
                        contrast || transparent() ? 1.0f : active ? .75f : .40f},
            ReadingPill{thumb, ink, contrast ? 1.0f : active ? .85f : .65f}};
}

void Renderer::drawReadingPill(ReadingPill pill) {
    setBrushColor(pill.color, pill.opacity);
    const float radius = pill.box.width() / 2;
    context_->FillRoundedRectangle(D2D1::RoundedRect(d2dRect(pill.box), radius, radius), brush_.Get());
}

bool Renderer::setPanControls(const CanvasAppearance& appearance, std::uint64_t budget) {
    if (!appearance.hasControls() && !pan_.scrollbar.front().visual && !pan_.overview && !pan_.gripStyle) return true;
    if (appearance.hasControls() && !brush_) return false;
    const float dpi = appearance.dpiScale;
    const bool restyle = pan_.dpiScale != dpi || pan_.dark != appearance.dark ||
                         pan_.highContrast != appearance.highContrast;
    // Match drawOverlays order. Paint each small translucent surface in canvas
    // coordinates once. Position changes only move its composition visual.
    auto* below = pan_.detail.Get();
    const auto control = [&](PanLayers::Control& layer, Rect box, bool dirty, auto paint) {
        auto& visual = layer.visual;
        if (box.width() <= 0 || box.height() <= 0) {
            if (visual && FAILED(pan_.root->RemoveVisual(visual.Get()))) return false;
            layer = {};
            return true;
        }
        const auto size = D2D1::SizeU(static_cast<UINT>(std::ceil(box.width())),
                                      static_cast<UINT>(std::ceil(box.height())));
        const auto bytes = std::uint64_t{size.width} * size.height * 4;
        if (bytes > budget) return false;
        budget -= bytes;
        if (!visual && (FAILED(composition_->CreateVisual(&visual)) ||
                        FAILED(pan_.root->AddVisual(visual.Get(), TRUE, below)))) return false;
        below = visual.Get();
        if (restyle || dirty || std::abs(layer.width - box.width()) > .01f ||
            std::abs(layer.height - box.height()) > .01f) {
            if (!setPanSurface(visual.Get(), size, true, [&](Rect area) {
                context_->Clear(D2D1::ColorF(0, 0, 0, 0));
                context_->SetTransform(D2D1::Matrix3x2F::Translation(area.left - box.left, area.top - box.top));
                paint();
                context_->SetTransform(D2D1::Matrix3x2F::Identity());
            })) return false;
            layer.width = box.width();
            layer.height = box.height();
        }
        return SUCCEEDED(visual->SetOffsetX(box.left)) && SUCCEEDED(visual->SetOffsetY(box.top));
    };
    const bool active = appearance.readingScrollbar && appearance.readingScrollbar->active;
    const auto pills = appearance.readingScrollbar ? readingPills(appearance) : std::array<ReadingPill, 2>{};
    for (size_t i = 0; i < pills.size(); ++i) {
        if (!control(pan_.scrollbar[i], pills[i].box, active != pan_.active, [&] { drawReadingPill(pills[i]); }))
            return false;
    }
    const auto padded = [dpi](Rect r) {
        return Rect{r.left - dpi, r.top - dpi, r.right + dpi, r.bottom + dpi};
    };
    const auto& nav = appearance.overview;
    const auto& style = appearance.overviewStyle;
    const bool redraw = nav && (!pan_.overview || pan_.overviewStyle != style ||
        nav->thumbnail != pan_.overview->thumbnail || nav->handle != pan_.overview->handle);
    if (!control(pan_.panel, nav ? padded(nav->panel) : Rect{}, redraw,
                 [&] { drawOverviewPanel(*nav, style, View{}, dpi); }) ||
        !control(pan_.indicator, nav ? padded(nav->visible) : Rect{}, redraw,
                 [&] { drawOverviewIndicator(*nav, style, dpi); })) return false;
    const auto& grip = appearance.readingGrip;
    if (!control(pan_.grip, grip ? grip->rectangle : Rect{}, grip != pan_.gripStyle,
                 [&] { drawReadingGrip(appearance, chromePalette(appearance.dark, appearance.highContrast)); }))
        return false;
    pan_.gripStyle = grip;
    pan_.overview = nav;
    pan_.overviewStyle = style;
    pan_.active = active;
    pan_.dpiScale = dpi;
    pan_.dark = appearance.dark;
    pan_.highContrast = appearance.highContrast;
    return true;
}

bool Renderer::presentPan(Point canvas, Rect destination, float scale, const CanvasAppearance& appearance) {
    const auto background = appearance.background;
    const auto size = image_->GetPixelSize();
    // Bound the transient copies, including the detail layer, independently of zoom.
    const auto bytes = std::uint64_t{size.width} * size.height * 4 + detail_.bytes();
    if (bytes > nativeRegionByteLimit) return false;
    if (!pan_.root || pan_.source.Get() != image_.Get() || pan_.color != background ||
        pan_.managed != displayProfileActive_) {
        PanLayers layers;
        if (FAILED(composition_->CreateVisual(&layers.root)) ||
            FAILED(composition_->CreateVisual(&layers.background)) ||
            FAILED(composition_->CreateVisual(&layers.preview)) ||
            FAILED(composition_->CreateVisual(&layers.detail)) ||
            !setPanContent(layers.background.Get(), nullptr, background) ||
            !setPanContent(layers.preview.Get(), image_.Get(), background) ||
            FAILED(layers.root->AddVisual(layers.background.Get(), FALSE, nullptr)) ||
            FAILED(layers.root->AddVisual(layers.preview.Get(), TRUE, layers.background.Get())) ||
            FAILED(layers.root->AddVisual(layers.detail.Get(), TRUE, layers.preview.Get()))) return false;
        layers.source = image_;
        layers.color = background;
        layers.managed = displayProfileActive_;
        pan_ = std::move(layers);
    }
    // Large native crops can be updated in place by setDetail.
    if (pan_.crop.Get() != detail_.bitmap.Get() || pan_.cropGeneration != detail_.generation) {
        if (detail_.bitmap) {
            if (!setPanContent(pan_.detail.Get(), detail_.bitmap.Get(), background)) return false;
        } else if (FAILED(pan_.detail->SetContent(nullptr))) return false;
        pan_.crop = detail_.bitmap;
        pan_.cropGeneration = detail_.generation;
    }
    const auto place = [](IDCompositionVisual* visual, float x, float y, float sx, float sy) {
        return SUCCEEDED(visual->SetTransform(D2D1::Matrix3x2F(sx, 0, 0, sy, x, y)));
    };
    if (!place(pan_.background.Get(), 0, 0, canvas.x, canvas.y) ||
        !place(pan_.preview.Get(), destination.left, destination.top,
               destination.width() / size.width, destination.height() / size.height)) return false;
    if (pan_.crop) {
        const auto& r = detail_.region;
        if (!place(pan_.detail.Get(), destination.left + r.source.x * scale, destination.top + r.source.y * scale,
                   r.source.width * scale / r.width, r.source.height * scale / r.height)) return false;
    }
    if (!setPanControls(appearance, nativeRegionByteLimit - bytes)) return false;
    if (FAILED(compositionTarget_->SetRoot(pan_.root.Get())) || FAILED(composition_->Commit())) return false;
    compositionVisible_ = true;
    return true;
}

void Renderer::drawComparison(const View& view, Point canvas, Point image, const CanvasAppearance& appearance,
                              D2D1_COLOR_F background) {
    const auto& pair = *appearance.comparison;
    const auto pane = compareViewport(canvas, pair.split);
    const float dpi = appearance.dpiScale;
    const auto palette = chromePalette(appearance.dark, appearance.highContrast);
    const bool profile = displayProfileActive_;
    D2D1::Matrix3x2F original;
    context_->GetTransform(&original);
    const float height = std::round(ui::meta * dpi);
    if (!compareFont_ || compareFont_->GetFontSize() != height) {
        ComPtr<IDWriteFactory> factory;
        if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                         reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) &&
            SUCCEEDED(factory->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_MEDIUM,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, height, L"", compareFont_.ReleaseAndGetAddressOf()))) {
            compareFont_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            compareFont_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            compareFont_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    }
    const auto drawSide = [&](bool left) {
        const float x = left ? 0 : canvas.x - pane.x;
        context_->SetTransform(D2D1::Matrix3x2F::Translation(x, 0) * original);
        context_->PushAxisAlignedClip(D2D1::RectF(0, 0, pane.x, pane.y), D2D1_ANTIALIAS_MODE_ALIASED);
        displayProfileActive_ = profile && (left ? pair.managed : appearance.manageDisplay);
        if (left) drawImage(pair.view, pane, pair.source, appearance, background, pair.reference);
        else drawImage(view, pane, image, appearance, background);
        if (compareFont_ && pane.x > 46 * dpi && pane.y > 40 * dpi) {
            const bool active = !pair.split || left == pair.leftActive;
            const auto& label = left ? pair.leftLabel : pair.rightLabel;
            const float width = std::min(174 * dpi, pane.x - 16 * dpi);
            const float top = std::round(8 * dpi);
            const float start = std::round((pane.x - width) / 2);
            const auto box = D2D1::RectF(start, top, start + width, top + std::round(24 * dpi));
            setBrushColor(active ? palette.accent : palette.chrome);
            context_->FillRoundedRectangle(D2D1::RoundedRect(box, 6 * dpi, 6 * dpi), brush_.Get());
            setBrushColor(active ? palette.accentText : palette.text);
            const auto count = width < 155 * dpi ? 1u : static_cast<UINT32>(label.size());
            context_->DrawText(label.c_str(), count, compareFont_.Get(), box, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        context_->PopAxisAlignedClip();
        context_->SetTransform(original);
    };
    if (pair.split || pair.showA) drawSide(true);
    if (pair.split || !pair.showA) drawSide(false);
    if (pair.split) {
        setBrushColor(palette.border);
        context_->FillRectangle(D2D1::RectF(pane.x, 0, pane.x + 1, canvas.y), brush_.Get());
    }
    displayProfileActive_ = profile && appearance.manageDisplay;
}

void Renderer::drawImage(const View& view, Point canvas, Point image, const CanvasAppearance& appearance,
                         D2D1_COLOR_F background, ID2D1Bitmap1* reference) {
    const float dpiScale = appearance.dpiScale;
    const Rect destination = view.bounds(canvas, image);
    if (appearance.shadow && brush_) {
        drawImageShadow(destination, dpiScale, [&](Rect strip, float opacity) {
            brush_->SetColor(D2D1::ColorF(0, 0, 0, opacity));
            context_->FillRectangle(d2dRect(strip), brush_.Get());
        });
    }
    if ((reference ? appearance.comparison->checker : appearance.checker) && !appearance.canvasChecker)
        drawChecker(destination, appearance.dark, dpiScale);
    const float scale = view.scale(canvas, image);
    const auto chooseInterpolation = [&](Point source, D2D1_SIZE_U bitmap) {
        const bool native = source.x == bitmap.width && source.y == bitmap.height;
        if (appearance.pixels || (scale == 1 && native))
            return D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR;
        const float ratio = scale * std::max(source.x / bitmap.width, source.y / bitmap.height);
        // Reuse the uploaded textures between ticks. The exact target
        // always gets the normal reconstruction filter below.
        if (appearance.motion == CanvasMotion::Wheel) return !warp_ && ratio < .75f ?
            D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR : D2D1_INTERPOLATION_MODE_LINEAR;
        if (appearance.motion != CanvasMotion::Still) {
            // The worker's crop is already close to the screen's sampling density.
            // WARP need only interpolate it; a second high-quality reduction is costly.
            if (warp_) return appearance.motion == CanvasMotion::Pan || ratio < .75f ?
                D2D1_INTERPOLATION_MODE_LINEAR : D2D1_INTERPOLATION_MODE_CUBIC;
            // Keep the same reconstruction filter through button release
            // when a native crop is displayed within a 2:1 reduction.
            if (ratio < .75f && (!native || ratio < .5f)) return D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR;
        }
        // Fine patterns can survive a first reduction. Sample pixel coverage
        // whenever the preview or detail texture is reduced again on screen.
        if (ratio < 1) return D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC;
        return D2D1_INTERPOLATION_MODE_CUBIC;
    };
    Rect screen{};
    Rect coverage{};
    auto* detailBitmap = reference ? nullptr : linearImageActive_ ? detail_.linear.Get() : detail_.bitmap.Get();
    if (detailBitmap) {
        const auto& r = detail_.region.source;
        const Rect local = view.mirror(orientRect({static_cast<float>(r.x), static_cast<float>(r.y),
            static_cast<float>(r.x + r.width), static_cast<float>(r.y + r.height)}, image, view.turns), view.orientedSize(image));
        screen = {destination.left + local.left * scale, destination.top + local.top * scale,
                  destination.left + local.right * scale, destination.top + local.bottom * scale};
        const float targetX = appearance.comparison ? 1.f : width_ / canvas.x, targetY = height_ / canvas.y;
        // A fractional bitmap edge only covers part of a pixel. Leave its
        // preview intact instead of clearing it to the canvas background.
        coverage = {std::ceil(screen.left * targetX) / targetX, std::ceil(screen.top * targetY) / targetY,
                    std::floor(screen.right * targetX) / targetX, std::floor(screen.bottom * targetY) / targetY};
    }
    const bool showDetail = detailBitmap && coverage.width() > 0 && coverage.height() > 0;
    const bool needsPreview = !showDetail ||
        coverage.left > std::max(destination.left, 0.0f) || coverage.top > std::max(destination.top, 0.0f) ||
        coverage.right < std::min(destination.right, canvas.x) || coverage.bottom < std::min(destination.bottom, canvas.y);
    // Two source-over draws would count alpha twice on a transparent target.
    // Replace the preview region as soon as the detail bitmap is ready there.
    const float opacity = appearance.alpha && transparent() ? 1.0f : appearance.detailOpacity;
    const bool blending = opacity < 1;
    if (needsPreview || blending) {
        auto* preview = reference ? reference : linearImageActive_ ? linearBitmap_.Get() : image_.Get();
        const auto raster = pixelBounds(destination);
        if (!appearance.comparison && !linearImageActive_ && fitImage_ && view.mode == ZoomMode::Fit && !appearance.pixels && !view.turns && !view.flipX && !view.flipY &&
            raster.width() == fitImage_->GetPixelSize().width && raster.height() == fitImage_->GetPixelSize().height)
            drawBitmap(fitImage_.Get(), raster, view, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        else
            drawBitmap(preview, destination, view, chooseInterpolation(image, preview->GetPixelSize()));
    }
    if (showDetail && coverage.right > 0 && coverage.bottom > 0 && coverage.left < canvas.x && coverage.top < canvas.y) {
        // Blend the composited region so the preview cannot fill holes in an alpha image.
        const bool layer = appearance.alpha && blending;
        const bool replace = appearance.alpha && (needsPreview || blending);
        if (layer) context_->PushLayer(D2D1::LayerParameters1(d2dRect(coverage), nullptr,
            D2D1_ANTIALIAS_MODE_ALIASED, D2D1::IdentityMatrix(), opacity), nullptr);
        const bool clip = coverage.left > 0 || coverage.top > 0 || coverage.right < canvas.x || coverage.bottom < canvas.y;
        if (clip) context_->PushAxisAlignedClip(d2dRect(coverage), D2D1_ANTIALIAS_MODE_ALIASED);
        if (replace) {
            context_->Clear(background);
            if (appearance.checker || appearance.canvasChecker) drawChecker(coverage, appearance.dark, dpiScale);
        }
        const Point source{static_cast<float>(detail_.region.source.width), static_cast<float>(detail_.region.source.height)};
        drawBitmap(detailBitmap, screen, view, chooseInterpolation(source, detailBitmap->GetPixelSize()),
                   layer ? 1.0f : opacity);
        if (clip) context_->PopAxisAlignedClip();
        if (layer) context_->PopLayer();
    }
}

void Renderer::drawReadingGrip(const CanvasAppearance& appearance, const ChromePalette& palette) {
    const float dpiScale = appearance.dpiScale;
    const bool highContrast = appearance.highContrast;
    if (appearance.readingGrip && brush_) {
        auto [box, edge, marked] = *appearance.readingGrip;
        // The painted tab is shallower than its hover and click area.
        const bool side = edge == ReadingEdge::Left || edge == ReadingEdge::Right;
        const float depth = std::round((side ? box.width() : box.height()) / 2);
        switch (edge) {
        case ReadingEdge::Left: box.right = box.left + depth; break;
        case ReadingEdge::Right: box.left = box.right - depth; break;
        case ReadingEdge::Bottom: box.top = box.bottom - depth; break;
        case ReadingEdge::Top: box.bottom = box.top + depth; break;
        }
        const auto fromEdge = [&](float along, float inside) -> D2D1_POINT_2F {
            const float x = (box.left + box.right) / 2, y = (box.top + box.bottom) / 2;
            switch (edge) {
            case ReadingEdge::Left: return {box.left + inside, y + along};
            case ReadingEdge::Right: return {box.right - inside, y + along};
            case ReadingEdge::Bottom: return {x + along, box.bottom - inside};
            case ReadingEdge::Top: return {x + along, box.top + inside};
            }
            return {x, y};
        };
        Rect shell = box;
        const float radius = std::min(3 * dpiScale, depth / 2);
        switch (edge) {
        case ReadingEdge::Left: shell.left -= radius; break;
        case ReadingEdge::Right: shell.right += radius; break;
        case ReadingEdge::Bottom: shell.bottom += radius; break;
        case ReadingEdge::Top: shell.top -= radius; break;
        }
        const auto antialias = context_->GetAntialiasMode();
        context_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        context_->PushAxisAlignedClip(d2dRect(box), D2D1_ANTIALIAS_MODE_ALIASED);
        setBrushColor(palette.chrome, highContrast ? 1.0f : .89f);
        const auto outline = D2D1::RoundedRect(d2dRect(shell), radius, radius);
        context_->FillRoundedRectangle(outline, brush_.Get());
        setBrushColor(highContrast ? palette.text : palette.border);
        context_->DrawRoundedRectangle(outline, brush_.Get(), dpiScale);
        setBrushColor(marked ? palette.accent : palette.text);
        const float center = depth / 2;
        const float back = center - .875f * dpiScale;
        const auto tip = fromEdge(0, center + .875f * dpiScale);
        context_->DrawLine(fromEdge(-2.75f * dpiScale, back), tip, brush_.Get(), 1.2f * dpiScale);
        context_->DrawLine(tip, fromEdge(2.75f * dpiScale, back), brush_.Get(), 1.2f * dpiScale);
        context_->PopAxisAlignedClip();
        context_->SetAntialiasMode(antialias);
    }
}

void Renderer::drawOverlays(const View& view, Point canvas, const CanvasAppearance& appearance) {
    const float dpiScale = appearance.dpiScale;
    const bool dark = appearance.dark, highContrast = appearance.highContrast;
    const auto palette = chromePalette(dark, highContrast);
    if (brush_ && !appearance.visionMarks.empty()) {
        for (const auto& mark : appearance.visionMarks) {
            const auto bounds = d2dRect(mark.rectangle);
            const bool outline = mark.qr || mark.region || highContrast;
            if (!mark.qr && !highContrast) {
                setBrushColor(palette.accent, mark.selected ? 0.43f : 0.17f);
                context_->FillRectangle(bounds, brush_.Get());
            }
            if (outline) {
                setBrushColor(palette.accent);
                context_->DrawRectangle(bounds, brush_.Get(), 2 * dpiScale);
            }
        }
    }
    drawNavigation(canvas, appearance, palette);
    if (appearance.readingScrollbar && brush_) {
        for (const auto& pill : readingPills(appearance)) drawReadingPill(pill);
    }
    if (appearance.overview) {
        drawOverviewPanel(*appearance.overview, appearance.overviewStyle, view, dpiScale);
        drawOverviewIndicator(*appearance.overview, appearance.overviewStyle, dpiScale);
    }
    drawReadingGrip(appearance, palette);
    if (appearance.resizeCueOpacity > 0 && brush_ && canvas.x > 2 * dpiScale && canvas.y > 2 * dpiScale) {
        setBrushColor(palette.accent, .5f * appearance.resizeCueOpacity);
        const float inset = .5f * dpiScale;
        context_->DrawRectangle(D2D1::RectF(inset, inset, canvas.x - inset, canvas.y - inset), brush_.Get(), dpiScale);
    }
    if (appearance.dropCue && brush_ && !highContrast) {
        setBrushColor(palette.accent, .06f);
        context_->FillRectangle(D2D1::RectF(0, 0, canvas.x, canvas.y), brush_.Get());
    }
}

bool Renderer::draw(const View& view, Point image, const CanvasAppearance& appearance) {
    RECT client{};
    if (!image_ || !GetClientRect(canvas_, &client) || IsRectEmpty(&client)) return false;
    linearImageActive_ = false;
    sample_.reset();
    if (!appearance.comparison && !appearance.webtoon && !transparent() && linearBitmap_ && !floatFailed_ && displayColor_.advanced &&
        (!hdrImage_ || (displayColor_.hdr && hdrEnabled_))) {
        if (prepareLinearEffect() && drawFrame(view, image, appearance, client, true)) return true;
        // Never submit an unmapped HDR texture or draw gamma-encoded BGRA into a stale FP16 chain.
        floatFailed_ = true;
        linearImageActive_ = false;
        sample_.reset();
    }
    return drawFrame(view, image, appearance, client, false);
}

bool Renderer::drawFrame(const View& view, Point image, const CanvasAppearance& appearance, RECT client, bool floating) {
    const bool measure = diagnostics_ && !memory_.afterFirstPresent;
    const auto drawStart = measure ? Clock::now() : Clock::time_point{};
    const bool keepBuffers = appearance.liveResize && !appearance.comparison && !transparent() && width_ && height_;
    if (!transparent() && !setPresentationFormat(floating)) return false;
    if (!resize(static_cast<UINT>(client.right), static_cast<UINT>(client.bottom), keepBuffers)) return false;
    const Point canvas{static_cast<float>(client.right), static_cast<float>(client.bottom)};
    const bool stretch = width_ != canvas.x || height_ != canvas.y;
    const bool legacyLinear = !appearance.comparison && !appearance.webtoon && linearBitmap_ && !hdrImage_ &&
                              appearance.manageDisplay && !transparent() && !floatOutput();
    const bool manage = appearance.manageDisplay || (appearance.comparison && appearance.comparison->managed);
    displayProfileActive_ = !floatOutput() && manage && buildDisplayTransform(legacyLinear);
    linearImageActive_ = floating || (legacyLinear && displayProfileActive_);
    const auto background = transparent() ? D2D1::ColorF(0, 0, 0, 0) : uiColor(d2dColor(appearance.background));
    const bool overlay = appearance.needsCanvasOverlay();
    const bool controls = appearance.hasControls();
    if (appearance.motion != CanvasMotion::Pan) {
        panUnavailable_ = false;
    } else if (!panUnavailable_ && warp_ && composed() && !floatOutput() && !linearImageActive_ &&
               !captureCanvas_ && !stretch && !appearance.liveResize && !appearance.pixels &&
               !view.turns && !view.flipX && !view.flipY && !appearance.shadow && !appearance.checker &&
               !appearance.canvasChecker && !appearance.webtoon && !appearance.comparison && !overlay &&
               (!controls || view.mode == ZoomMode::Reading) && appearance.detailOpacity >= 1) {
        if (presentPan(canvas, view.bounds(canvas, image), view.scale(canvas, image), appearance)) return true;
        // Avoid retrying a failed allocation on every pointer message.
        panUnavailable_ = true;
    }
    context_->BeginDraw();
    // The visual maps the old buffer to the current viewport during the native sizing loop.
    if (stretch) context_->SetTransform(D2D1::Matrix3x2F::Scale(width_ / canvas.x, height_ / canvas.y));
    context_->Clear(background);
    if (appearance.canvasChecker) drawChecker({0, 0, canvas.x, canvas.y}, appearance.dark, appearance.dpiScale);
    if (appearance.webtoon) drawReadingTiles(canvas, appearance);
    else if (appearance.comparison) drawComparison(view, canvas, image, appearance, background);
    else drawImage(view, canvas, image, appearance, background);
    if (overlay || controls) drawOverlays(view, canvas, appearance);
    if (stretch) context_->SetTransform(D2D1::Matrix3x2F::Identity());
    const HRESULT result = context_->EndDraw();
    if (displayTransform_) displayTransform_->SetInput(0, nullptr);
    if (nativeWhite_) nativeWhite_->SetInput(0, nullptr);
    if (nativeToneMap_) nativeToneMap_->SetInput(0, nullptr);
    if (displayOpacity_) displayOpacity_->SetInput(0, nullptr);
    if (FAILED(result)) {
        if (displayProfileActive_) {
            displayProfileActive_ = false;
            displayProfileFailed_ = true;
            displayTransform_.Reset();
            displayOpacity_.Reset();
            InvalidateRect(layeredWindow_ ? layeredWindow_ : canvas_, nullptr, FALSE);
        }
        context_->SetTarget(nullptr);
        surface_.Reset();
        return false;
    }
    const auto presentStart = measure ? Clock::now() : Clock::time_point{};
    if (std::exchange(captureCanvas_, false) && surface_->GetPixelFormat().format == DXGI_FORMAT_B8G8R8A8_UNORM &&
        static_cast<std::uint64_t>(width_) * height_ * 4 <= layeredSurfaceLimit) {
        try { canvasSnapshot_ = readBitmap(context_.Get(), surface_.Get()); }
        catch (const std::bad_alloc&) { canvasSnapshot_ = {}; }
    }
    if (diagnostics_ && floatOutput() && (measure || (!appearance.liveResize && appearance.motion == CanvasMotion::Still)))
        sampleOutput();
    const bool ok = transparent() ? presentLayered(appearance.titleHoverHeight) :
        SUCCEEDED(swap_->Present(0, 0)) && (!composed() || presentComposed({client.right, client.bottom}));
    if (ok && measure) {
        timing_.drawMs = elapsedMs(drawStart, presentStart);
        timing_.presentMs = elapsedMs(presentStart, Clock::now());
        memory_.afterFirstPresent = privateBytes();
    }
    return ok;
}

void Renderer::sampleOutput() {
    ComPtr<ID3D11Texture2D> backBuffer, staging;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&backBuffer)))) return;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(d3d_->CreateTexture2D(&desc, nullptr, &staging))) return;
    ComPtr<ID3D11DeviceContext> context;
    d3d_->GetImmediateContext(&context);
    const D3D11_BOX point{width_ / 2, height_ / 2, 0, width_ / 2 + 1, height_ / 2 + 1, 1};
    context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, backBuffer.Get(), 0, &point);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return;
    const auto* p = static_cast<const std::uint16_t*>(map.pData);
    sample_ = std::array{halfToFloat(p[0]), halfToFloat(p[1]), halfToFloat(p[2]), halfToFloat(p[3])};
    context->Unmap(staging.Get(), 0);
}

} // namespace ippview
