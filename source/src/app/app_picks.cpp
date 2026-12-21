#include "app.h"
#include "archive_common.h"
#include "image_actions.h"
#include "localization.h"
#include <unordered_set>

namespace ippview::viewer {

bool App::canPick() const {
    return !current_.empty() && !loading_ && !selectingFolder_ && !archiveScanning_ && !inWebtoon() &&
           !compare_.showA && !compare_.leftActive && (hasImage() || currentPicked());
}

bool App::currentPicked() const {
    if (picks_.items.empty() || current_.empty() || inWebtoon()) return false;
    const auto it = picks_.items.find(PickKey{current_, activeArchive_});
    return it != picks_.items.end() && (!activeArchive_ ||
        archiveRevisionMatches(activeArchive_.archive->revision, it->entry.archive->revision));
}

std::wstring App::pickStatus() const {
    if (picks_.items.empty()) return {};
    std::wstring status = currentPicked() ? L"✓ " : L"";
    status += tr(picks_.filtered ? L"仅看已选" : L"已选");
    return status + L" " + std::to_wstring(picks_.items.size());
}

std::vector<PickSource> App::pickedSources() const {
    return {picks_.items.begin(), picks_.items.end()};
}

size_t App::visibleArchiveRank() const {
    const auto rank = activeArchive_.rank();
    if (!picks_.filtered) return rank;
    const auto& ranks = picks_.archiveRanks;
    const auto found = std::ranges::lower_bound(ranks, rank);
    return found != ranks.end() && *found == rank ? static_cast<size_t>(found - ranks.begin()) : ranks.size();
}

void App::refreshPickedView() {
    const auto previous = index_;
    cancelQueuedBrowse();
    cancelPreload();
    if (picks_.filtered) {
        if (activeArchive_) {
            auto& ranks = picks_.archiveRanks;
            ranks.clear();
            for (size_t rank = 0; rank < activeArchive_.archive->images.size(); ++rank) {
                const auto entry = activeArchive_.atRank(rank);
                const auto it = picks_.items.find(PickKey{current_, entry});
                if (it != picks_.items.end() &&
                    archiveRevisionMatches(entry.archive->revision, it->entry.archive->revision))
                    ranks.push_back(rank);
            }
        } else {
            if (picks_.allFiles.empty()) picks_.allFiles = std::move(files_);
            files_.clear();
            std::unordered_set<const PickSource*> seen;
            for (const auto& path : picks_.allFiles) {
                const auto it = picks_.items.find(PickKey{path, {}});
                if (it != picks_.items.end() && seen.insert(&*it).second) files_.push_back(path);
            }
        }
        if (!collectionSize()) {
            picks_.restore(files_);
            showBrowseFeedback(L"当前列表没有已选图片，已显示全部。");
        }
    }
    thumbnailStrip_->reset();
    if (activeArchive_) index_ = visibleArchiveRank();
    else {
        const auto it = std::ranges::find_if(files_, [&](const auto& path) { return samePath(path, current_); });
        index_ = static_cast<size_t>(it - files_.begin());
    }
    // Keep the displayed image across changes in rank. If it just disappeared,
    // move to its successor (or the final remaining item).
    if (collectionSize() && index_ >= collectionSize()) {
        openCollectionIndex(std::min(previous, collectionSize() - 1));
        return;
    }
    syncButtons();
    schedulePreload();
}

void App::togglePick() {
    if (!canPick()) return;
    const auto existing = picks_.items.find(PickKey{current_, activeArchive_});
    if (currentPicked()) {
        picks_.items.erase(existing);
        if (picks_.filtered) {
            refreshPickedView();
            return;
        }
        showBrowseFeedback(L"已取消标记");
    } else {
        const auto revision = fileRevision(current_);
        if (!revision || (activeArchive_ ? !archiveUnchanged(*activeArchive_.archive) :
            (image_.ippStillRevision && image_.ippStillRevision != revision) ||
            pictureRevision(current_) != PictureRevision{image_.fileBytes, image_.modified})) {
            showBrowseFeedback(L"源文件已更改或无法访问，请重新打开。");
            return;
        }
        auto entry = activeArchive_;
        entry.order.reset();
        if (existing != picks_.items.end()) picks_.items.erase(existing);
        picks_.items.insert(PickSource{current_, *revision, std::move(entry)});
        showBrowseFeedback(L"已标记");
    }
    syncButtons();
}

void App::togglePickedOnly() {
    if (picks_.filtered) picks_.restore(files_);
    else {
        if (inWebtoon() || loading_ || selectingFolder_ || archiveScanning_ || current_.empty()) return;
        if (picks_.items.empty()) {
            showBrowseFeedback(L"请先标记图片。");
            return;
        }
        picks_.filtered = true;
    }
    setSlideshow(false);
    refreshPickedView();
}

void App::clearPicks() {
    picks_.items.clear();
    if (picks_.filtered) {
        picks_.restore(files_);
        refreshPickedView();
    } else syncButtons();
    showBrowseFeedback(L"已清除全部标记");
}

void App::copyPickedPaths() {
    if (picks_.items.empty()) {
        showBrowseFeedback(L"请先标记图片。");
        return;
    }
    if (!copyText(window, picks_.pathText())) warn(L"无法写入剪贴板。");
    else showBrowseFeedback(L"已复制选中路径");
}

} // namespace ippview::viewer
