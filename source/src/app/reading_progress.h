#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace ippview {

// One record per file (including the member of an archive), folder or archive.
// File IDs survive renames. Never persist paths, display names, passwords or pixels.
enum class ReadingKind : std::uint64_t { Image, Member, Folder, Archive };

struct ReadingKey {
    ReadingKind kind{};
    std::uint64_t volume{}, id{}, member{};
    bool operator==(const ReadingKey&) const = default;
};

struct ReadingMark {
    ReadingKey key;
    std::uint64_t volume{}, id{}, bytes{}, modified{};
    std::uint64_t member{}, memberBytes{}, crc{};
    std::uint64_t order{}, jumped{}, autoExif{};
    double x{}, y{}, widthDip{};
    std::uint64_t revision{};
};

struct ReadingHistory {
    std::uint64_t cleared{};
    std::vector<ReadingMark> marks;
    const ReadingMark* find(ReadingKey key) const;
};

enum class ReadingWrite { Saved, Stale, Busy, Failed };
std::optional<ReadingHistory> readProgress(const std::filesystem::path& settings);
ReadingWrite saveProgress(const std::filesystem::path& settings, ReadingHistory& observed, ReadingMark mark);
bool eraseProgress(const std::filesystem::path& settings, std::optional<ReadingKey> key);

} // namespace ippview
