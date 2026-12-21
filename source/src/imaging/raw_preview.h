#pragma once

#include <atomic>
#include <cstdint>
#include <fstream>
#include <span>
#include <string_view>
#include <vector>

namespace ippview {
struct DecodeRequest;
struct Image;
struct HeifJpeg;
bool readHeifJpeg(HeifJpeg&& jpeg, const DecodeRequest& request,
                  const std::atomic<std::uint64_t>& latest, Image& image, bool full);

namespace raw {
struct Preview {
    std::uint64_t offset{}, length{};
    unsigned orientation{}; // EXIF 1..8, zero if absent
    unsigned width{}, height{}; // both zero for JPEG, otherwise tightly packed RGB8
};

class Input {
public:
    Input(const DecodeRequest& request, std::uint64_t size, const std::atomic<std::uint64_t>& latest);
    std::uint64_t size() const { return size_; }
    bool read(std::uint64_t offset, std::span<std::uint8_t> bytes);
    void add(Preview preview);
    std::span<const Preview> candidates() const { return candidates_; }

private:
    std::ifstream stream_;
    std::uint64_t size_, generation_;
    const std::atomic<std::uint64_t>& latest_;
    std::vector<Preview> candidates_;
    unsigned reads_{};
    std::uint64_t bytesRead_{};
};

void locateCamera(Input& input, std::wstring_view extension);
void locateTiff(Input& input, std::wstring_view extension);
} // namespace raw

bool readCameraPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, Image& image);
} // namespace ippview
