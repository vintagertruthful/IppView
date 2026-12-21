#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>
#include <wincodec.h>
#include <wrl/client.h>

namespace ippview {

struct HeifJpeg {
    std::vector<std::uint8_t> data;
    unsigned width{}, height{};
    bool hasIcc{};
};

// A JPEG primary still returns its diagnostic. Only non-empty data permits a decode attempt.
const wchar_t* unsupportedHeifPayload(const std::filesystem::path& path, std::span<const std::uint8_t> bytes,
                                      std::uint64_t fileSize, HeifJpeg* jpeg = nullptr);

HRESULT readHeifCollectionFrame(IWICImagingFactory* factory, const std::filesystem::path& path,
                                std::span<const std::uint8_t> bytes, unsigned page, UINT& pages,
                                Microsoft::WRL::ComPtr<IWICBitmapDecoder>& decoder,
                                Microsoft::WRL::ComPtr<IWICBitmapFrameDecode>& frame);

} // namespace ippview
