#pragma once

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace ippview {

enum class UpdateError { None, Timeout, Cancelled, Server, Invalid, NoPackage, Disk, Integrity, Blocked, Busy };

struct ReleaseUpdate {
    std::wstring version, notes, name, url, sha256;
    std::uint64_t bytes{};
};

// On success an empty version means there is no newer published release.
UpdateError checkGitHubUpdate(std::wstring_view currentVersion, bool portable,
                              const std::atomic_bool& cancelled, ReleaseUpdate& out);
// Target must be a new file in the caller's private staging directory.
UpdateError downloadGitHubUpdate(const ReleaseUpdate& release, const std::filesystem::path& target,
                                 const std::atomic_bool& cancelled, const std::function<void(unsigned)>& progress);
bool verifyUpdateFile(const std::filesystem::path& path, std::wstring_view sha256, std::uint64_t bytes);
// The caller keeps the handle pinned. On success its next read starts at byte zero.
bool verifyAndRewindUpdateFile(HANDLE file, const ReleaseUpdate& release);

} // namespace ippview
