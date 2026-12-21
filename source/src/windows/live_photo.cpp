#include "live_photo.h"
#include "animation.h"
#include "motion_jpeg.h"
#include "file_interaction.h"
#include "worker.h"

#include <mfplay.h>
#include <wrl.h>
#include <algorithm>
#include <array>
#include <fstream>
#include <string_view>

namespace ippview {
namespace fs = std::filesystem;
namespace {
constexpr auto maxVideoBytes = motion::limit;
constexpr wchar_t playerClass[] = L"IppView.LivePhoto";
constexpr UINT liveEnded = WM_APP + 1;
constexpr UINT frameReady = WM_APP + 2;
constexpr UINT mediaReady = WM_APP + 3;
constexpr UINT_PTR startupTimer = 1;
constexpr UINT_PTR frameTimer = 2;

bool videoHeader(std::istream& file, std::uint64_t offset, std::uint64_t bytes) {
    if (bytes < 16 || bytes > maxVideoBytes) return false;
    std::array<unsigned char, 16> header{};
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset));
    if (!file.read(reinterpret_cast<char*>(header.data()), header.size())) return false;
    const std::uint32_t length = (std::uint32_t(header[0]) << 24) | (std::uint32_t(header[1]) << 16) |
                                 (std::uint32_t(header[2]) << 8) | header[3];
    return length >= 16 && length <= bytes &&
           std::string_view(reinterpret_cast<const char*>(header.data() + 4), 4) == "ftyp";
}

// HEIF/AVIF use a top-level mpvd, older phones use SEF or a LIVE_ footer.
// Skip the image payload and never search compressed pixels for MP4 signatures.
motion::Range boxedMotion(const motion::Source& read) {
    using bmff::type;
    auto box = bmff::nextBox(read, 0, read.size);
    if (box.type != type("ftyp") || box.end - box.payload < 8) return {};
    for (unsigned i = 0; i < 4096 && box.end < read.size; ++i) {
        const auto start = box.end;
        box = bmff::nextBox(read, start, read.size);
        if (!box.end) return {};
        if (box.type == type("mpvd")) return read.clip(box.payload, box.end - box.payload);
        if (box.type == type("sefd") || box.type == type("ftyp")) return motion::tail(read, start);
    }
    return {};
}

// Some vivo/iQOO cameras store the pairing key in a small JSON footer on
// both files. A matching basename alone would also select unrelated movies.
struct PairKey {
    std::string id;
    std::uint64_t footer{};
};

PairKey pairKey(const motion::Source& read) {
    std::array<std::uint8_t, 4096> tail;
    const auto size = std::min<std::uint64_t>(read.size, tail.size());
    const auto data = std::span(tail).first(size);
    if (!read(read.size - size, data)) return {};
    constexpr std::string_view key = R"("com.android.camera.livephoto")";
    auto json = motion::text(data);
    const auto marker = json.rfind("vivo{");
    if (marker == json.npos) return {};
    json.remove_prefix(marker + 4);
    const auto pos = json.rfind(key);
    if (pos == json.npos) return {};
    json.remove_prefix(pos + key.size());
    const auto quote = json.find_first_not_of(" \t\r\n:");
    if (quote == json.npos || json[quote] != '"') return {};
    json.remove_prefix(quote + 1);
    const auto length = json.find('"');
    if (length < 8 || length > 128) return {};
    return {std::string(json.substr(0, length)), read.size - size + marker};
}

std::optional<LivePhoto> pairedClip(const fs::path& path, const std::atomic<std::uint64_t>& latest,
                                    std::uint64_t generation, std::string_view id = {}) {
    if (latest.load(std::memory_order_relaxed) != generation || !allowBackgroundRead(path)) return {};
    std::error_code error;
    const auto size = fs::file_size(path, error);
    if (error || size < 16 || size > maxVideoBytes) return {};
    const auto modified = fs::last_write_time(path, error);
    if (error) return {};
    std::ifstream file(path, std::ios::binary);
    if (!file || !videoHeader(file, 0, size)) return {};
    if (!id.empty()) {
        const motion::Source read{file, size, latest, generation};
        const auto pair = pairKey(read);
        if (pair.id != id || !read.clip(0, pair.footer)) return {};
        return LivePhoto{path, 0, pair.footer, modified, size};
    }
    return LivePhoto{path, 0, size, modified, size};
}

std::optional<LivePhoto> pairedMp4(const fs::path& photo, const motion::Source& read) {
    const auto id = pairKey(read).id;
    if (id.empty()) return {};
    auto sibling = photo;
    sibling.replace_extension(L".mp4");
    if (auto paired = pairedClip(sibling, read.latest, read.generation, id)) return paired;
    // Only a photo with a pairing ID and a missing companion warrants a bounded
    // nearby lookup, for example after an editor renamed the still.
    std::error_code error;
    fs::directory_iterator it(photo.parent_path(), error);
    unsigned inspected = 0, videos = 0;
    for (; !error && it != fs::directory_iterator{} && inspected++ < 256; it.increment(error)) {
        if (read.latest.load(std::memory_order_relaxed) != read.generation) break;
        const auto& path = it->path();
        if (_wcsicmp(path.extension().c_str(), L".mp4")) continue;
        if (++videos > 16) break;
        if (auto paired = pairedClip(path, read.latest, read.generation, id)) return paired;
    }
    return {};
}

class PlayerEvents final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IMFPMediaPlayerCallback> {
public:
    explicit PlayerEvents(HWND window) : window_(window) {}
    void STDMETHODCALLTYPE OnMediaPlayerEvent(MFP_EVENT_HEADER* event) override {
        if (event->eEventType == MFP_EVENT_TYPE_MEDIAITEM_SET && SUCCEEDED(event->hrEvent))
            PostMessageW(window_, mediaReady, 0, 0);
        if (event->eEventType == MFP_EVENT_TYPE_PLAY && SUCCEEDED(event->hrEvent))
            KillTimer(window_, startupTimer);
        if (FAILED(event->hrEvent) || event->eEventType == MFP_EVENT_TYPE_ERROR ||
            event->eEventType == MFP_EVENT_TYPE_PLAYBACK_ENDED)
            PostMessageW(window_, liveEnded, FAILED(event->hrEvent) || event->eEventType == MFP_EVENT_TYPE_ERROR, 0);
    }
private:
    HWND window_;
};

struct FrameRequest {
    unsigned index{};
    unsigned width{}, height{};
    std::uint64_t generation{};
};

// Decode one frame ahead. The still image and its full-resolution detail
// cache remain untouched behind the player window.
struct MotionPlayback {
    PixelBuffer current;
    using Clock = std::chrono::steady_clock;
    Clock::time_point due{};
    unsigned index{};
    LatestWorker<FrameRequest, AnimationFrame> frames;

    MotionPlayback(HWND window, AnimationDecoder& decoder)
        : frames(window, frameReady, [&decoder](const FrameRequest& request, const auto& latest) {
            const auto [w, h] = previewSize(decoder.width, decoder.height, request.width, request.height);
            if (!decoder.setOutputSize(w, h)) return AnimationFrame{};
            return decoder.decodeAt(request.index, true, [&] { return latest.load() != request.generation; });
        }) {
        requestFrame(window);
    }

    void requestFrame(HWND window) {
        RECT rect{};
        GetClientRect(window, &rect);
        frames.submit({index, static_cast<unsigned>(rect.right), static_cast<unsigned>(rect.bottom)});
    }

    bool waitUntilDue(HWND window) const {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(due - Clock::now()).count();
        return remaining > 0 && SetTimer(window, frameTimer, static_cast<UINT>(remaining), nullptr);
    }

    void advance(HWND window, unsigned count) {
        KillTimer(window, frameTimer);
        if (waitUntilDue(window)) return;
        if (index == count) {
            PostMessageW(window, liveEnded, FALSE, 0);
            return;
        }
        auto result = frames.take();
        if (!result || result->second.pixels.bgra.empty()) {
            PostMessageW(window, liveEnded, TRUE, 0);
            return;
        }
        KillTimer(window, startupTimer);
        current = std::move(result->second.pixels);
        if (!index) due = Clock::now();
        due += std::chrono::milliseconds(result->second.delayMs);
        index = result->second.index + 1;
        if (index < count) requestFrame(window);
        else if (!waitUntilDue(window) && !SetTimer(window, frameTimer, 1, nullptr))
            PostMessageW(window, liveEnded, FALSE, 0);
        InvalidateRect(window, nullptr, FALSE);
    }

    void paint(HWND window, HDC dc) const {
        if (current.bgra.empty()) return;
        RECT rect{};
        GetClientRect(window, &rect);
        if (!rect.right || !rect.bottom) return;
        const auto scale = std::min(double(rect.right) / current.width, double(rect.bottom) / current.height);
        const auto w = static_cast<int>(current.width * scale), h = static_cast<int>(current.height * scale);
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), static_cast<LONG>(current.width),
                          -static_cast<LONG>(current.height), 1, 32, BI_RGB};
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        const auto x = (rect.right - w) / 2, y = (rect.bottom - h) / 2;
        StretchDIBits(dc, x, y, w, h, 0, 0, current.width,
                      current.height, current.bgra.data(), &info, DIB_RGB_COLORS, SRCCOPY);
        ExcludeClipRect(dc, x, y, x + w, y + h);
    }
};

struct Playback {
    HWND owner;
    UINT message;
    COLORREF background;
    std::shared_ptr<LiveClip> clip;
    std::unique_ptr<MotionPlayback> motion;
    HMODULE library{};
    Microsoft::WRL::ComPtr<IMFPMediaPlayer> player;
    ~Playback() {
        if (player) player->Shutdown();
        player.Reset();
        if (library) FreeLibrary(library);
    }
};

LRESULT CALLBACK playerProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<Playback*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        if (const auto dc = BeginPaint(window, &paint); dc && state) {
            if (state->motion) state->motion->paint(window, dc);
            if (!state->player || FAILED(state->player->UpdateVideo())) {
                SetDCBrushColor(dc, state->background);
                FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_SIZE:
        if (state && state->motion) InvalidateRect(window, nullptr, FALSE);
        if (state && state->player) state->player->UpdateVideo();
        break;
    case mediaReady:
        if (state && state->player) {
            // MFPlay exposes its video renderer only after the item is set.
            state->player->SetBorderColor(state->background);
            if (FAILED(state->player->Play())) PostMessageW(window, liveEnded, TRUE, 0);
        }
        return 0;
    case frameReady:
    case WM_TIMER:
        if (message == WM_TIMER && wp == startupTimer) PostMessageW(window, liveEnded, TRUE, 0);
        else if (state && state->motion) state->motion->advance(window, state->clip->sequence->frameCount);
        return 0;
    case WM_KEYDOWN:
        if (wp != VK_ESCAPE) break;
        [[fallthrough]];
    case WM_LBUTTONUP:
        PostMessageW(window, liveEnded, FALSE, 0);
        return 0;
    case liveEnded:
        if (state) PostMessageW(state->owner, state->message, reinterpret_cast<WPARAM>(window), wp);
        DestroyWindow(window);
        return 0;
    case WM_NCDESTROY:
        KillTimer(window, startupTimer);
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        delete state;
        break;
    }
    return DefWindowProcW(window, message, wp, lp);
}
} // namespace

bool livePhotoExtension(std::wstring_view extension) {
    for (std::wstring_view name : {L".jpg", L".jpeg", L".heic", L".heif", L".hif", L".avif"})
        if (extension.size() == name.size() && !_wcsnicmp(extension.data(), name.data(), name.size())) return true;
    return false;
}

std::optional<LivePhoto> findLivePhoto(const LivePhotoProbe& request, const std::atomic<std::uint64_t>& latest) {
    const auto extension = request.path.extension();
    if (!livePhotoExtension(extension.native()) || latest.load(std::memory_order_relaxed) != request.generation ||
        !allowBackgroundRead(request.path)) return {};
    std::error_code error;
    const auto bytes = fs::file_size(request.path, error);
    if (error) return {};
    const auto modified = fs::last_write_time(request.path, error);
    if (error) return {};
    std::ifstream file(request.path, std::ios::binary);
    if (!file) return {};
    const motion::Source read{file, bytes, latest, request.generation};
    const bool jpeg = !_wcsicmp(extension.c_str(), L".jpg") || !_wcsicmp(extension.c_str(), L".jpeg");
    const auto movie = jpeg ? jpegMotion(read) : boxedMotion(read);
    if (movie) return LivePhoto{request.path, movie->offset, movie->bytes, modified, bytes};

    auto sidecar = request.path;
    sidecar.replace_extension(L".mov");
    if (auto paired = pairedClip(sidecar, latest, request.generation)) return paired;
    return jpeg ? pairedMp4(request.path, read) : std::nullopt;
}

LiveClip::~LiveClip() {
    if (temporary && !path.empty()) DeleteFileW(path.c_str());
}

std::shared_ptr<LiveClip> prepareLiveClip(const LiveClipRequest& request, const std::atomic<std::uint64_t>& latest) {
    const auto& source = request.photo;
    const auto sameFile = [&] {
        std::error_code error;
        const auto bytes = fs::file_size(source.path, error);
        if (error || source.offset > bytes || source.bytes > bytes - source.offset ||
            bytes != source.sourceBytes) return false;
        return fs::last_write_time(source.path, error) == source.modified && !error;
    };
    if (source.bytes > maxVideoBytes || !sameFile() || latest.load(std::memory_order_relaxed) != request.generation) return {};
    auto clip = std::make_shared<LiveClip>();
    std::ifstream in(source.path, std::ios::binary);
    if (!in || !videoHeader(in, source.offset, source.bytes)) return {};
#ifdef IPPVIEW_IPPSTILL_SEQUENCE
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    clip->sequence = openIppStillMotion(source.path, source.offset, source.bytes, cancelled);
    if (cancelled() || !sameFile()) return {};
    if (clip->sequence) return clip;
#endif
    // Keep the existing media player for AVC and other video codecs.
    if (!source.offset) {
        clip->path = source.path;
        return clip;
    }
    wchar_t base[MAX_PATH + 1]{};
    const auto count = GetTempPathW(static_cast<DWORD>(std::size(base)), base);
    if (!count || count >= std::size(base)) return {};
    const auto directory = fs::path(base) / L"IppView";
    std::error_code error;
    fs::create_directories(directory, error);
    if (error) return {};
    static std::atomic_uint serial{};
    auto path = directory / (L"live-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(serial++) + L".mp4");
    const HANDLE out = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (out == INVALID_HANDLE_VALUE) return {};
    clip->path = std::move(path);
    clip->temporary = true;
    struct CloseFile { HANDLE handle; ~CloseFile() { CloseHandle(handle); } } output{out};
    in.seekg(static_cast<std::streamoff>(source.offset));
    std::array<char, 64 * 1024> buffer{};
    for (auto remaining = source.bytes; remaining;) {
        if (latest.load(std::memory_order_relaxed) != request.generation) return {};
        const auto chunk = static_cast<DWORD>(std::min<std::uint64_t>(remaining, buffer.size()));
        DWORD written{};
        if (!in.read(buffer.data(), chunk) || !WriteFile(out, buffer.data(), chunk, &written, nullptr) || written != chunk)
            return {};
        remaining -= chunk;
    }
    return sameFile() ? clip : nullptr;
}

static bool startPlayer(HWND window, Playback& state) {
    if (auto& decoder = state.clip->sequence) {
        state.motion = std::make_unique<MotionPlayback>(window, *decoder);
        return true;
    }
    state.library = LoadLibraryExW(L"mfplay.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!state.library) return false;
    using CreatePlayer = decltype(&MFPCreateMediaPlayer);
    const auto create = reinterpret_cast<CreatePlayer>(GetProcAddress(state.library, "MFPCreateMediaPlayer"));
    const auto events = Microsoft::WRL::Make<PlayerEvents>(window);
    return create && events && SUCCEEDED(create(state.clip->path.c_str(), FALSE, 0, events.Get(), window,
                                                 state.player.GetAddressOf()));
}

void setLiveClipBackground(HWND window, COLORREF background) {
    auto* state = reinterpret_cast<Playback*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state || state->background == background) return;
    state->background = background;
    if (state->player) state->player->SetBorderColor(background);
    InvalidateRect(window, nullptr, FALSE);
}

HWND showLiveClip(HWND canvas, HWND owner, UINT closedMessage, std::shared_ptr<LiveClip> clip, COLORREF background) {
    auto state = std::make_unique<Playback>();
    state->owner = owner;
    state->message = closedMessage;
    state->background = background;
    state->clip = std::move(clip);
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = playerProc;
    wc.hInstance = instance;
    wc.lpszClassName = playerClass;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    RECT rect{};
    GetClientRect(canvas, &rect);
    const auto window = CreateWindowExW(0, playerClass, L"", WS_CHILD | WS_CLIPSIBLINGS,
                                       0, 0, rect.right, rect.bottom, canvas, nullptr, instance, nullptr);
    if (!window) return nullptr;
    try {
        if (!startPlayer(window, *state)) {
            DestroyWindow(window);
            return nullptr;
        }
    } catch (const std::exception&) {
        DestroyWindow(window);
        return nullptr;
    }
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state.release()));
    SetTimer(window, startupTimer, 10000, nullptr);
    ShowWindow(window, SW_SHOW);
    SetFocus(window);
    return window;
}
} // namespace ippview
