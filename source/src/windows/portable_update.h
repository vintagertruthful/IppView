#pragma once

#include "github_update.h"
#include <filesystem>
#include <optional>
#include <string_view>

namespace ippview {

// Call on the download worker. The caller owns the ZIP and may remove it on
// return. Only None asks the viewer to close so the helper can publish the files.
UpdateError startPortableUpdate(const std::filesystem::path& zip, const ReleaseUpdate& release);

// Dispatch before viewer startup. The restarted viewer continues after cleanup.
std::optional<int> portableUpdateCommand(std::wstring_view command);

} // namespace ippview
