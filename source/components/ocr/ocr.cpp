#include "../../src/vision/ocr_component_api.h"
#include <windows.h>
#include <tesseract/baseapi.h>
#include <tesseract/ocrclass.h>
#include <tesseract/resultiterator.h>
#include <memory>
#include <string_view>
#include <vector>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {
bool model(const char* filename, std::vector<char>* data) {
    const std::string_view name(filename);
    const int id = name.ends_with("chi_sim.traineddata") ? 2 : name.ends_with("eng.traineddata") ? 1 : 0;
    if (!id) return false;
    const auto module = reinterpret_cast<HMODULE>(&__ImageBase);
    const auto info = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
    if (!info) return false;
    const auto raw = static_cast<const char*>(LockResource(LoadResource(module, info)));
    const auto size = SizeofResource(module, info);
    if (!raw || !size) return false;
    data->assign(raw, raw + size);
    return true;
}
}

extern "C" int IppViewRecognizeTextV1(const std::uint8_t* pixels, int width, int height, bool chinese,
                                      void* context, ippview::OcrEmit emit, ippview::OcrCancel cancel) noexcept {
    if (!pixels || !emit || !cancel || width < 1 || height < 1 || width > 2600 || height > 2600 ||
        width * height > 4'000'000) return 1;
    try {
        if (cancel(context)) return 2;
        tesseract::TessBaseAPI api;
        if (api.Init(nullptr, 0, chinese ? "chi_sim+eng" : "eng", tesseract::OEM_LSTM_ONLY,
                     nullptr, 0, nullptr, nullptr, false, model) != 0) return 1;
        api.SetPageSegMode(tesseract::PSM_AUTO);
        api.SetImage(pixels, width, height, 1, width);
        api.SetSourceResolution(144);
        struct Cancellation { void* context; ippview::OcrCancel check; } state{context, cancel};
        tesseract::ETEXT_DESC monitor;
        monitor.cancel_this = &state;
        monitor.cancel = [](void* value, int) {
            const auto& state = *static_cast<Cancellation*>(value);
            return state.check(state.context);
        };
        monitor.set_deadline_msecs(10000);
        if (api.Recognize(&monitor) != 0 || cancel(context)) return cancel(context) ? 2 : 1;
        const std::unique_ptr<tesseract::ResultIterator> words(api.GetIterator());
        if (!words) return 0;
        constexpr auto level = tesseract::RIL_WORD;
        do {
            const std::unique_ptr<char[]> text(words->GetUTF8Text(level));
            ippview::OcrWordView word{text.get(), 0, 0, 0, 0, words->IsAtBeginningOf(tesseract::RIL_TEXTLINE)};
            if (text && text[0] && words->BoundingBox(level, &word.left, &word.top, &word.right, &word.bottom) &&
                !emit(context, word)) return 2;
        } while (!cancel(context) && words->Next(level));
        return cancel(context) ? 2 : 0;
    } catch (...) {
        return 1;
    }
}
