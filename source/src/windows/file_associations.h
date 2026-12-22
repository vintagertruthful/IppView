#pragma once

#include <windows.h>
#include <span>
#include <string_view>
#include <vector>

namespace ippview {

enum class FormatGroup { Standard, Modern, Raw, Other };
enum class AssociationScope { User, Machine };

struct FileAssociation {
    std::wstring_view extension;
    FormatGroup group;
    bool available;
    bool registered;
    bool currentDefault;
    bool needsChoice;
};

std::vector<FileAssociation> readFileAssociations();
inline constexpr std::wstring_view installedFormatsOption = L"--ippview-installed-formats=";
LSTATUS applyInstalledFormats(std::wstring_view selection);
LSTATUS applyFileAssociations(std::span<const std::wstring_view> selected, HWND owner);
LSTATUS registerImageViewer(AssociationScope scope = AssociationScope::User);
LSTATUS unregisterImageViewer(AssociationScope scope = AssociationScope::User);
bool hasDefaultAppsRegistration();
bool openDefaultApps(HWND owner, bool registered);

} // namespace ippview
