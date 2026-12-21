#pragma once

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <string>
#include <string_view>

namespace ippview {

inline constexpr size_t signatureBytes = 64;

inline std::wstring_view imageSignature(std::string_view text) {
    text = text.substr(0, signatureBytes);
    using namespace std::literals;
    if (text.starts_with("\xff\xd8\xff"sv)) return L".jpg";
    if (text.starts_with("\x89PNG\r\n\x1a\n"sv)) return L".png";
    if (text.starts_with("GIF87a"sv) || text.starts_with("GIF89a"sv)) return L".gif";
    if (text.starts_with("BM"sv)) return L".bmp";
    if (text.starts_with("II*\0"sv) || text.starts_with("MM\0*"sv) ||
        text.starts_with("II+\0"sv) || text.starts_with("MM\0+"sv)) return L".tif";
    if (text.starts_with("8BPS"sv)) return text.size() >= 6 && text[5] == 2 ? L".psb" : L".psd";
    if (text.starts_with("\xff\x0a"sv) || text.starts_with("\0\0\0\x0cJXL \r\n\x87\n"sv)) return L".jxl";
    if (text.size() >= 12 && text.starts_with("RIFF"sv)) {
        if (text.substr(8, 4) == "WEBP") return L".webp";
        if (text.substr(8, 4) == "ACON") return L".ani";
    }
    if (text.size() < 16 || text.substr(4, 4) != "ftyp") return {};
    const auto byte = [&](size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(text[i])); };
    const auto size = std::min<size_t>((byte(0) << 24) | (byte(1) << 16) | (byte(2) << 8) | byte(3), text.size());
    bool heif{};
    for (size_t i = 8; i + 4 <= size; i += i == 8 ? 8 : 4) {
        const auto brand = text.substr(i, 4);
        if (brand == "avif" || brand == "avis") return L".avif";
        heif |= brand == "mif1" || brand == "mif2" || brand == "msf1" ||
                brand == "heic" || brand == "heix" || brand == "heim" || brand == "heis" ||
                brand == "hevc" || brand == "hevx" || brand == "hevm" || brand == "hevs";
    }
    return heif ? L".heic" : L"";
}

inline bool sameImageExtension(std::wstring_view expected, const std::wstring& path) {
    if (expected.size() == path.size() && _wcsnicmp(path.c_str(), expected.data(), path.size()) == 0) return true;
    const auto oneOf = [&](std::initializer_list<const wchar_t*> aliases) {
        return std::ranges::any_of(aliases, [&](auto alias) { return _wcsicmp(path.c_str(), alias) == 0; });
    };
    if (expected == L".jpg") return oneOf({L".jpeg", L".jpe", L".jfif"});
    if (expected == L".png") return oneOf({L".apng"});
    if (expected == L".bmp") return oneOf({L".dib"});
    if (expected == L".tif") return oneOf({L".tiff"});
    if (expected == L".avif") return oneOf({L".avifs"});
    if (expected == L".heic") return oneOf({L".heif", L".hif", L".heics", L".heifs"});
    return false;
}

} // namespace ippview
