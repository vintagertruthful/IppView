#pragma once

#include "image_actions.h"
#include <functional>

namespace ippview {

bool confirmDiscardEdits(HWND owner, bool dark, bool highContrast);

std::wstring pictureOutputSummary(unsigned width, unsigned height, PictureFormat format,
                                  const PixelBuffer* output);

struct EditorInput {
    PixelBuffer pixels;
    DecodeRequest decode;
    View orientation;
    unsigned width{}, height{};
    bool allowOverwrite{}, allowDecode{}, previewOnly{};
    bool dark{}, highContrast{};
    std::optional<PictureRevision> revision;
    std::wstring sourceName;
};

class ImageEditor {
public:
    ImageEditor();
    ~ImageEditor();
    bool open(HWND owner, EditorInput input, std::function<void(const std::filesystem::path&)> saved);
    bool activate() const;
    void update(bool dark, bool highContrast);
    bool handle(MSG& message);
    bool confirmClose();
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace ippview
