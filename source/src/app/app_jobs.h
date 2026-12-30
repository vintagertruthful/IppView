#pragma once
#include "launch.h"
#include "image_actions.h"
#include "preview_plan.h"
#include "win_handle.h"

namespace ippview::viewer {

struct FolderRequest {
    fs::path root;
    FolderOrder order;
    bool selectFirst{};
    bool reportExplorerFallback{};
    std::uint64_t generation{};
};

struct FolderResult {
    Paths paths;
    bool followedExplorer{};
};

struct CachedPngRequest {
    fs::path path;
    Point canvasSize;
    std::uint64_t generation{};
};

struct GraphicsRequest {
    GraphicsPreference preference{};
    HMONITOR monitor{};
    bool diagnostics{};
    std::uint64_t generation{};
};

struct SourceRevisionRequest {
    fs::path path;
    std::uint64_t generation{};
};

struct SourceRevision {
    PictureRevision picture;
    FileRevision file;
    bool operator==(const SourceRevision&) const = default;
};

struct ArchiveExtractRequest {
    ArchiveImage entry;
    fs::path target;
    std::shared_ptr<const ArchiveTempImage> temp;
    std::optional<FileRevision> targetRevision;
    std::uint64_t generation{};
};

struct FullPictureExport {
    DecodeRequest input;
    std::shared_ptr<const ArchiveTempImage> temp;
    std::shared_ptr<const NativeRows> nativeRows;
    std::optional<PictureRevision> sourceRevision;
    std::optional<FileRevision> sourceFileRevision, targetRevision;
    fs::path target;
    View orientation;
    unsigned width{}, height{};
    PixelBuffer preview;
    std::uint64_t compressionBytes{};
    std::optional<RegionRequest> largeRegion;
    std::uint64_t generation{};
};

enum class ExportResult { WriteFailed, Saved, FullSizeUnavailable, SourceChanged, TooSmall };

struct RotateSaveRequest {
    DecodeRequest input;
    PictureFormat format{PictureFormat::Png};
    PictureRevision sourceRevision;
    std::optional<FileRevision> sourceFileRevision;
    View orientation;
    unsigned width{}, height{};
    std::shared_ptr<WinHandle> doneEvent;
    std::uint64_t generation{};
};

enum class RotateSaveStatus { WriteFailed, Saved, Unavailable, SourceChanged };

struct RotateSaveResult {
    RotateSaveStatus status{RotateSaveStatus::WriteFailed};
    std::optional<SourceRevision> savedRevision;
};

FolderResult scanFolder(const FolderRequest& request, const std::atomic<std::uint64_t>& latest);
DecodedPreview decodePreview(const PreviewRequest& request, const std::atomic<std::uint64_t>& latest);
ExportResult exportFullPicture(const FullPictureExport& job, const std::atomic<std::uint64_t>& latest);
RotateSaveResult saveRotatedPicture(const RotateSaveRequest& job, const std::atomic<std::uint64_t>& latest);

} // namespace ippview::viewer
