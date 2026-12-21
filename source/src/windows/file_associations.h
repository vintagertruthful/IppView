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
};

std::vector<FileAssociation> readFileAssociations();
LSTATUS applyFileAssociations(std::span<const std::wstring_view> selected);
LSTATUS registerImageViewer(AssociationScope scope = AssociationScope::User);
LSTATUS unregisterImageViewer(AssociationScope scope = AssociationScope::User);
bool hasDefaultAppsRegistration();
bool openDefaultApps(HWND owner, bool registered);

} // namespace ippview
