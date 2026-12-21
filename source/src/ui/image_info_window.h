#pragma once

#include "chrome_theme.h"
#include <string>
#include <vector>

namespace ippview {

struct ImageInfoRow {
    enum class Tag { None, Muted, Accent };
    std::wstring label;
    std::wstring value;
    Tag tag{Tag::None};
};

struct ImageInfoGroup {
    std::wstring title;
    std::vector<ImageInfoRow> rows;
};

struct PictureInfo {
    std::wstring name, path;
    std::vector<ImageInfoRow> file, display;
    unsigned page{};
    std::wstring diagnostic;
};

void showImageInfo(HWND owner, const PictureInfo& info, bool dark, bool highContrast);

} // namespace ippview
