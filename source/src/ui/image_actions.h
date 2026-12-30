#pragma once

#include "image.h"
#include "view.h"
#include <commdlg.h>
#include <functional>
#include <memory>
#include <optional>

namespace ippview {

PixelBuffer orientPixels(const PixelBuffer& pixels, const View& view);
PixelBuffer resizePicture(const PixelBuffer& pixels, unsigned width, unsigned height);
bool copyPicture(HWND owner, const PixelBuffer& pixels);
bool copyText(HWND owner, std::wstring_view text);
struct ClipboardPicture {
    std::vector<std::filesystem::path> paths;
    PixelBuffer pixels;
};
ClipboardPicture readClipboardPicture(HWND owner);
enum class PictureFormat { Png, Jpeg, Bmp };
enum class CompressionResult { Saved, TooSmall, Failed };
CompressionResult saveCompressedPicture(const std::filesystem::path& destination, const PixelBuffer& pixels,
                                        std::uint64_t maxBytes, const std::function<bool()>& canPublish);
struct PictureRevision {
    std::uintmax_t bytes{};
    std::filesystem::file_time_type modified{};
    bool operator==(const PictureRevision&) const = default;
};
std::optional<PictureRevision> pictureRevision(const std::filesystem::path& path);
using PngBands = std::function<PixelBuffer(unsigned top, unsigned count)>;
bool savePngBands(const std::filesystem::path& destination, unsigned width, unsigned height,
                  const PngBands& read, bool replaceExisting, const std::function<bool()>& canPublish);
bool copyOriginalPicture(const std::filesystem::path& source, const std::filesystem::path& target);
bool savePicture(const std::filesystem::path& destination, const PixelBuffer& pixels,
                 PictureFormat format = PictureFormat::Png, std::optional<PictureRevision> expected = {},
                 bool replaceExisting = true, unsigned jpegQuality = 95,
                 const std::function<bool()>& canPublish = {});
enum class PrintResult { Printed, Cancelled, Failed };
PrintResult printPicture(HWND owner, PixelBuffer pixels, const wchar_t* name);
bool setDesktopPicture(const std::filesystem::path& path, bool fit);
std::optional<std::wstring> askImageName(HWND owner, const std::filesystem::path& path, bool dark, bool highContrast);
std::optional<std::filesystem::path> askSavePath(
    OPENFILENAMEW& dialog, const std::filesystem::path& proposed, bool dark, bool highContrast);
std::optional<std::filesystem::path> askProtectedSavePath(
    OPENFILENAMEW& dialog, const std::filesystem::path& proposed, bool dark, bool highContrast,
    std::optional<FileRevision>& revision);
HRESULT deletePicture(HWND owner, const std::filesystem::path& path, bool permanent);

class FileSharing {
public:
    FileSharing();
    ~FileSharing();
    bool show(HWND owner, const std::filesystem::path& path);
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace ippview
