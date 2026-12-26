#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

namespace ippview {

// Call on the download worker. The caller owns the ZIP and may remove it on
// return. A true result asks the viewer to close normally so the helper can run.
bool startPortableUpdate(const std::filesystem::path& zip, std::wstring_view sha256,
                         std::uint64_t bytes, std::wstring_view version);

// Dispatch before viewer startup. The restarted viewer continues after cleanup.
std::optional<int> portableUpdateCommand(std::wstring_view command);

} // namespace ippview
