#pragma once
#include <cstdint>
#include <string>

namespace ippview {

enum class UpdateAction { Check, Download, Cancel, Skip, Apply };
enum class UpdatePhase { Idle, Checking, Current, Available, Downloading, Ready, Applying, Error };

// Snapshot copied by the settings window. Network workers never access controls.
struct UpdateView {
    UpdatePhase phase{};
    bool portable{}, skipped{};
    std::wstring version, notes, message;
    std::uint64_t bytes{};
    unsigned progress{};
    bool operator==(const UpdateView&) const = default;
};

} // namespace ippview
