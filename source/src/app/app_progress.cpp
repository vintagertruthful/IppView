#include "app.h"
#include "confirm_removal.h"

#include <algorithm>
#include <ranges>

namespace ippview::viewer {
namespace {

bool sameFile(const ReadingMark& mark, const FileRevision& file) {
    return mark.volume == file.volume && mark.id == file.id &&
           mark.bytes == file.bytes && mark.modified == file.modified;
}

bool sameMember(const ReadingMark& mark, const ArchiveImage& page) {
    return page && mark.member == static_cast<std::uint64_t>(page.item().position) &&
           mark.memberBytes == page.item().size && mark.crc == page.item().crc &&
           (!page.item().encrypted || page.password);
}

bool localFile(const fs::path& path) {
    if (path.empty() || !path.is_absolute() || path.native().starts_with(L"\\\\")) return false;
    const auto drive = GetDriveTypeW(path.root_path().c_str());
    return drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE;
}

bool matchesPage(const WebtoonPosition& page, const ReadingMark& mark) {
    if (page.archive) return sameMember(mark, page.archive);
    // Avoid opening every file in a large chapter on the UI thread. Header
    // measurement already captured the size and Windows file clock for each page.
    if (page.source.fileBytes != mark.bytes ||
        static_cast<std::uint64_t>(page.source.modified.time_since_epoch().count()) != mark.modified) return false;
    const auto file = fileRevision(page.source.path);
    return file && sameFile(mark, *file);
}
} // namespace

std::optional<ReadingKey> App::progressKey(bool chapter) const {
    if (!localFile(current_) || !hasImage() || loading_) return {};
    if (chapter && !activeArchive_) {
        if (folder_.empty()) return {};
        const auto directory = folderIdentity(current_.parent_path());
        if (!directory || !directory->id) return {};
        return ReadingKey{ReadingKind::Folder, directory->volume, directory->id};
    }
    const auto file = fileRevision(current_);
    if (!file || !file->id) return {};
    if (chapter) return ReadingKey{ReadingKind::Archive, file->volume, file->id};
    if (activeArchive_) return ReadingKey{ReadingKind::Member, file->volume, file->id,
                                           static_cast<std::uint64_t>(activeArchive_.item().position)};
    return ReadingKey{ReadingKind::Image, file->volume, file->id, page_};
}

void App::resetProgress() {
    KillTimer(window, progressTimer);
    ++progressEpoch_;
    progressSave_ = ProgressSave::Idle;
    resumeChapter_.reset();
    history_.reset();
    progressSource_.reset();
}

void App::loadReadingProgress(bool offer, bool wholeChapter) {
    if (!prefs_.rememberReading || !localFile(current_) || loading_ || !hasImage() || slideshow_) return;
    progressSource_ = fileRevision(current_);
    if (!progressSource_ || !progressSource_->id || (activeArchive_ && !archiveUnchanged(*activeArchive_.archive))) return;
    if (!activeArchive_ && (progressSource_->bytes != image_.fileBytes ||
        progressSource_->modified != static_cast<std::uint64_t>(image_.modified.time_since_epoch().count()) ||
        (image_.ippStillRevision && image_.ippStillRevision != progressSource_))) return;
    history_ = readProgress(configPath_);
    if (!history_) {
        showBrowseFeedback(L"无法读取阅读进度。可在右键菜单中清空后重试。");
        return;
    }
    if (!offer || history_->marks.empty() || inWebtoon() || image_.animationFrames > 1 ||
        !loadPreferences(configPath_).rememberReading) return;
    const auto singleKey = progressKey(false);
    const auto chapterKey = progressKey(true);
    const auto* single = singleKey ? history_->find(*singleKey) : nullptr;
    const auto* chapter = chapterKey ? history_->find(*chapterKey) : nullptr;
    if (single && (!sameFile(*single, *progressSource_) || (single->autoExif != 0) != prefs_.autoExif ||
                   (activeArchive_ && !sameMember(*single, activeArchive_)))) single = nullptr;
    if (chapter && (!canStartWebtoon() || (chapter->autoExif != 0) != prefs_.autoExif ||
                    ((!wholeChapter || activeArchive_) && !sameFile(*chapter, *progressSource_)))) chapter = nullptr;
    if (chapter && activeArchive_) {
        const auto& entries = activeArchive_.archive->images;
        const auto it = std::ranges::find(entries, static_cast<std::int64_t>(chapter->member), &ArchiveItem::position);
        auto page = activeArchive_;
        page.index = static_cast<size_t>(it - entries.begin());
        if (it == entries.end() || !sameMember(*chapter, page)) chapter = nullptr;
    }
    if (!chapter && !single) return;
    const bool continuous = chapter && (wholeChapter || !single || chapter->revision > single->revision);
    const auto mark = continuous ? *chapter : *single;
    const auto epoch = progressEpoch_;
    const auto prompt = continuous ? L"继续上次的条漫阅读？" : L"继续上次的长图阅读？";
    if (MessageBoxW(window, tr(prompt), appName, MB_YESNO | MB_ICONQUESTION) != IDYES ||
        shuttingDown_ || epoch != progressEpoch_ || !prefs_.rememberReading) return;
    const auto latest = readProgress(configPath_);
    const auto saved = latest ? latest->find(mark.key) : nullptr;
    if (!saved || saved->revision != mark.revision || fileRevision(current_) != progressSource_) return;
    if (continuous) {
        if (activeArchive_) {
            const FolderOrder order{static_cast<FolderSort>(mark.order / 2), (mark.order & 1) != 0};
            if (archiveSortSupported(order.by) && activeArchive_.sortBy(order)) {
                index_ = activeArchive_.rank();
                thumbnailStrip_->reset();
            }
        }
        beginWebtoon();
        if (inWebtoon()) resumeChapter_ = mark;
        return;
    }
    beginReading(imageSize());
    const auto size = canvasSize(), image = imageSize();
    if (mark.widthDip > 0)
        view_.readingScale = static_cast<float>(std::clamp(mark.widthDip * dpi_, 1.0, 1048576.0) / image.x);
    const double scale = view_.scale(size, image);
    view_.scrollReading(size, image, mark.y * image.y * scale - size.y / 2);
    view_.pan.x = (0.5 - mark.x) * image.x * scale;
    view_.clamp(size, image);
    refresh();
}

void App::restoreChapterProgress() {
    const auto mark = std::exchange(resumeChapter_, std::nullopt);
    if (!mark || !prefs_.rememberReading) return;
    const auto latest = readProgress(configPath_);
    const auto saved = latest ? latest->find(mark->key) : nullptr;
    if (!saved || saved->revision != mark->revision || progressKey(true) != mark->key ||
        (activeArchive_ && !archiveUnchanged(*activeArchive_.archive))) return;
    syncWebtoonGeometry();
    for (size_t rank = 0; rank < webtoon_->size(); ++rank) {
        const auto page = webtoon_->position(rank);
        if (!page || !matchesPage(*page, *mark)) continue;
        if (mark->widthDip > 0) {
            const float savedWidth = static_cast<float>(std::clamp(mark->widthDip * dpi_, 1.0, 1048576.0));
            // Older records store a displayed width, not a zoom mode. Do not
            // turn it into an extreme chapter-wide scale on a narrow page.
            const float expected = webtoon_->pageWidth(rank);
            if (std::abs(savedWidth - expected) > 0.01f) {
                chooseReadingWidth(ReadingWidth::Pixels);
                webtoonWidth_ = savedWidth;
            }
            syncWebtoonGeometry();
        }
        webtoon_->restore(rank, mark->x, mark->y, mark->jumped != 0);
        return;
    }
    showBrowseFeedback(L"上次阅读的页面已更改或不可用。");
}

void App::scheduleProgress() {
    if (!prefs_.rememberReading || !history_ || !reading() || loading_ || resumeChapter_) return;
    progressSave_ = ProgressSave::Pending;
    SetTimer(window, progressTimer, 650, nullptr);
}

std::optional<ReadingMark> App::readingMark() const {
    const auto key = progressKey(inWebtoon());
    if (!key || !reading() || !progressSource_ || slideshow_ || image_.animationFrames > 1) return {};
    ReadingMark mark{*key};
    const auto order = activeArchive_ ? activeArchive_.sortOrder() : prefs_.folderOrder;
    mark.order = 2 * static_cast<std::uint64_t>(order.by) + order.descending;
    mark.autoExif = prefs_.autoExif;
    auto file = progressSource_;
    auto entry = activeArchive_;
    if (inWebtoon()) {
        if (!webtoon_->ready()) return {};
        const auto page = webtoon_->position(webtoon_->selected());
        if (!page) return {};
        entry = page->archive;
        if (!entry) {
            file = fileRevision(page->source.path);
            if (!file || page->source.fileBytes != file->bytes ||
                static_cast<std::uint64_t>(page->source.modified.time_since_epoch().count()) != file->modified) return {};
        }
        mark.x = page->x;
        mark.y = page->y;
        mark.jumped = page->jumped;
        mark.widthDip = std::min(1048576.0, static_cast<double>(webtoon_->width()) / dpi_);
    } else {
        if (view_.turns || view_.flipX || view_.flipY || fileRevision(current_) != file) return {};
        const auto size = canvasSize(), image = imageSize();
        const double scale = view_.scale(size, image);
        if (image.x <= 0 || image.y <= 0 || size.y <= 0 || view_.readingLimit(size, image) <= 0) return {};
        mark.x = std::clamp(0.5 - view_.pan.x / (image.x * scale), 0.0, 1.0);
        mark.y = std::clamp((view_.readingOffset(size, image) + size.y / 2) / (image.y * scale), 0.0, 1.0);
        mark.widthDip = std::min(1048576.0, scale * image.x / dpi_);
    }
    if (entry) {
        if (!archiveUnchanged(*entry.archive) || (entry.item().encrypted && !entry.password)) return {};
        mark.member = static_cast<std::uint64_t>(entry.item().position);
        mark.memberBytes = entry.item().size;
        mark.crc = entry.item().crc;
    }
    mark.volume = file->volume;
    mark.id = file->id;
    mark.bytes = file->bytes;
    mark.modified = file->modified;
    return mark;
}

void App::flushProgress(bool fromTimer) {
    KillTimer(window, progressTimer);
    const auto state = std::exchange(progressSave_, ProgressSave::Idle);
    if (state == ProgressSave::Idle || !history_ || !prefs_.rememberReading) return;
    const auto mark = readingMark();
    if (!mark) return;
    // A different window may have turned saving off after this one opened.
    if (!loadPreferences(configPath_).rememberReading) return;
    const auto result = saveProgress(configPath_, *history_, *mark);
    if (shuttingDown_ || result == ReadingWrite::Saved || result == ReadingWrite::Stale) return;
    // Retry one autosave through the normal revision checks. Never carry a mark
    // across a document change or wait for a reader on the UI thread.
    if (result == ReadingWrite::Busy && fromTimer && state == ProgressSave::Pending &&
        SetTimer(window, progressTimer, 250, nullptr)) {
        progressSave_ = ProgressSave::Retry;
        return;
    }
    showBrowseFeedback(L"未能保存阅读进度，请检查写入权限。");
}

void App::clearProgress(Command action) {
    const bool all = action == ClearReadingProgress;
    const bool chapter = action == ForgetChapter;
    const auto key = all ? std::nullopt : progressKey(chapter);
    if (!all && !key) return;
    const auto question = all ? L"清空所有阅读进度？" :
                          chapter ? L"删除本章的阅读进度？" : L"删除本图的阅读进度？";
    const auto epoch = progressEpoch_;
    if (!confirmRemoval(window, darkMode_, highContrast_, tr(L"阅读进度"), tr(question),
                        tr(all ? L"清空" : L"删除")) ||
        shuttingDown_ || epoch != progressEpoch_) return;
    if (!eraseProgress(configPath_, key)) {
        warn(L"未能删除阅读进度，请检查写入权限。");
        return;
    }
    if (all || chapter == inWebtoon()) {
        KillTimer(window, progressTimer);
        progressSave_ = ProgressSave::Idle;
        resumeChapter_.reset();
    }
    if (prefs_.rememberReading) history_ = readProgress(configPath_);
    showBrowseFeedback(L"已删除阅读进度。");
}

} // namespace ippview::viewer
