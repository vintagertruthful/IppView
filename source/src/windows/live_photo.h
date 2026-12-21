#pragma once

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

namespace ippview {
class AnimationDecoder;

struct LivePhoto {
    std::filesystem::path path;
    std::uint64_t offset{}, bytes{};
    std::filesystem::file_time_type modified{};
    std::uint64_t sourceBytes{}; // The video can end before a vendor trailer.
};

bool livePhotoExtension(std::wstring_view extension);

struct LivePhotoProbe {
    std::filesystem::path path;
    std::uint64_t generation{};
};
std::optional<LivePhoto> findLivePhoto(const LivePhotoProbe& request, const std::atomic<std::uint64_t>& latest);

struct LiveClipRequest {
    LivePhoto photo;
    std::uint64_t generation{};
};
struct LiveClip {
    std::filesystem::path path;
    bool temporary{};
    std::unique_ptr<AnimationDecoder> sequence;
    ~LiveClip();
};
std::shared_ptr<LiveClip> prepareLiveClip(const LiveClipRequest& request, const std::atomic<std::uint64_t>& latest);

// Posts closedMessage to owner with the playback HWND and a failure flag when the clip ends.
HWND showLiveClip(HWND canvas, HWND owner, UINT closedMessage, std::shared_ptr<LiveClip> clip, COLORREF background);
void setLiveClipBackground(HWND window, COLORREF background);
} // namespace ippview
