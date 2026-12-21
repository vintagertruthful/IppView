#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <windows.h>

namespace ippview {

struct DecodeRequest;
struct RegionRequest;
struct Image;
struct PixelBuffer;

inline constexpr std::array diskCacheLimits{128u, 256u, 512u, 1024u, 2048u, 5120u, 10240u, 20480u};
inline constexpr unsigned defaultDiskCacheMiB = 512;
inline constexpr std::uint64_t diskCacheMiB = 1024 * 1024;

struct DiskCacheOptions {
    std::filesystem::path directory;
    std::uint64_t quota{};
    explicit operator bool() const { return !directory.empty() && quota; }
    bool operator==(const DiskCacheOptions&) const = default;
};

DiskCacheOptions diskCacheOptions(const std::filesystem::path& chosenFolder,
                                  const std::filesystem::path& preferences, unsigned capacityMiB);

struct DiskCacheKey {
    std::filesystem::path source;
    std::array<std::uint64_t, 7> identity{};
    std::array<unsigned char, 32> digest{};
};

std::optional<DiskCacheKey> diskPreviewKey(const DecodeRequest& request);
std::optional<DiskCacheKey> diskRegionKey(const RegionRequest& request);
bool loadDiskPreview(const DiskCacheOptions& options, const DiskCacheKey& key, Image& image);
bool loadDiskRegion(const DiskCacheOptions& options, const DiskCacheKey& key, PixelBuffer& pixels);
bool cacheablePreview(const Image& image);

struct DiskCacheWrite {
    DiskCacheOptions options;
    std::optional<DiskCacheKey> key;
    std::shared_ptr<const PixelBuffer> pixels;
    std::shared_ptr<const Image> image;
    std::uint64_t generation{};
};

bool writeDiskCache(const DiskCacheWrite& request, const std::atomic<std::uint64_t>& latest);
std::uint64_t diskCacheSize(const DiskCacheOptions& options);
HANDLE reservePngCacheFile(const DiskCacheOptions& options, std::uint64_t bytes);

} // namespace ippview
