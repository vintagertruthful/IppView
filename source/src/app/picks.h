#pragma once

#include "image_archive.h"
#include <set>

namespace ippview::viewer {

struct PickSource {
    std::filesystem::path path;
    FileRevision revision;
    ArchiveImage entry;
};

// Paths are absolute and normalized on entry to App::open. A physical member
// position survives reordering, including two members with identical names.
struct PickKey {
    const std::filesystem::path& path;
    std::optional<std::int64_t> position;
    PickKey(const std::filesystem::path& file, const ArchiveImage& entry) : path(file) {
        if (entry) position = entry.item().position;
    }
    PickKey(const PickSource& source) : PickKey(source.path, source.entry) {}
};

struct PickLess {
    using is_transparent = void;
    bool operator()(PickKey a, PickKey b) const {
        const int order = CompareStringOrdinal(a.path.c_str(), -1, b.path.c_str(), -1, TRUE);
        return order == CSTR_LESS_THAN || (order == CSTR_EQUAL && a.position < b.position);
    }
};

struct SessionPicks {
    std::set<PickSource, PickLess> items;
    bool filtered{};
    std::vector<std::filesystem::path> allFiles;
    std::vector<size_t> archiveRanks;

    void restore(std::vector<std::filesystem::path>& files) {
        if (!allFiles.empty()) files = std::move(allFiles);
        allFiles.clear();
        archiveRanks.clear();
        filtered = false;
    }
    size_t fullRank(size_t index) const { return filtered ? archiveRanks.at(index) : index; }
    std::wstring pathText() const {
        std::wstring text;
        for (const auto& source : items) {
            if (!text.empty()) text += L"\r\n";
            text += source.path.native();
            if (!source.entry) continue;
            const auto& item = source.entry.item();
            text += L"  ›  [#" + std::to_wstring(item.position) + L"] ";
            // A member name is untrusted. It must not inject a second clipboard line.
            for (const auto c : item.name)
                text += (c < 32 || c == 0x85 || c == 0x2028 || c == 0x2029) ? L'\uFFFD' : c;
        }
        return text;
    }
};

} // namespace ippview::viewer
