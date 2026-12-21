#include "reading_progress.h"
#include "win_handle.h"

#include <algorithm>
#include <span>
#include <type_traits>

namespace ippview {
namespace {
namespace fs = std::filesystem;

constexpr size_t capacity = 128;
constexpr std::uint64_t signature = 0x3152475056505049ull; // IPPV PGR1, x64 little endian
struct Header {
    std::uint64_t signature{}, count{}, cleared{}, checksum{};
};
static_assert(sizeof(Header) == 32 && sizeof(ReadingMark) == 18 * 8 &&
              std::is_trivially_copyable_v<ReadingMark>);

struct ProgressLock {
    WinHandle handle{CreateMutexW(nullptr, FALSE, L"Local\\IppView.Progress.Write")};
    bool held{};
    ProgressLock() {
        if (!handle) return;
        const auto wait = WaitForSingleObject(handle.get(), 150);
        held = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
    }
    ~ProgressLock() { if (held) ReleaseMutex(handle.get()); }
};

std::uint64_t checksum(const ReadingHistory& history) {
    std::uint64_t result = 14695981039346656037ull ^ history.cleared;
    for (auto byte : std::as_bytes(std::span(history.marks)))
        result = (result ^ static_cast<unsigned char>(byte)) * 1099511628211ull;
    return result;
}

std::uint64_t timestamp() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return (std::uint64_t{now.dwHighDateTime} << 32) | now.dwLowDateTime;
}

bool valid(const ReadingMark& m) {
    return m.key.kind <= ReadingKind::Archive && m.key.id && m.id && m.bytes && m.modified &&
        m.order < 12 && m.jumped <= 1 && m.autoExif <= 1 && m.revision &&
        m.x >= 0 && m.x <= 1 && m.y >= 0 && m.y <= 1 && m.widthDip >= 0 && m.widthDip <= 1048576;
}

fs::path storage(const fs::path& settings) {
    return settings.parent_path() / L"reading.dat";
}

ReadingWrite publish(const fs::path& settings, const ReadingHistory& history) {
    std::error_code error;
    fs::create_directories(settings.parent_path(), error);
    if (error) return ReadingWrite::Failed;
    const auto path = storage(settings);
    const auto temporary = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) +
                           L"." + std::to_wstring(GetTickCount64()) + L".tmp";
    auto file = takeHandle(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                       FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return ReadingWrite::Failed;
    const Header header{signature, history.marks.size(), history.cleared, checksum(history)};
    const auto write = [&](const void* bytes, DWORD size) {
        DWORD written{};
        return !size || (WriteFile(file.get(), bytes, size, &written, nullptr) && written == size);
    };
    const bool ok = write(&header, sizeof(header)) &&
        write(history.marks.data(), static_cast<DWORD>(history.marks.size() * sizeof(ReadingMark)));
    file.reset();
    if (ok && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return ReadingWrite::Saved;
    // Even a reader sharing delete can temporarily prevent replacement.
    const auto reason = ok ? GetLastError() : ERROR_WRITE_FAULT;
    DeleteFileW(temporary.c_str());
    return reason == ERROR_ACCESS_DENIED || reason == ERROR_SHARING_VIOLATION ?
        ReadingWrite::Busy : ReadingWrite::Failed;
}
} // namespace

const ReadingMark* ReadingHistory::find(ReadingKey key) const {
    auto it = std::ranges::find(marks, key, &ReadingMark::key);
    return it == marks.end() ? nullptr : &*it;
}

std::optional<ReadingHistory> readProgress(const std::filesystem::path& settings) {
    if (settings.empty()) return {};
    ReadingHistory history;
    const auto path = storage(settings);
    auto file = takeHandle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return history;
        return {};
    }
    auto read = [&](void* bytes, DWORD size) {
        DWORD got{};
        return !size || (ReadFile(file.get(), bytes, size, &got, nullptr) && got == size);
    };
    Header header;
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.get(), &length) || !read(&header, sizeof(header)) ||
        header.signature != signature || header.count > capacity ||
        length.QuadPart != static_cast<LONGLONG>(sizeof(header) + header.count * sizeof(ReadingMark))) return {};
    history.cleared = header.cleared;
    history.marks.resize(static_cast<size_t>(header.count));
    if (!read(history.marks.data(), static_cast<DWORD>(header.count * sizeof(ReadingMark))) ||
        checksum(history) != header.checksum || !std::ranges::all_of(history.marks, valid)) return {};
    return history;
}

ReadingWrite saveProgress(const std::filesystem::path& settings, ReadingHistory& observed, ReadingMark mark) {
    ProgressLock lock;
    if (!lock.held) return ReadingWrite::Failed;
    auto history = readProgress(settings);
    if (!history) return ReadingWrite::Failed;
    // Merge unrelated windows. An old window must never resurrect a removed record
    // or overwrite another reader's newer position on shutdown.
    const auto revision = [&](const ReadingHistory& h) {
        const auto* saved = h.find(mark.key);
        return saved ? saved->revision : 0;
    };
    const auto prior = revision(*history);
    if (history->cleared != observed.cleared || prior != revision(observed)) {
        observed = std::move(*history);
        return ReadingWrite::Stale;
    }
    mark.revision = std::max(timestamp(), prior + 1);
    if (!valid(mark)) return ReadingWrite::Failed;
    auto& marks = history->marks;
    std::erase_if(marks, [&](const auto& m) { return m.key == mark.key; });
    if (marks.size() == capacity) marks.erase(marks.begin());
    marks.push_back(mark);
    const auto result = publish(settings, *history);
    if (result != ReadingWrite::Saved) return result;
    observed = std::move(*history);
    return ReadingWrite::Saved;
}

bool eraseProgress(const std::filesystem::path& settings, std::optional<ReadingKey> key) {
    if (settings.empty()) return false;
    ProgressLock lock;
    if (!lock.held) return false;
    if (!key) {
        // An empty generation invalidates unsaved positions even in older windows.
        return publish(settings, ReadingHistory{timestamp(), {}}) == ReadingWrite::Saved;
    }
    auto history = readProgress(settings);
    if (!history) return false;
    const auto removed = std::erase_if(history->marks, [&](const auto& m) { return m.key == *key; });
    return !removed || publish(settings, *history) == ReadingWrite::Saved;
}
} // namespace ippview
