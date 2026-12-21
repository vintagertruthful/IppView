#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ippview {
bool browserLink(std::wstring_view text);

struct OcrFile {
    const wchar_t* name;
    const wchar_t* host;
    const wchar_t* path;
    std::string_view sha256;
    size_t size;
};
using OcrPackage = std::vector<std::vector<char>>;
} // namespace ippview
