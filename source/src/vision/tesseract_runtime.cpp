#include "tesseract_runtime.h"

#include <bit>
#include <memory>
#include <string>
#include <string_view>

namespace ippview {
namespace {

// Opaque handles and enum values from Tesseract's C API (capi.h).
struct Base;
struct Monitor;
struct Result;
struct Page;
constexpr int lstmOnly = 1, autoPage = 3, textLine = 2, wordLevel = 3;

template<class Signature>
Signature* symbol(HMODULE module, const char* name) {
    return std::bit_cast<Signature*>(GetProcAddress(module, name));
}

// Some Windows builds open traineddata with narrow fopen. Reject lossy paths.
std::string modelPath(const std::wstring& path, UINT codePage) {
    if (path.empty() || path.size() > 32767) return {};
    BOOL substituted{};
    const DWORD flags = codePage == CP_UTF8 ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS;
    auto* fallback = codePage == CP_UTF8 ? nullptr : &substituted;
    const int size = static_cast<int>(path.size());
    const int count = WideCharToMultiByte(codePage, flags, path.data(), size, nullptr, 0, nullptr, fallback);
    if (count <= 0 || substituted) return {};
    std::string bytes(count, '\0');
    if (WideCharToMultiByte(codePage, flags, path.data(), size, bytes.data(), count, nullptr, fallback) != count ||
        substituted) return {};
    return bytes;
}

bool initialize(HMODULE module, Base* api, const std::filesystem::path& directory, bool chinese) {
    const auto init = symbol<int(Base*, const char*, const char*, int)>(module, "TessBaseAPIInit2");
    const auto languages = symbol<char**(const Base*)>(module, "TessBaseAPIGetLoadedLanguagesAsVector");
    const auto release = symbol<void(char**)>(module, "TessDeleteTextArray");
    if (!init || !languages || !release) return false;
    const auto load = [&](const std::string& path) {
        return !path.empty() && init(api, path.c_str(), chinese ? "chi_sim+eng" : "eng", lstmOnly) == 0;
    };
    const auto native = modelPath(directory.native(), GetACP());
    if (!load(native)) {
        const auto utf8 = modelPath(directory.native(), CP_UTF8);
        if (utf8 == native || !load(utf8)) {
            const DWORD count = GetShortPathNameW(directory.c_str(), nullptr, 0);
            if (!count || count > 32768) return false;
            std::wstring shortPath(count, L'\0');
            const DWORD size = GetShortPathNameW(directory.c_str(), shortPath.data(), count);
            if (!size || size >= count) return false;
            shortPath.resize(size);
            const auto alternative = modelPath(shortPath, GetACP());
            if (alternative == native || !load(alternative)) return false;
        }
    }
    // Init also returns success when only one of two requested languages loaded.
    const std::unique_ptr<char*, decltype(release)> loaded(languages(api), release);
    if (!loaded) return false;
    bool hasEnglish = false, hasChinese = false;
    for (auto it = loaded.get(); *it; ++it) {
        const std::string_view language(*it);
        if (language == "eng") hasEnglish = true;
        if (language == "chi_sim") hasChinese = true;
    }
    return hasEnglish && (!chinese || hasChinese);
}

int emitWords(HMODULE module, Base* api, void* context, OcrEmit emit, OcrCancel cancel) {
    const auto iterator = symbol<Result*(Base*)>(module, "TessBaseAPIGetIterator");
    const auto destroy = symbol<void(Result*)>(module, "TessResultIteratorDelete");
    const auto getPage = symbol<Page*(Result*)>(module, "TessResultIteratorGetPageIterator");
    const auto next = symbol<BOOL(Result*, int)>(module, "TessResultIteratorNext");
    const auto getText = symbol<char*(const Result*, int)>(module, "TessResultIteratorGetUTF8Text");
    const auto release = symbol<void(const char*)>(module, "TessDeleteText");
    const auto begins = symbol<BOOL(const Page*, int)>(module, "TessPageIteratorIsAtBeginningOf");
    const auto bounds = symbol<BOOL(const Page*, int, int*, int*, int*, int*)>(module, "TessPageIteratorBoundingBox");
    if (!iterator || !destroy || !getPage || !next || !getText || !release || !begins || !bounds) return 1;
    const std::unique_ptr<Result, decltype(destroy)> words(iterator(api), destroy);
    if (!words) return 0;
    const auto* page = getPage(words.get());
    if (!page) return 1;
    do {
        if (cancel(context)) return 2;
        const std::unique_ptr<const char, decltype(release)> text(getText(words.get(), wordLevel), release);
        if (!text || !*text) continue;
        OcrWordView word{text.get(), 0, 0, 0, 0, begins(page, textLine) != FALSE};
        if (bounds(page, wordLevel, &word.left, &word.top, &word.right, &word.bottom) && !emit(context, word))
            return 2;
    } while (next(words.get(), wordLevel));
    return cancel(context) ? 2 : 0;
}

} // namespace

int runTesseract(HMODULE module, const std::filesystem::path& directory, const std::uint8_t* pixels,
                 int width, int height, bool chinese, void* context, OcrEmit emit, OcrCancel cancel) {
    if (!module || directory.empty() || !pixels || !emit || !cancel || width < 1 || height < 1 ||
        width > 2600 || height > 2600 || width * height > 4'000'000) return 1;
    try {
        if (cancel(context)) return 2;
        const auto create = symbol<Base*()>(module, "TessBaseAPICreate");
        const auto destroy = symbol<void(Base*)>(module, "TessBaseAPIDelete");
        const auto segment = symbol<void(Base*, int)>(module, "TessBaseAPISetPageSegMode");
        const auto image = symbol<void(Base*, const std::uint8_t*, int, int, int, int)>(module, "TessBaseAPISetImage");
        const auto resolution = symbol<void(Base*, int)>(module, "TessBaseAPISetSourceResolution");
        const auto recognize = symbol<int(Base*, Monitor*)>(module, "TessBaseAPIRecognize");
        const auto newMonitor = symbol<Monitor*()>(module, "TessMonitorCreate");
        const auto freeMonitor = symbol<void(Monitor*)>(module, "TessMonitorDelete");
        const auto setContext = symbol<void(Monitor*, void*)>(module, "TessMonitorSetCancelThis");
        const auto setCancel = symbol<void(Monitor*, bool (*)(void*, int))>(module, "TessMonitorSetCancelFunc");
        const auto deadline = symbol<void(Monitor*, int)>(module, "TessMonitorSetDeadlineMSecs");
        if (!create || !destroy || !segment || !image || !resolution || !recognize ||
            !newMonitor || !freeMonitor || !setContext || !setCancel || !deadline) return 1;

        const std::unique_ptr<Base, decltype(destroy)> api(create(), destroy);
        if (!api || !initialize(module, api.get(), directory, chinese)) return 1;
        if (cancel(context)) return 2;
        segment(api.get(), autoPage);
        image(api.get(), pixels, width, height, 1, width);
        resolution(api.get(), 144);
        struct Cancellation { void* context; OcrCancel check; } state{context, cancel};
        const std::unique_ptr<Monitor, decltype(freeMonitor)> monitor(newMonitor(), freeMonitor);
        if (!monitor) return 1;
        setContext(monitor.get(), &state);
        setCancel(monitor.get(), [](void* value, int) {
            const auto& request = *static_cast<const Cancellation*>(value);
            return request.check(request.context);
        });
        deadline(monitor.get(), 10000);
        const int result = recognize(api.get(), monitor.get());
        if (cancel(context)) return 2;
        if (result != 0) return 1;
        return emitWords(module, api.get(), context, emit, cancel);
    } catch (...) {
        return 1;
    }
}

} // namespace ippview
