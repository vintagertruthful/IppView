#include "localization.h"
#include "image_actions.h"
#include "chrome_theme.h"
#include "win_handle.h"

#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <roapi.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <cmath>
#include <cstring>
#include <limits>
#ifdef IPPVIEW_JXL
#include "png_bands.h"
#endif

namespace ippview {
namespace sharing {
using namespace winrt::Windows::ApplicationModel::DataTransfer;
using namespace winrt::Windows::Storage;

winrt::fire_and_forget provideFile(DataRequest request, std::filesystem::path path) {
    try {
        const auto deferral = request.GetDeferral();
        try {
            const auto file = co_await StorageFile::GetFileFromPathAsync(path.native());
            request.Data().Properties().Title(file.Name());
            request.Data().RequestedOperation(DataPackageOperation::Copy);
            request.Data().SetStorageItems(winrt::single_threaded_vector<IStorageItem>({file}));
        } catch (const winrt::hresult_error&) {
            try { request.FailWithDisplayText(tr(L"无法读取要分享的图片文件。")); } catch (const winrt::hresult_error&) {}
        }
        deferral.Complete();
    } catch (const winrt::hresult_error&) {}
}
} // namespace sharing

struct FileSharing::State {
    HRESULT runtime = RoInitialize(RO_INIT_SINGLETHREADED);
    sharing::DataTransferManager manager{nullptr};
    sharing::DataTransferManager::DataRequested_revoker subscription;

    ~State() {
        subscription.revoke();
        manager = nullptr;
        if (SUCCEEDED(runtime)) RoUninitialize();
    }
};

FileSharing::FileSharing() = default;
FileSharing::~FileSharing() = default;

bool FileSharing::show(HWND owner, const std::filesystem::path& path) {
    try {
        if (!state_) state_ = std::make_unique<State>();
        if (FAILED(state_->runtime)) return false;
        const auto interop = winrt::get_activation_factory<sharing::DataTransferManager, IDataTransferManagerInterop>();
        if (!state_->manager)
            winrt::check_hresult(interop->GetForWindow(owner, winrt::guid_of<sharing::IDataTransferManager>(),
                                                      winrt::put_abi(state_->manager)));
        state_->subscription = state_->manager.DataRequested(winrt::auto_revoke, [path](const auto&, const auto& args) {
            sharing::provideFile(args.Request(), path);
        });
        winrt::check_hresult(interop->ShowShareUIForWindow(owner));
        return true;
    } catch (...) {
        return false;
    }
}

namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

class Clipboard {
public:
    explicit Clipboard(HWND owner) : opened_(OpenClipboard(owner) != FALSE) {}
    ~Clipboard() { if (opened_) CloseClipboard(); }
    explicit operator bool() const { return opened_; }
private:
    bool opened_;
};

bool putClipboard(HWND owner, UINT format, HGLOBAL data) {
    const Clipboard clipboard(owner);
    if (clipboard && EmptyClipboard() && SetClipboardData(format, data)) return true;
    GlobalFree(data);
    return false;
}

ComPtr<IWICImagingFactory> wicFactory() {
    ComPtr<IWICImagingFactory> factory;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    return factory;
}

PixelBuffer readBitmap(IWICImagingFactory* factory, IWICBitmapSource* source) {
    UINT width{}, height{};
    if (FAILED(source->GetSize(&width, &height)) || !width || !height ||
        static_cast<std::uint64_t>(width) * height > 64ull * 1024 * 1024 / 4) return {};
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom))) return {};
    PixelBuffer pixels{width, height, std::vector<std::uint8_t>(static_cast<size_t>(width) * height * 4)};
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.bgra.size()), pixels.bgra.data())))
        return {};
    return pixels;
}

void jpegBgr(const BYTE* source, PixelAlpha alpha, BYTE* target) {
    if (source[3] == 255) {
        std::memcpy(target, source, 3);
        return;
    }
    for (unsigned c = 0; c < 3; ++c) {
        const int premultiplied = alpha == PixelAlpha::Straight ? (source[c] * source[3] + 127) / 255 : source[c];
        target[c] = static_cast<BYTE>(std::min(255, premultiplied + 255 - source[3]));
    }
}

bool encodePicture(IWICImagingFactory* factory, IStream* stream, const PixelBuffer& pixels,
                   PictureFormat format, float quality, const std::function<bool()>& canContinue = {}) {
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> options;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<IWICFormatConverter> converter;
    const bool jpeg = format == PictureFormat::Jpeg;
    const bool bmp = format == PictureFormat::Bmp;
    const auto& container = jpeg ? GUID_ContainerFormatJpeg : bmp ? GUID_ContainerFormatBmp : GUID_ContainerFormatPng;
    if (FAILED(factory->CreateEncoder(container, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, &options))) return false;
    if (jpeg && options) {
        PROPBAG2 property{};
        property.pstrName = const_cast<wchar_t*>(L"ImageQuality");
        VARIANT value{};
        value.vt = VT_R4;
        value.fltVal = quality;
        if (FAILED(options->Write(1, &property, &value))) return false;
    }
    if (FAILED(frame->Initialize(options.Get())) || FAILED(frame->SetSize(pixels.width, pixels.height))) return false;
    if (jpeg || bmp) {
        const auto stride = (pixels.width * 3 + 3) & ~3u;
        std::vector<BYTE> row(stride);
        auto target = GUID_WICPixelFormat24bppBGR;
        if (FAILED(frame->SetPixelFormat(&target)) || !IsEqualGUID(target, GUID_WICPixelFormat24bppBGR)) return false;
        const unsigned checkRows = std::max(1u, 1024u * 1024 / pixels.width);
        for (unsigned y = 0; y < pixels.height; ++y) {
            if (canContinue && y % checkRows == 0 && !canContinue()) return false;
            const auto* source = pixels.bgra.data() + static_cast<size_t>(y) * pixels.width * 4;
            for (unsigned x = 0; x < pixels.width; ++x, source += 4)
                jpegBgr(source, pixels.alpha, row.data() + x * 3);
            if (FAILED(frame->WritePixels(1, stride, stride, row.data()))) return false;
        }
        return SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    }
    auto target = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&target)) || !IsEqualGUID(target, GUID_WICPixelFormat32bppBGRA)) return false;
    if (pixels.alpha == PixelAlpha::Straight) {
        if (FAILED(frame->WritePixels(pixels.height, pixels.width * 4, static_cast<UINT>(pixels.bgra.size()),
                                     const_cast<BYTE*>(pixels.bgra.data())))) return false;
        return SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    }
    if (FAILED(factory->CreateBitmapFromMemory(pixels.width, pixels.height, GUID_WICPixelFormat32bppPBGRA,
                    pixels.width * 4, static_cast<UINT>(pixels.bgra.size()), const_cast<BYTE*>(pixels.bgra.data()), &bitmap)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    return SUCCEEDED(frame->WriteSource(converter.Get(), nullptr)) && SUCCEEDED(frame->Commit()) &&
           SUCCEEDED(encoder->Commit());
}

bool encodePicture(IWICImagingFactory* factory, const fs::path& path, const PixelBuffer& pixels,
                   PictureFormat format, unsigned jpegQuality, const std::function<bool()>& canContinue = {}) {
    ComPtr<IWICStream> stream;
    return factory && SUCCEEDED(factory->CreateStream(&stream)) &&
           SUCCEEDED(stream->InitializeFromFilename(win32Path(path).c_str(), GENERIC_WRITE)) &&
           encodePicture(factory, stream.Get(), pixels, format, jpegQuality / 100.0f, canContinue);
}

struct RenameDialog {
    fs::path path;
    bool dark, highContrast;
};

constexpr int nameEdit = 202, nameStatus = 209;

std::wstring readRenameField(HWND dialog) {
    wchar_t buffer[256]{};
    GetDlgItemTextW(dialog, nameEdit, buffer, static_cast<int>(std::size(buffer)));
    return buffer;
}

bool validateRenameField(HWND dialog, std::wstring_view name) {
    const wchar_t* error = L"";
    if (name.empty() || name.back() == L' ' || name.back() == L'.' ||
        name.find_first_of(L"<>:\"/\\|?*") != std::wstring_view::npos ||
        std::ranges::any_of(name, [](wchar_t ch) { return ch < L' '; }))
        error = tr(L"请输入有效的 Windows 文件名。");
    else if (!isImagePath(fs::path(name)))
        error = tr(L"请保留原扩展名，或使用 IppView 支持的图片扩展名。");
    SetDlgItemTextW(dialog, nameStatus, error);
    EnableWindow(GetDlgItem(dialog, IDOK), !*error);
    return !*error;
}

INT_PTR CALLBACK renameDialog(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        const auto& state = *reinterpret_cast<RenameDialog*>(lp);
        const auto name = state.path.filename();
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        styleUtilityDialog(dialog, state.dark, state.highContrast, CornerTarget::FileDialogs);
        const HWND edit = GetDlgItem(dialog, nameEdit);
        SendMessageW(edit, EM_SETLIMITTEXT, 255, 0);
        SetDlgItemTextW(dialog, nameEdit, name.c_str());
        validateRenameField(dialog, name.native());
        SetFocus(edit);
        SendMessageW(edit, EM_SETSEL, 0, static_cast<LPARAM>(name.stem().native().size()));
        return FALSE;
    }
    auto* state = reinterpret_cast<RenameDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    if (message == WM_COMMAND) {
        const auto id = LOWORD(wp);
        if (id == IDCANCEL) { EndDialog(dialog, IDCANCEL); return TRUE; }
        if (id == nameEdit && HIWORD(wp) == EN_CHANGE) {
            validateRenameField(dialog, readRenameField(dialog));
            return TRUE;
        }
        if (id == IDOK) {
            const auto name = readRenameField(dialog);
            if (validateRenameField(dialog, name)) {
                state->path = name;
                EndDialog(dialog, IDOK);
            }
            return TRUE;
        }
    }
    if (message == WM_CLOSE) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return utilityDialogColors(message, wp, state->dark, state->highContrast,
                               reinterpret_cast<HWND>(lp) == GetDlgItem(dialog, nameStatus));
}

struct SavePathDialog {
    const wchar_t* title;
    fs::path path;
    bool dark, highContrast;
};

constexpr int savePathLabel = 420, savePathField = 421, savePathStatus = 422;

INT_PTR CALLBACK savePathDialog(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        const auto& state = *reinterpret_cast<SavePathDialog*>(lp);
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        styleUtilityDialog(dialog, state.dark, state.highContrast, CornerTarget::FileDialogs);
        SetWindowTextW(dialog, state.title);
        SetDlgItemTextW(dialog, savePathLabel, tr(L"完整文件路径"));
        SetDlgItemTextW(dialog, IDOK, tr(L"保存"));
        SetDlgItemTextW(dialog, IDCANCEL, tr(L"取消"));
        const auto edit = GetDlgItem(dialog, savePathField);
        SendMessageW(edit, EM_SETLIMITTEXT, 32766, 0);
        SetWindowTextW(edit, state.path.c_str());
        SetFocus(edit);
        const auto nameStart = state.path.native().size() - state.path.filename().native().size();
        SendMessageW(edit, EM_SETSEL, nameStart, nameStart + state.path.stem().native().size());
        return FALSE;
    }
    auto* state = reinterpret_cast<SavePathDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(wp) == IDOK) {
        const auto edit = GetDlgItem(dialog, savePathField);
        std::wstring input(static_cast<size_t>(GetWindowTextLengthW(edit)) + 1, L'\0');
        input.resize(GetWindowTextW(edit, input.data(), static_cast<int>(input.size())));
        fs::path path(input);
        const auto name = path.filename().native();
        const DWORD attr = GetFileAttributesW(path.parent_path().c_str());
        if (path.is_absolute() && !name.empty() && name.back() != L'.' && name.back() != L' ' &&
            name.find_first_of(L"<>:\"/\\|?*") == std::wstring::npos &&
            std::ranges::none_of(name, [](wchar_t ch) { return ch < L' '; }) &&
            attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            state->path = std::move(path);
            EndDialog(dialog, IDOK);
        } else {
            SetDlgItemTextW(dialog, savePathStatus, tr(L"请输入有效的文件名和已存在的目录。"));
        }
        return TRUE;
    }
    return utilityDialogColors(message, wp, state->dark, state->highContrast,
                               reinterpret_cast<HWND>(lp) == GetDlgItem(dialog, savePathStatus));
}
} // namespace

PixelBuffer resizePicture(const PixelBuffer& pixels, unsigned width, unsigned height) {
    const auto factory = wicFactory();
    ComPtr<IWICBitmap> bitmap;
    ComPtr<IWICBitmapScaler> scaler;
    if (!factory || FAILED(factory->CreateBitmapFromMemory(pixels.width, pixels.height, GUID_WICPixelFormat32bppPBGRA,
                        pixels.width * 4, static_cast<UINT>(pixels.bgra.size()), const_cast<BYTE*>(pixels.bgra.data()), &bitmap)) ||
        FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(bitmap.Get(), width, height, WICBitmapInterpolationModeFant))) return {};
    PixelBuffer result{width, height, std::vector<std::uint8_t>(static_cast<size_t>(width) * height * 4)};
    if (FAILED(scaler->CopyPixels(nullptr, width * 4, static_cast<UINT>(result.bgra.size()), result.bgra.data()))) return {};
    return result;
}

PixelBuffer orientPixels(const PixelBuffer& pixels, const View& view) {
    const unsigned w = pixels.width, h = pixels.height;
    if (!w || !h || pixels.bgra.empty()) return {};
    if (!view.turns && !view.flipX && !view.flipY) return pixels;
    const unsigned width = view.turns % 2 ? h : w, height = view.turns % 2 ? w : h;
    PixelBuffer result{width, height, std::vector<std::uint8_t>(pixels.bgra.size())};
    result.alpha = pixels.alpha;
    for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
        unsigned dx = x, dy = y;
        switch (view.turns & 3) {
        case 1: dx = h - 1 - y; dy = x; break;
        case 2: dx = w - 1 - x; dy = h - 1 - y; break;
        case 3: dx = y; dy = w - 1 - x; break;
        }
        if (view.flipX) dx = width - 1 - dx;
        if (view.flipY) dy = height - 1 - dy;
        std::memcpy(result.bgra.data() + (static_cast<size_t>(dy) * width + dx) * 4,
                    pixels.bgra.data() + (static_cast<size_t>(y) * w + x) * 4, 4);
    }
    return result;
}

bool copyPicture(HWND owner, const PixelBuffer& pixels) {
    if (pixels.bgra.empty()) return false;
    const auto data = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(BITMAPV5HEADER) + pixels.bgra.size());
    if (!data) return false;
    auto* header = static_cast<BITMAPV5HEADER*>(GlobalLock(data));
    if (!header) { GlobalFree(data); return false; }
    header->bV5Size = sizeof(*header);
    header->bV5Width = static_cast<LONG>(pixels.width);
    header->bV5Height = -static_cast<LONG>(pixels.height);
    header->bV5Planes = 1;
    header->bV5BitCount = 32;
    header->bV5Compression = BI_BITFIELDS;
    header->bV5SizeImage = static_cast<DWORD>(pixels.bgra.size());
    header->bV5RedMask = 0x00ff0000;
    header->bV5GreenMask = 0x0000ff00;
    header->bV5BlueMask = 0x000000ff;
    header->bV5AlphaMask = 0xff000000;
    header->bV5CSType = LCS_sRGB;
    header->bV5Intent = LCS_GM_IMAGES;
    auto* target = reinterpret_cast<BYTE*>(header + 1);
    for (size_t i = 0; i < pixels.bgra.size(); i += 4) {
        const unsigned alpha = pixels.bgra[i + 3];
        for (size_t c = 0; c < 3; ++c)
            target[i + c] = static_cast<BYTE>(alpha ? std::min(255u, (pixels.bgra[i + c] * 255 + alpha / 2) / alpha) : 0);
        target[i + 3] = static_cast<BYTE>(alpha);
    }
    GlobalUnlock(data);
    return putClipboard(owner, CF_DIBV5, data);
}

bool copyText(HWND owner, std::wstring_view text) {
    const auto data = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, (text.size() + 1) * sizeof(wchar_t));
    if (!data) return false;
    auto* target = static_cast<wchar_t*>(GlobalLock(data));
    if (!target) { GlobalFree(data); return false; }
    std::copy(text.begin(), text.end(), target);
    GlobalUnlock(data);
    return putClipboard(owner, CF_UNICODETEXT, data);
}

ClipboardPicture readClipboardPicture(HWND owner) {
    const Clipboard clipboard(owner);
    if (!clipboard) return {};
    ClipboardPicture result;
    if (const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP))) {
        const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
            const UINT length = DragQueryFileW(drop, i, nullptr, 0);
            std::wstring name(length + 1, L'\0');
            if (DragQueryFileW(drop, i, name.data(), length + 1)) {
                name.resize(length);
                result.paths.emplace_back(std::move(name));
            }
        }
        if (!result.paths.empty()) return result;
    }
    const auto factory = wicFactory();
    if (!factory) return result;
    if (const UINT png = RegisterClipboardFormatW(L"PNG")) {
        if (const auto data = GetClipboardData(png); data && GlobalSize(data) <= 64ull * 1024 * 1024) {
            if (const auto* bytes = static_cast<const BYTE*>(GlobalLock(data))) {
                ComPtr<IStream> stream;
                stream.Attach(SHCreateMemStream(bytes, static_cast<UINT>(GlobalSize(data))));
                GlobalUnlock(data);
                ComPtr<IWICBitmapDecoder> decoder;
                ComPtr<IWICBitmapFrameDecode> frame;
                if (stream && SUCCEEDED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
                    SUCCEEDED(decoder->GetFrame(0, &frame))) result.pixels = readBitmap(factory.Get(), frame.Get());
            }
        }
    }
    if (!result.pixels.bgra.empty()) return result;
    // Preserve alpha for the top-down BGRA DIB that IppView and other editors place on the clipboard.
    if (const auto data = GetClipboardData(CF_DIBV5); data && GlobalSize(data) >= sizeof(BITMAPV5HEADER)) {
        if (const auto* header = static_cast<const BITMAPV5HEADER*>(GlobalLock(data))) {
            const auto pixels = static_cast<std::uint64_t>(std::max(0L, header->bV5Width)) *
                static_cast<std::uint64_t>(-static_cast<std::int64_t>(std::min(0L, header->bV5Height)));
            // Packed 32-bit DIBs may still carry an optional RGBQUAD color table.
            const size_t offset = sizeof(*header) + static_cast<size_t>(header->bV5ClrUsed) * sizeof(RGBQUAD);
            const size_t available = GlobalSize(data);
            if (header->bV5Size == sizeof(*header) && header->bV5Planes == 1 && header->bV5BitCount == 32 &&
                header->bV5Compression == BI_BITFIELDS && header->bV5RedMask == 0x00ff0000 &&
                header->bV5GreenMask == 0x0000ff00 && header->bV5BlueMask == 0x000000ff &&
                header->bV5AlphaMask == 0xff000000 && header->bV5ProfileSize == 0 && pixels &&
                pixels <= (64ull * 1024 * 1024) / 4 && offset <= available && pixels <= (available - offset) / 4) {
                const auto* source = reinterpret_cast<const BYTE*>(header) + offset;
                result.pixels = {static_cast<unsigned>(header->bV5Width), static_cast<unsigned>(-header->bV5Height),
                    std::vector<BYTE>(source, source + static_cast<size_t>(pixels * 4))};
                for (size_t i = 0; i < result.pixels.bgra.size(); i += 4)
                    for (size_t c = 0; c < 3; ++c)
                        result.pixels.bgra[i + c] = static_cast<BYTE>((result.pixels.bgra[i + c] *
                            result.pixels.bgra[i + 3] + 127) / 255);
            }
            GlobalUnlock(data);
        }
    }
    if (!result.pixels.bgra.empty()) return result;
    if (const auto handle = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP))) {
        ComPtr<IWICBitmap> bitmap;
        if (SUCCEEDED(factory->CreateBitmapFromHBITMAP(handle, nullptr, WICBitmapIgnoreAlpha, &bitmap)))
            result.pixels = readBitmap(factory.Get(), bitmap.Get());
    }
    return result;
}

std::optional<PictureRevision> pictureRevision(const fs::path& path) {
    std::error_code error;
    const auto bytes = fs::file_size(path, error);
    if (error) return {};
    const auto modified = fs::last_write_time(path, error);
    if (error) return {};
    return PictureRevision{bytes, modified};
}

namespace {
// Trial encodes need the final length, including header rewrites, but none of the bytes.
class JpegSizeStream final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IStream> {
public:
    explicit JpegSizeStream(std::uint64_t limit) : limit_(limit) {}
    std::uint64_t bytes() const { return static_cast<std::uint64_t>(size_); }

    STDMETHODIMP Write(const void*, ULONG count, ULONG* written) override {
        if (written) *written = 0;
        if (count > std::numeric_limits<LONGLONG>::max() - cursor_) return STG_E_MEDIUMFULL;
        cursor_ += count;
        size_ = std::max(size_, cursor_);
        if (bytes() > limit_) return STG_E_MEDIUMFULL;
        if (written) *written = count;
        return S_OK;
    }
    STDMETHODIMP Seek(LARGE_INTEGER offset, DWORD origin, ULARGE_INTEGER* position) override {
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        const auto base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? cursor_ : size_;
        if (offset.QuadPart < -base || offset.QuadPart > std::numeric_limits<LONGLONG>::max() - base)
            return STG_E_INVALIDFUNCTION;
        cursor_ = base + offset.QuadPart;
        if (position) position->QuadPart = cursor_;
        return S_OK;
    }
    STDMETHODIMP SetSize(ULARGE_INTEGER size) override {
        if (size.QuadPart > static_cast<ULONGLONG>(std::numeric_limits<LONGLONG>::max())) return STG_E_MEDIUMFULL;
        size_ = static_cast<LONGLONG>(size.QuadPart);
        return S_OK;
    }
    STDMETHODIMP Stat(STATSTG* stats, DWORD) override {
        if (!stats) return E_POINTER;
        *stats = {};
        stats->type = STGTY_STREAM;
        stats->grfMode = STGM_WRITE;
        stats->cbSize.QuadPart = bytes();
        return S_OK;
    }
    STDMETHODIMP Commit(DWORD) override { return S_OK; }
    STDMETHODIMP Read(void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP Revert() override { return STG_E_INVALIDFUNCTION; }
    STDMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    STDMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    STDMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    STDMETHODIMP Clone(IStream**) override { return E_NOTIMPL; }
private:
    const std::uint64_t limit_;
    LONGLONG cursor_{}, size_{};
};

bool resizeForJpeg(const PixelBuffer& source, unsigned side, PixelBuffer& scaled,
                   const std::function<bool()>& canContinue) {
    const auto originalSide = std::max(source.width, source.height);
    const auto dimension = [&](unsigned length) {
        return std::max(1u, static_cast<unsigned>((std::uint64_t{length} * side + originalSide / 2) / originalSide));
    };
    const auto width = dimension(source.width), height = dimension(source.height);
    scaled.width = width;
    scaled.height = height;
    scaled.bgra.resize(static_cast<size_t>(width) * height * 4);

    // Integrate the original white-composited samples over each output pixel. Integer
    // overlap weights sum to the source area, including at non-integral scale ratios.
    const auto area = std::uint64_t{source.width} * source.height;
    auto* out = scaled.bgra.data();
    size_t work = 0;
    for (unsigned y = 0; y < height; ++y) {
        const auto top = std::uint64_t{y} * source.height, bottom = top + source.height;
        for (unsigned x = 0; x < width; ++x, out += 4) {
            const auto left = std::uint64_t{x} * source.width, right = left + source.width;
            std::uint64_t sum[3]{};
            for (auto sy = top / height; sy * height < bottom; ++sy) {
                const auto dy = std::min(bottom, (sy + 1) * height) - std::max(top, sy * height);
                const auto* row = source.bgra.data() + sy * source.width * 4;
                for (auto sx = left / width; sx * width < right; ++sx) {
                    if (++work == 1024 * 1024) {
                        work = 0;
                        if (canContinue && !canContinue()) return false;
                    }
                    const auto dx = std::min(right, (sx + 1) * width) - std::max(left, sx * width);
                    BYTE bgr[3];
                    jpegBgr(row + sx * 4, source.alpha, bgr);
                    for (unsigned c = 0; c < 3; ++c) sum[c] += bgr[c] * dx * dy;
                }
            }
            for (unsigned c = 0; c < 3; ++c) out[c] = static_cast<BYTE>((sum[c] + area / 2) / area);
            out[3] = 255;
        }
    }
    return true;
}

// A quality of zero requests a smaller image. Only the floor trial needs the
// full oversize length to estimate the next dimensions.
std::optional<unsigned> jpegQualityForLimit(IWICImagingFactory* factory, const PixelBuffer& pixels,
                                           std::uint64_t maxBytes, const std::function<bool()>& canContinue,
                                           std::uint64_t& floorBytes) {
    const auto trial = [&](unsigned quality, std::uint64_t limit) -> std::optional<std::uint64_t> {
        auto stream = Microsoft::WRL::Make<JpegSizeStream>(limit);
        if (!stream) return {};
        const bool encoded = encodePicture(factory, stream.Get(), pixels, PictureFormat::Jpeg,
                                           quality / 100.0f, canContinue);
        if ((!encoded && stream->bytes() <= limit) || !stream->bytes()) return {};
        return stream->bytes();
    };
    unsigned high = 95;
    const auto best = trial(high, maxBytes);
    if (!best) return {};
    if (*best <= maxBytes) return high;

    unsigned low = 60;
    const auto smallest = trial(low, std::numeric_limits<std::uint64_t>::max());
    if (!smallest) return {};
    floorBytes = *smallest;
    if (floorBytes > maxBytes) return 0;
    while (high > low + 1) {
        const unsigned mid = (low + high) / 2;
        const auto bytes = trial(mid, maxBytes);
        if (!bytes) return {};
        if (*bytes <= maxBytes) low = mid;
        else high = mid;
    }
    return low;
}

bool publishPicture(const fs::path& destination, bool replaceExisting, const auto& writeAndCheck) {
    // Use a uniquely created file in the destination directory so publishing is atomic on that drive.
    constexpr unsigned attempts = 10;
    for (unsigned i = 0; i < attempts; ++i) {
        GUID guid{};
        if (FAILED(CoCreateGuid(&guid))) return false;
        wchar_t name[40]{};
        StringFromGUID2(guid, name, static_cast<int>(std::size(name)));
        const auto temp = destination.parent_path() / (std::wstring(L".ippview-") + name + L".tmp");
        const auto tempPath = win32Path(temp);
        const auto destinationPath = win32Path(destination);
        const HANDLE file = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_EXISTS) continue;
            return false;
        }
        CloseHandle(file);
        bool saved = false;
        try {
            const DWORD flags = MOVEFILE_WRITE_THROUGH | (replaceExisting ? MOVEFILE_REPLACE_EXISTING : 0);
            saved = writeAndCheck(temp) && MoveFileExW(tempPath.c_str(), destinationPath.c_str(), flags);
        } catch (...) {
            DeleteFileW(tempPath.c_str());
            throw;
        }
        if (!saved) DeleteFileW(tempPath.c_str());
        return saved;
    }
    return false;
}
} // namespace

#ifdef IPPVIEW_JXL
bool savePngBands(const fs::path& destination, unsigned width, unsigned height,
                  const PngBands& read, bool replaceExisting, const std::function<bool()>& canPublish) try {
    if (!read || !canPublish()) return false;
    struct Source { const PngBands& read; unsigned width; PixelBuffer band; } source{read, width};
    const auto next = [](void* context, unsigned top, unsigned count) noexcept -> const unsigned char* {
        auto& s = *static_cast<Source*>(context);
        try {
            s.band = s.read(top, count);
            if (s.band.width == s.width && s.band.height == count && s.band.alpha == PixelAlpha::Straight &&
                s.band.bgra.size() == size_t{count} * s.width * 4) return s.band.bgra.data();
        } catch (...) {}
        return nullptr;
    };
    return publishPicture(destination, replaceExisting, [&](const fs::path& temp) {
        FILE* file{};
        if (_wfopen_s(&file, temp.c_str(), L"wb")) return false;
        const bool ok = ippview_write_png(file, width, height, next, &source) != 0;
        return fclose(file) == 0 && ok && canPublish();
    });
} catch (...) {
    return false;
}
#endif

bool copyOriginalPicture(const fs::path& source, const fs::path& target) {
    if (source.empty() || target.empty()) return false;
    std::error_code error;
    const bool same = _wcsicmp(source.lexically_normal().c_str(), target.lexically_normal().c_str()) == 0 ||
                      fs::equivalent(source, target, error);
    const auto input = takeHandle(CreateFileW(win32Path(source).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!input) return false;
    if (same) return true;
    return publishPicture(target, true, [&](const fs::path& temp) {
        const auto output = takeHandle(CreateFileW(win32Path(temp).c_str(), GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!output) return false;
        std::vector<BYTE> buffer(64 * 1024);
        for (;;) {
            DWORD read{};
            if (!ReadFile(input.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
                return false;
            if (!read) return FlushFileBuffers(output.get()) != FALSE;
            DWORD offset{};
            while (offset < read) {
                DWORD written{};
                if (!WriteFile(output.get(), buffer.data() + offset, read - offset, &written, nullptr) || !written)
                    return false;
                offset += written;
            }
        }
    });
}

bool savePicture(const fs::path& destination, const PixelBuffer& pixels, PictureFormat format,
                 std::optional<PictureRevision> expected, bool replaceExisting, unsigned jpegQuality,
                 const std::function<bool()>& canPublish) {
    if (!pixels.width || !pixels.height || pixels.bgra.size() > std::numeric_limits<UINT>::max() ||
        std::uint64_t{pixels.width} * pixels.height != pixels.bgra.size() / 4) return false;
    return publishPicture(destination, replaceExisting, [&](const fs::path& temp) {
        return encodePicture(wicFactory().Get(), temp, pixels, format, jpegQuality) &&
            (!expected || pictureRevision(destination) == expected) && (!canPublish || canPublish());
    });
}

CompressionResult saveCompressedPicture(const fs::path& destination, const PixelBuffer& pixels,
                                        std::uint64_t maxBytes, const std::function<bool()>& canPublish) try {
    if (!pixels.width || !pixels.height || pixels.bgra.size() > fullPictureByteLimit ||
        std::uint64_t{pixels.width} * pixels.height != pixels.bgra.size() / 4 || pixels.bgra.size() % 4 ||
        destination.empty() || (canPublish && !canPublish()) ||
        GetFileAttributesW(destination.c_str()) != INVALID_FILE_ATTRIBUTES) return CompressionResult::Failed;
    if (!maxBytes) return CompressionResult::TooSmall;
    const auto factory = wicFactory();
    if (!factory) return CompressionResult::Failed;

    const auto originalSide = std::max(pixels.width, pixels.height);
    // Preserve at least a 256-pixel long edge. Small originals stay at native size.
    const unsigned minimumSide = std::min(originalSide, 256u);
    unsigned side = std::min(originalSide, 65535u);
    PixelBuffer scaled;
    for (;;) {
        if (side < originalSide && !resizeForJpeg(pixels, side, scaled, canPublish)) return CompressionResult::Failed;
        const auto& current = side == originalSide ? pixels : scaled;
        std::uint64_t floorBytes{};
        const auto quality = jpegQualityForLimit(factory.Get(), current, maxBytes, canPublish, floorBytes);
        if (!quality || (canPublish && !canPublish())) return CompressionResult::Failed;
        if (*quality) {
            const bool saved = publishPicture(destination, false, [&](const fs::path& temp) {
                if (!encodePicture(factory.Get(), temp, current, PictureFormat::Jpeg, *quality, canPublish)) return false;
                std::error_code error;
                const auto bytes = fs::file_size(temp, error);
                return !error && bytes && bytes <= maxBytes && (!canPublish || canPublish());
            });
            return saved ? CompressionResult::Saved : CompressionResult::Failed;
        }
        if (side == minimumSide) return CompressionResult::TooSmall;
        // Estimate payload size separately from the JPEG headers. Every candidate
        // is measured independently, so the estimate never decides acceptance.
        const double ratio = maxBytes > 600 ?
            static_cast<double>(maxBytes - 600) / static_cast<double>(floorBytes - 600) : 0.0;
        side = std::max(minimumSide, static_cast<unsigned>(side * 0.94 * std::sqrt(ratio)));
    }
} catch (...) {
    return CompressionResult::Failed;
}

PrintResult printPicture(HWND owner, PixelBuffer pixels, const wchar_t* name) {
    if (pixels.bgra.empty()) return PrintResult::Failed;
    PRINTDLGW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.Flags = PD_RETURNDC | PD_NOSELECTION | PD_NOPAGENUMS | PD_USEDEVMODECOPIESANDCOLLATE;
    const bool selected = PrintDlgW(&dialog) != FALSE;
    const DWORD error = selected ? 0 : CommDlgExtendedError();
    if (dialog.hDevMode) GlobalFree(dialog.hDevMode);
    if (dialog.hDevNames) GlobalFree(dialog.hDevNames);
    const HDC dc = dialog.hDC;
    if (!dc) return error || selected ? PrintResult::Failed : PrintResult::Cancelled;
    const int paperWidth = GetDeviceCaps(dc, HORZRES), paperHeight = GetDeviceCaps(dc, VERTRES);
    const int dpiX = GetDeviceCaps(dc, LOGPIXELSX), dpiY = GetDeviceCaps(dc, LOGPIXELSY);
    if (paperWidth <= 0 || paperHeight <= 0 || dpiX <= 0 || dpiY <= 0) {
        DeleteDC(dc);
        return PrintResult::Failed;
    }
    const double ratio = static_cast<double>(pixels.width) * dpiX / (static_cast<double>(pixels.height) * dpiY);
    const int width = std::clamp(static_cast<int>(std::lround(std::min(static_cast<double>(paperWidth), paperHeight * ratio))), 1, paperWidth);
    const int height = std::clamp(static_cast<int>(std::lround(std::min(static_cast<double>(paperHeight), paperWidth / ratio))), 1, paperHeight);
    for (size_t i = 0; i < pixels.bgra.size(); i += 4) {
        const int white = 255 - pixels.bgra[i + 3];
        for (size_t c = 0; c < 3; ++c) pixels.bgra[i + c] = static_cast<BYTE>(std::min(255, pixels.bgra[i + c] + white));
    }
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = static_cast<LONG>(pixels.width);
    bitmap.bmiHeader.biHeight = -static_cast<LONG>(pixels.height);
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    DOCINFOW doc{sizeof(DOCINFOW), name};
    bool printed = false;
    if (StartDocW(dc, &doc) > 0) {
        if (StartPage(dc) > 0) {
            SetStretchBltMode(dc, HALFTONE);
            SetBrushOrgEx(dc, 0, 0, nullptr);
            const int lines = StretchDIBits(dc, (paperWidth - width) / 2, (paperHeight - height) / 2, width, height,
                0, 0, pixels.width, pixels.height, pixels.bgra.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
            printed = lines > 0 && EndPage(dc) > 0 && EndDoc(dc) > 0;
        }
        if (!printed) AbortDoc(dc);
    }
    DeleteDC(dc);
    return printed ? PrintResult::Printed : PrintResult::Failed;
}

bool setDesktopPicture(const fs::path& path, bool fit) {
    ComPtr<IDesktopWallpaper> wallpaper;
    if (FAILED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&wallpaper)))) return false;
    return SUCCEEDED(wallpaper->SetWallpaper(nullptr, path.c_str())) &&
           SUCCEEDED(wallpaper->SetPosition(fit ? DWPOS_FIT : DWPOS_FILL));
}

std::optional<std::wstring> askImageName(HWND owner, const fs::path& path, bool dark, bool highContrast) {
    RenameDialog result{path, dark, highContrast};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(uiLanguage() == Language::English ? 301 : 201),
                        owner, renameDialog,
                        reinterpret_cast<LPARAM>(&result)) != IDOK) return std::nullopt;
    return result.path.native();
}

std::optional<fs::path> askSavePath(OPENFILENAMEW& dialog, const fs::path& proposed, bool dark, bool highContrast) {
    // The shell file picker can reject accessible long UNC paths.
    if (proposed.native().size() < MAX_PATH || !proposed.native().starts_with(L"\\\\")) {
        if (GetSaveFileNameW(&dialog)) return fs::path(dialog.lpstrFile);
        return {};
    }
    SavePathDialog state{dialog.lpstrTitle, proposed, dark, highContrast};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(308), dialog.hwndOwner, savePathDialog,
                        reinterpret_cast<LPARAM>(&state)) != IDOK) return {};
    if (dialog.lpstrDefExt && state.path.extension().empty()) state.path.replace_extension(dialog.lpstrDefExt);
    if ((dialog.Flags & OFN_OVERWRITEPROMPT) && GetFileAttributesW(state.path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        const auto warning = std::wstring(tr(L"目标文件已存在。替换它？")) + L"\n\n" + state.path.filename().native();
        if (MessageBoxW(dialog.hwndOwner, warning.c_str(), dialog.lpstrTitle,
                        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return {};
    }
    return std::move(state.path);
}

std::optional<fs::path> askProtectedSavePath(OPENFILENAMEW& dialog, const fs::path& proposed,
                                           bool dark, bool highContrast, std::optional<FileRevision>& revision) {
    dialog.Flags &= ~OFN_OVERWRITEPROMPT;
    auto path = askSavePath(dialog, proposed, dark, highContrast);
    if (!path) return {};
    revision = fileRevision(*path);
    if (revision) {
        const auto warning = std::wstring(tr(L"目标文件已存在。替换它？")) + L"\n\n" + path->filename().native();
        if (MessageBoxW(dialog.hwndOwner, warning.c_str(), dialog.lpstrTitle,
                        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return {};
    }
    return path;
}

HRESULT deletePicture(HWND owner, const fs::path& path, bool permanent) {
    ComPtr<IFileOperation> operation;
    ComPtr<IShellItem> item;
    HRESULT result = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation));
    if (SUCCEEDED(result)) result = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    if (SUCCEEDED(result)) result = operation->SetOwnerWindow(owner);
    // Shell must warn if the volume cannot recycle a file.
    constexpr DWORD skipDuplicatePrompt = FOF_NOCONFIRMATION | FOF_NO_CONNECTED_ELEMENTS;
    const DWORD flags = permanent ? skipDuplicatePrompt :
        skipDuplicatePrompt | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD | FOF_WANTNUKEWARNING;
    if (SUCCEEDED(result)) result = operation->SetOperationFlags(flags);
    if (SUCCEEDED(result)) result = operation->DeleteItem(item.Get(), nullptr);
    if (SUCCEEDED(result)) result = operation->PerformOperations();
    BOOL aborted{};
    if (SUCCEEDED(result)) result = operation->GetAnyOperationsAborted(&aborted);
    return SUCCEEDED(result) && aborted ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : result;
}

} // namespace ippview
