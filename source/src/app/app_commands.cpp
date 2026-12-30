#include "app.h"
#include "localization.h"
#include "input_rules.h"
#include "windows_compat.h"
#include "menu_diagnostics.h"
#include "file_associations.h"
#include "image_format.h"
#include "vision_dialogs.h"
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <windowsx.h>

namespace ippview::viewer {

std::optional<size_t> App::matchingRawJpegIndex() const {
    if (activeArchive_ || inWebtoon() || folder_.empty() || loading_ || selectingFolder_ || archiveScanning_ ||
        files_.size() < 2 || index_ >= files_.size() || !samePath(files_[index_], current_)) return {};
    const auto extension = current_.extension();
    const bool raw = isRawPath(current_);
    if (!raw && !sameImageExtension(L".jpg", extension.native())) return {};

    // Compare the directory and stem together, without allocating a path per entry.
    const auto length = current_.native().size() - extension.native().size();
    const auto prefix = static_cast<int>(length);
    std::optional<size_t> match;
    for (size_t i = 0; i < files_.size(); ++i) {
        const auto& path = files_[i].native();
        if (i == index_ || path.size() <= length || path[length] != L'.' ||
            path.find(L'.', length + 1) != std::wstring::npos ||
            CompareStringOrdinal(path.c_str(), prefix, current_.c_str(), prefix, TRUE) != CSTR_EQUAL) continue;
        const bool candidateRaw = isRawPath(files_[i]);
        if (!candidateRaw && !sameImageExtension(L".jpg", files_[i].extension().native())) continue;
        // Require one of each so switching twice always returns to the same file.
        if (candidateRaw == raw || match) return {};
        match = i;
    }
    return match;
}

bool App::checked(Command id) const {
    const auto mode = compareActive() && compare_.activeA() ? compare_.reference.mode : view_.mode;
    switch (id) {
    case CompareSplit: return compare_.split;
    case CompareSync: return compare_.bitmap && compare_.linked;
    case TogglePick: return currentPicked();
    case PickedOnly: return picks_.filtered;
    case InspectPixel: return pixelTip_ != nullptr;
    case Fit: return inWebtoon() ? !webtoonWidth_ && view_.readingWidth == ReadingWidth::Fit :
                                      mode == ZoomMode::Fit;
    case Actual: return inWebtoon() ? webtoon_->width() == activeWebtoonPageWidth() : mode == ZoomMode::Actual;
    case FitWidth: return !inWebtoon() && mode == ZoomMode::Width;
    case LongImageReading: case WebtoonReading: return readingChecked(id, reading(), inWebtoon());
    case ToggleDefaultWebtoon: return prefs_.defaultWebtoon;
    case ReadingLock: return readingLocked_;
    case RememberReading: return prefs_.rememberReading;
    case ArchiveEncodingAuto: return archiveCodePage_ == 0;
    case ArchiveEncoding437: return archiveCodePage_ == 437;
    case ArchiveEncoding936: return archiveCodePage_ == 936;
    case ArchiveEncoding932: return archiveCodePage_ == 932;
    case Fullscreen: return fullscreen_;
    case SlideShow: return slideshow_;
    case Borderless: return borderless_;
    case Pin: return prefs_.pinned;
    case ToggleThumbnails: return thumbnailStripVisible();
    case ShowOverview: return prefs_.navigator != NavigatorMode::Off;
    case RawEmbedded: case RawFull: return rawChecked(id, prefs_.rawFull);
    default: return false;
    }
}

void App::appendCommandItem(HMENU parent, Command id, const wchar_t* translated, bool enabled, bool marked) const {
    const auto item = commandItem(id, translated, primaryShortcutLabel(prefs_.shortcuts, id), enabled, marked,
                                  [&](Command action) { return commandAvailable(action); });
    AppendMenuW(parent, item.flags, id, item.text.c_str());
}

void App::menu(POINT point, bool quick) {
    if (activeContextMenu_ || menuLoop_) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    // Settings always follows the optional sections, even if every toggle is off.
    int sectionStart = 0;
    const auto separate = [&] {
        const int count = GetMenuItemCount(menu);
        if (count > sectionStart && AppendMenuW(menu, MF_SEPARATOR, 0, nullptr)) sectionStart = count + 1;
    };
    auto item = [&](HMENU parent, Command id, const wchar_t* label, bool enabled = true) {
        appendCommandItem(parent, id, label, enabled, checked(id));
    };
    auto group = [&](const wchar_t* label, bool enabled, auto fillGroup) {
        const HMENU child = CreatePopupMenu();
        if (!child) return;
        fillGroup(child);
        if (!AppendMenuW(menu, MF_POPUP | (enabled ? 0 : MF_GRAYED), reinterpret_cast<UINT_PTR>(child), label))
            DestroyMenu(child);
    };
    const auto pageItems = [&](HMENU target) {
        if (target != menu || prefs_.menuPageBack)
            item(target, PageBack, tr(L"上一页"), adjacentPage(PageBack, page_, image_.pages).has_value());
        if (target != menu || prefs_.menuPageNext)
            item(target, PageNext, tr(L"下一页"), adjacentPage(PageNext, page_, image_.pages).has_value());
    };
    const MenuGroups groups{quick, prefs_.menuCopy, prefs_.menuFiles, prefs_.menuOutput, prefs_.menuTransforms};
    const bool picture = hasImage(), file = hasSourceFile() && !inWebtoon();
    if (prefs_.menuOpen) item(menu, Open, tr(L"打开图片…"));
    if (quick && prefs_.menuWebtoonReading)
        item(menu, ToggleDefaultWebtoon, tr(L"条漫连续阅读"));
    else if (prefs_.menuWebtoonReading && !groups.showTransforms())
        item(menu, WebtoonReading, tr(L"条漫连续阅读"), inWebtoon() || canStartWebtoon());
    if (prefs_.menuPaste) item(menu, PastePicture, tr(L"从剪贴板打开"));
    if (prefs_.menuImageInfo) item(menu, ImageInfo, tr(L"图片信息"), picture || !error_.empty());
    if (!inWebtoon()) {
        if (prefs_.menuCompare) group(tr(L"对比图片"), picture || compare_.bitmap, [&](HMENU child) {
            item(child, ComparePin, tr(L"固定参考图 A"), picture);
            item(child, CompareSwitch, tr(L"切换 A / B"), bool(compare_.bitmap));
            item(child, CompareSplit, tr(L"并排对比"), bool(compare_.bitmap));
            item(child, CompareSync, tr(L"联动缩放和平移"), bool(compare_.bitmap));
            item(child, CompareClear, tr(L"解除对比"), bool(compare_.bitmap));
        });
        if (prefs_.menuPick) group(tr(L"挑图"), canPick() || !picks_.items.empty() || picks_.filtered, [&](HMENU child) {
            item(child, TogglePick, tr(L"标记这张图片"), canPick());
            item(child, PickedOnly, tr(L"仅看已选"), picks_.filtered || !picks_.items.empty());
            item(child, CopyPickedPaths, tr(L"复制已选路径"), !picks_.items.empty());
            item(child, ClearPicks, tr(L"清除全部标记"), !picks_.items.empty());
        });
    }
    if (prefs_.menuVision && picture && (!inWebtoon() || webtoon_->ready())) group(tr(L"识图"), true, [&](HMENU child) {
        if (!inWebtoon()) item(child, InspectPixel, tr(L"像素检查"));
        item(child, ScanQr, tr(qrResults_.empty() ? L"扫描二维码" : L"查看二维码结果"));
        item(child, RecognizeText, tr(L"识别图中文字"));
        AppendMenuW(child, MF_SEPARATOR, 0, nullptr);
        item(child, RecognizeRegion, tr(L"框选识字"));
    });
    if (!quick) {
        if (prefs_.menuEdit) item(menu, EditPicture, tr(L"编辑图片"), picture);
        if (prefs_.menuRaw && isRawPath(current_)) group(tr(L"RAW 显示方式"), true, [&](HMENU child) {
            item(child, RawEmbedded, tr(L"优先内嵌预览"));
            item(child, RawFull, tr(L"请求完整解码"));
        });
        separate();
        if (groups.showCopy()) group(tr(L"复制"), picture, [&](HMENU child) {
            item(child, CopyPicture, tr(L"复制图片"), picture);
            item(child, CopyOriginal, tr(L"复制原文件"), file);
            AppendMenuW(child, MF_SEPARATOR, 0, nullptr);
            item(child, CopyName, tr(L"复制文件名"), file);
            item(child, CopyFullPath, tr(L"复制完整路径"), file);
            item(child, CopyDirectory, tr(L"复制所在文件夹路径"), file);
            item(child, CopyResolution, tr(L"复制分辨率"), picture);
        });
        if (groups.showFiles()) group(tr(L"文件"), file || activeArchive_, [&](HMENU child) {
            item(child, RenamePicture, tr(L"重命名…"));
            item(child, SaveOriginal, tr(activeArchive_ ? L"提取原图…" : L"另存原文件…"),
                 !activeArchive_ || canExtractArchiveItem());
            item(child, FileLocation, tr(L"在资源管理器中定位"));
            item(child, OpenWith, tr(L"打开方式…"));
            AppendMenuW(child, MF_SEPARATOR, 0, nullptr);
            item(child, DeletePicture, tr(L"删除…"));
        });
        if (prefs_.menuArchiveUnlock && activeArchive_ &&
            (archiveNeedsPassword(archiveProblem_) || (activeArchive_.item().encrypted && !hasImage())))
            item(menu, ArchiveUnlock, tr(L"输入压缩包密码"));
        if (prefs_.menuArchiveEncoding && activeArchive_ && isZipArchive(current_)) group(tr(L"包内文件名编码"), true, [&](HMENU child) {
            item(child, ArchiveEncodingAuto, tr(L"自动"));
            item(child, ArchiveEncoding437, L"CP437");
            item(child, ArchiveEncoding936, L"GBK (CP936)");
            item(child, ArchiveEncoding932, L"Shift-JIS (CP932)");
        });
        if (groups.showOutput()) group(tr(L"输出"), picture, [&](HMENU child) {
            item(child, ExportPicture, tr(L"导出当前图像为 PNG…"));
            item(child, PrintPicture, tr(L"打印…"));
            item(child, DesktopPicture, tr(L"设为桌面壁纸"));
        });
        if (groups.showTransforms()) group(tr(L"查看与变换"), picture, [&](HMENU child) {
            item(child, Fit, tr(L"适应窗口"));
            item(child, Actual, tr(L"实际大小"));
            item(child, FitWidth, tr(L"适应宽度"));
            item(child, LongImageReading, tr(L"长图阅读"), !inWebtoon());
            item(child, WebtoonReading, tr(L"条漫连续阅读"), inWebtoon() || canStartWebtoon());
            if (reading()) {
                item(child, ReadingWidthMenu, tr(L"阅读宽度"), !readingLocked_);
                item(child, ReadingLock, tr(readingLocked_ ? L"解锁" : L"锁定"));
                item(child, ReadingExit, tr(inWebtoon() ? L"退出条漫连续阅读" : L"退出长图阅读"));
            }
            AppendMenuW(child, MF_SEPARATOR, 0, nullptr);
            item(child, RotateLeft, tr(L"向左旋转 90°"));
            item(child, RotateRight, tr(L"向右旋转 90°"));
            item(child, FlipHorizontal, tr(L"水平翻转"));
            item(child, FlipVertical, tr(L"垂直翻转"));
            if (image_.pages > 1) {
                AppendMenuW(child, MF_SEPARATOR, 0, nullptr);
                pageItems(child);
            }
        });
        if (prefs_.menuReadingProgress) group(tr(L"阅读进度"), true, [&](HMENU child) {
            item(child, RememberReading, tr(L"保存阅读进度"));
            AppendMenuW(child, MF_SEPARATOR, 0, nullptr);
            const auto saved = readProgress(configPath_);
            const bool hasMarks = saved && !saved->marks.empty();
            const auto image = hasMarks ? progressKey(false) : std::nullopt;
            const auto chapter = hasMarks ? progressKey(true) : std::nullopt;
            item(child, ForgetImage, tr(L"删除本图进度…"), !inWebtoon() && image && saved && saved->find(*image));
            item(child, ForgetChapter, tr(L"删除本章进度…"), chapter && saved && saved->find(*chapter));
            item(child, ClearReadingProgress, tr(L"清空所有进度…"), !saved || !saved->marks.empty());
        });
        if (prefs_.menuWindow) group(tr(L"窗口"), true, [&](HMENU child) {
            item(child, Pin, tr(L"窗口置顶"));
            item(child, Borderless, tr(L"无边框模式"));
            item(child, Fullscreen, tr(L"全屏模式"));
        });
        if (prefs_.menuNavigator) group(tr(L"导航器"), true, [&](HMENU child) {
            for (size_t i = 0; i < navigatorOptions.size(); ++i) {
                const auto& option = navigatorOptions[i];
                AppendMenuW(child, MF_STRING | (option.mode == prefs_.navigator ? MF_CHECKED : 0),
                            NavigatorChoice + i, tr(option.label));
            }
        });
    }
    separate();
    if (!quick && prefs_.menuThumbnails) item(menu, ToggleThumbnails, tr(L"目录缩略图带"), canShowThumbnailStrip());
    if (!quick && prefs_.menuMore) {
        const auto paired = matchingRawJpegIndex();
        if (prefs_.compressionEnabled || paired) group(tr(L"更多"), picture || paired, [&](HMENU child) {
            if (paired) item(child, SwitchRawJpeg, tr(isRawPath(current_) ? L"切换到同名 JPEG" : L"切换到同名 RAW"));
            if (prefs_.compressionEnabled) item(child, CompressPicture, tr(L"压缩图片…"));
        });
    }
    if (!picture && image_.pages > 1) pageItems(menu);
    if (prefs_.menuTheme) group(tr(L"主题"), true, [&](HMENU child) {
        for (size_t i = 0; i < themeLabels.size(); ++i)
            AppendMenuW(child, MF_STRING, ThemeChoice + i, tr(themeLabels[i]));
        CheckMenuRadioItem(child, ThemeChoice, ThemeChoice + static_cast<UINT>(themeLabels.size()) - 1,
                           ThemeChoice + static_cast<UINT>(prefs_.theme), MF_BYCOMMAND);
    });
    item(menu, Options, tr(L"设置"));
    if (prefs_.menuExit) {
        separate();
        item(menu, Exit, tr(L"退出"));
    }
    trackMenu(menu, point, quick && prefs_.windowLayout == WindowLayout::Original);
}

void App::trackMenu(HMENU menu, POINT point, bool alignRight) {
    std::optional<StyledContextMenu> style;
    const bool modern = prefs_.contextMenuStyle == ContextMenuStyle::Modern;
    UINT tracking = TPM_RETURNCMD | TPM_RIGHTBUTTON | (alignRight ? TPM_RIGHTALIGN : TPM_LEFTALIGN);
    if (menuDiagnosticsActive()) {
        MONITORINFO monitor{sizeof(monitor)};
        GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &monitor);
        menuDiagnostic("track begin root=%p items=%d style=%s dark=%d high_contrast=%d dpi=%u monitors=%d work=%ldx%ld",
                       static_cast<void*>(menu), GetMenuItemCount(menu), modern ? "modern" : "classic", darkMode_,
                       highContrast_, windowDpi(window), GetSystemMetrics(SM_CMONITORS),
                       monitor.rcWork.right - monitor.rcWork.left, monitor.rcWork.bottom - monitor.rcWork.top);
    }
    if (!highContrast_) {
        style.emplace(window, menu, modern, darkMode_, windowDpi(window));
        activeContextMenu_ = &*style;
        if (style->beginTracking()) tracking |= TPM_NOANIMATION;
    }
    const UINT choice = TrackPopupMenu(menu, tracking, point.x, point.y, 0, window, nullptr);
    menuDiagnostic("track end root=%p command=%u", static_cast<void*>(menu), choice);
    activeContextMenu_ = nullptr;
    DestroyMenu(menu);
    style.reset();
    if (choice) command(static_cast<Command>(choice));
}

void App::command(Command id) {
    if (!commandAvailable(id)) return;
    if (pixelTip_ && id != InspectPixel && id != ZoomIn && id != ZoomOut && id != Actual && id != Fit)
        endInspector();
    if (compare_.bitmap) {
        switch (id) {
        case RotateLeft: case RotateRight: case FlipHorizontal: case FlipVertical: case EditPicture:
        case RenamePicture: case DeletePicture: case LongImageReading: case WebtoonReading: case SlideShow:
        case PastePicture: case InspectPixel: case PlayLivePhoto: case ToggleHdr: case RecognizeRegion:
        case RecognizeText: case ScanQr: case RawEmbedded: case RawFull: endCompare(); break;
        default: break;
        }
    }
    if (id == SwitchRawJpeg) {
        if (const auto paired = matchingRawJpegIndex()) openCollectionIndex(*paired);
        return;
    }
    if (visionCropStart_) cancelVisionCrop();
    if (id == BottomOverflow || id == AlbumOverflow) {
        const HWND button = id == BottomOverflow ? overflowBottom_ : overflowAlbum_;
        RECT anchor{};
        if (activeContextMenu_ || !IsWindowVisible(button) || !GetWindowRect(button, &anchor)) return;
        const auto options = CreatePopupMenu();
        if (!options) return;
        const auto append = [&](Command action, const wchar_t* name) {
            appendCommandItem(options, action, tr(name), pictureSource().galleryEnabled(action), false);
        };
        if (id == BottomOverflow) {
            append(RotateLeft, L"向左旋转");
            append(RotateRight, L"向右旋转");
        } else {
            append(DeletePicture, L"删除图片");
            append(PrintPicture, L"打印图片");
            append(SharePicture, L"分享");
        }
        trackMenu(options, {anchor.left, id == BottomOverflow ? anchor.top : anchor.bottom}, false);
        return;
    }
    if (const auto index = choiceIndex<navigatorOptions.size()>(id, NavigatorChoice)) {
        prefs_.navigator = navigatorOptions[*index].mode;
        applySettings();
        return;
    }
    if (const auto index = choiceIndex<themeLabels.size()>(id, ThemeChoice)) {
        prefs_.theme = static_cast<Theme>(*index);
        applySettings();
        return;
    }
    const Point size = canvasSize();
    switch (id) {
    case ComparePin: case CompareSwitch: case CompareSplit: case CompareSync: case CompareClear:
        compareCommand(id);
        break;
    case TogglePick: togglePick(); break;
    case PickedOnly: togglePickedOnly(); break;
    case ClearPicks: clearPicks(); break;
    case CopyPickedPaths: copyPickedPaths(); break;
    case InspectPixel: toggleInspector(); break;
    case Open: choose(); break;
    case CompressPicture: compressPicture(); break;
    case ScanQr: startVision(false, true); break;
    case RecognizeText:
        cancelVisionCrop();
        if (visionOcrPending_ || !ocrWords_.empty()) endVisionSelection();
        else startVision(true, true);
        break;
    case RecognizeRegion: beginVisionCrop(); break;
    case PlayLivePhoto: playLivePhoto(); break;
    case ToggleHdr:
        if (showHdrSwitch() && !compareSdr_ && canOutputHdr()) setHdrRequested(!hdrRequested_);
        break;
    case FolderSortMenu: openFolderSort(); break;
    case FolderSortExplorer: case FolderSortName: case FolderSortModified:
    case FolderSortCreated: case FolderSortSize: case FolderSortType:
    case FolderSortAscending: case FolderSortDescending: {
        if (!canSortFolder()) break;
        auto order = activeArchive_ ? activeArchive_.sortOrder() : prefs_.folderOrder;
        if (id <= FolderSortType) order.by = static_cast<FolderSort>(id - FolderSortExplorer);
        else if (order.by != FolderSort::Explorer) order.descending = id == FolderSortDescending;
        else break;
        if (activeArchive_) {
            if (!archiveSortSupported(order.by) || order == activeArchive_.sortOrder()) break;
            if (!activeArchive_.sortBy(order)) {
                warn(L"可用内存不足，无法排序。");
                break;
            }
            if (picks_.filtered) refreshPickedView();
            else index_ = activeArchive_.rank();
            reorderWebtoon();
            cancelQueuedBrowse();
            cancelPreload();
            thumbnailStrip_->reset();
            syncButtons();
            schedulePreload();
        } else if (order == prefs_.folderOrder) {
            if (id <= FolderSortType) rescanFolderOrder(order.by == FolderSort::Explorer);
        } else {
            prefs_.folderOrder = order;
            applySettings();
        }
        break;
    }
    case Previous: navigate(-1); break;
    case Next: navigate(1); break;
    case FirstPicture:
    case LastPicture:
        if (inWebtoon()) scrollReading(id == FirstPicture ? -readingLimit() : readingLimit(), false);
        else if (collectionSize() && (id == FirstPicture ? index_ != 0 : index_ + 1 < collectionSize()))
            openCollectionIndex(id == FirstPicture ? 0 : collectionSize() - 1);
        break;
    case ZoomOut: zoom(0.8f, {size.x / 2, size.y / 2}); break;
    case ZoomIn: zoom(1.25f, {size.x / 2, size.y / 2}); break;
    case Fit: setMode(ZoomMode::Fit); break;
    case Actual: setMode(ZoomMode::Actual); break;
    case FitWidth: setMode(ZoomMode::Width); break;
    case RememberReading:
        prefs_.rememberReading = !prefs_.rememberReading;
        if (!applySettings()) warn(L"未能保存设置，请检查写入权限。");
        break;
    case ForgetImage: case ForgetChapter: case ClearReadingProgress:
        clearProgress(id);
        break;
    case ToggleDefaultWebtoon:
        // The caption menu controls future opens too. Esc and the context menu only affect this chapter.
        prefs_.defaultWebtoon = !prefs_.defaultWebtoon;
        if (!applySettings()) warn(L"未能保存设置，请检查写入权限。");
        if (!prefs_.defaultWebtoon) {
            if (inWebtoon()) leaveWebtoon(true);
        } else if (!inWebtoon() && !picks_.filtered && (scanning_ || collectionSize() > 1) && canStartWebtoon()) {
            if (compare_.bitmap) endCompare();
            beginWebtoon(true);
        }
        break;
    case WebtoonReading:
        if (inWebtoon()) leaveWebtoon(true);
        else if (canStartWebtoon()) beginWebtoon();
        break;
    case LongImageReading:
        if (inWebtoon()) {
            leaveWebtoon(true);
        } else if (hasImage()) {
            if (reading()) endReading();
            else beginReading(imageSize());
            SetFocus(canvasWindow());
            refresh();
        }
        break;
    case ReadingWidthMenu: openReadingWidths(); break;
    case ReadingComfortable: setReadingWidth(ReadingWidth::Comfortable); break;
    case ReadingWide: setReadingWidth(ReadingWidth::Wide); break;
    case ReadingFit: setReadingWidth(ReadingWidth::Fit); break;
    case ReadingActual: setReadingWidth(ReadingWidth::Actual); break;
    case ReadingPercent: setReadingWidth(ReadingWidth::Percent); break;
    case ReadingPixels: setReadingWidth(ReadingWidth::Pixels); break;
    case ReadingWindowPercent: setReadingWidth(ReadingWidth::WindowPercent); break;
    case ReadingSaveDefault: saveReadingWidth(); break;
    case ReadingRestoreDefault: setReadingWidth(prefs_.readingWidth); break;
    case ReadingLock:
        if (reading() && hasImage()) {
            if (inWebtoon() && !readingLocked_) webtoonWidth_ = webtoon_->layoutWidth();
            if (!inWebtoon() && !readingLocked_) view_.readingScale = view_.scale(size, imageSize());
            readingLocked_ = !readingLocked_;
            layoutReadingHint();
            SetFocus(canvasWindow());
            refresh();
        }
        break;
    case ReadingExit:
        if (reading()) command(LongImageReading);
        break;
    case RotateLeft:
    case RotateRight:
        if (pictureSource().canTransform(readingLocked_)) {
            stopReadingScroll();
            const float scale = view_.scale(size, imageSize());
            view_.rotate(size, imageSize(), id == RotateRight ? 1 : -1);
            if (borderless_) fitBorderlessFrame(scale);
            refresh();
            scheduleRotateSave();
        }
        break;
    case FlipHorizontal:
    case FlipVertical:
        if (pictureSource().canTransform(readingLocked_)) {
            stopReadingScroll();
            if (id == FlipHorizontal) {
                view_.flipX = !view_.flipX;
                view_.pan.x = -view_.pan.x;
            } else {
                view_.flipY = !view_.flipY;
                view_.pan.y = -view_.pan.y;
                if (reading()) view_.scrollReading(size, imageSize(),
                    view_.readingLimit(size, imageSize()) - view_.readingOffset(size, imageSize()));
            }
            refresh();
        }
        break;
    case ImageInfo: info(); break;
    case SlideShow: setSlideshow(!slideshow_); break;
    case SharePicture: {
        RECT anchor{};
        HWND source = GetDlgItem(window, SharePicture);
        if (!IsWindowVisible(source)) source = overflowAlbum_;
        if (!hasImage() || activeContextMenu_ || !GetWindowRect(source, &anchor)) break;
        if (const HMENU choices = CreatePopupMenu()) {
            if (hasSourceFile()) {
                AppendMenuW(choices, MF_STRING, ShareWithWindows, tr(L"Windows 分享…"));
                AppendMenuW(choices, MF_STRING, CopyOriginal, tr(L"复制原文件"));
            }
            AppendMenuW(choices, MF_STRING, CopyPicture, tr(L"复制图片"));
            trackMenu(choices, {anchor.left, anchor.bottom});
        }
        break;
    }
    case ShareWithWindows:
        if (hasSourceFile() && !fileSharing_.show(window, current_))
            MessageBoxW(window, tr(L"暂时无法打开 Windows 分享面板。"), tr(viewerTitle), MB_OK | MB_ICONINFORMATION);
        break;
    case RawEmbedded: case RawFull:
        if (isRawPath(current_)) {
            prefs_.rawFull = id == RawFull;
            applySettings();
        }
        break;
    case Options: openSettings(updates_.hasBadge() && prefs_.autoUpdateCheck); break;
    case CaptionMore: {
        RECT button{};
        if (IsWindowVisible(captionMore_) && GetWindowRect(captionMore_, &button))
            menu({prefs_.windowLayout == WindowLayout::Gallery ? button.left : button.right, button.bottom}, true);
        break;
    }
    case Fullscreen: toggleFullscreen(); break;
    case Borderless: toggleBorderless(); break;
    case Exit: SendMessageW(window, WM_CLOSE, 0, 0); break;
    case CaptionMinimize: SendMessageW(window, WM_SYSCOMMAND, SC_MINIMIZE, 0); break;
    case CaptionMaximize: SendMessageW(window, WM_SYSCOMMAND, IsZoomed(window) ? SC_RESTORE : SC_MAXIMIZE, 0); break;
    case Pin: prefs_.pinned = !prefs_.pinned; applySettings(); break;
    case ToggleThumbnails:
        if (canShowThumbnailStrip()) {
            prefs_.showThumbnails = !prefs_.showThumbnails;
            applySettings();
        }
        break;
    case ShowOverview:
        prefs_.navigator = prefs_.navigator == NavigatorMode::Off ? NavigatorMode::Embedded : NavigatorMode::Off;
        applySettings();
        break;
    case FileLocation: {
        if (!hasSourceFile() && !activeArchive_ && (current_.empty() || error_.empty())) break;
        PIDLIST_ABSOLUTE path = ILCreateFromPathW(current_.c_str());
        if (path) {
            SHOpenFolderAndSelectItems(path, 0, nullptr, 0);
            ILFree(path);
        }
        break;
    }
    case SaveOriginal: save(); break;
    case CopyOriginal: copy(); break;
    case PastePicture: paste(); break;
    case CopyPicture: case ExportPicture: case PrintPicture: case DesktopPicture: outputPicture(id); break;
    case EditPicture: editPicture(); break;
    case CopyName: case CopyFullPath: case CopyDirectory: case CopyResolution: {
        if (id == CopyResolution ? !hasImage() : !hasSourceFile()) break;
        std::wstring text;
        switch (id) {
        case CopyName: text = current_.filename().native(); break;
        case CopyFullPath: text = current_.native(); break;
        case CopyDirectory: text = current_.parent_path().native(); break;
        case CopyResolution: text = std::to_wstring(image_.width) + L" × " + std::to_wstring(image_.height); break;
        default: break;
        }
        if (!copyText(window, text)) warn(L"无法写入剪贴板。");
        break;
    }
    case RenamePicture: renamePicture(); break;
    case DeletePicture: removePicture(); break;
    case OpenWith: {
        if (!hasSourceFile()) break;
        const auto path = current_;
        // Explorer's verb lets Windows offer both a persistent choice and a one-time open.
        SHELLEXECUTEINFOW request{sizeof(request)};
        request.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        request.hwnd = window;
        request.lpVerb = L"openas";
        request.lpFile = path.c_str();
        request.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&request)) break;
        const DWORD error = GetLastError();
        if (error == ERROR_CANCELLED) break;
        if (error == ERROR_NO_ASSOCIATION || error == ERROR_NOT_SUPPORTED) {
            // Some shells lack the verb. Keep the single-use picker available there.
            const OPENASINFO info{path.c_str(), nullptr, OAIF_EXEC};
            const HRESULT result = SHOpenWithDialog(window, &info);
            if (SUCCEEDED(result) || result == HRESULT_FROM_WIN32(ERROR_CANCELLED) || result == E_ABORT) break;
            reportFileError(tr(L"无法打开 Windows 的应用选择窗口。"), static_cast<DWORD>(result));
        } else {
            reportFileError(tr(L"无法打开 Windows 的应用选择窗口。"), error);
        }
        break;
    }
    case PageBack: case PageNext:
        if (const auto target = adjacentPage(id, page_, image_.pages)) open(current_, {.buildFolder = false, .page = *target});
        break;
    case ArchiveUnlock: promptCurrentArchive(true); break;
    case ArchiveEncodingAuto: case ArchiveEncoding437: case ArchiveEncoding936: case ArchiveEncoding932:
        if (activeArchive_) {
            constexpr std::array pages{0u, 437u, 936u, 932u};
            const auto encoding = pages[id - ArchiveEncodingAuto];
            if (encoding != archiveCodePage_)
                requestArchive(current_, encoding, activeArchive_.item().position, activeArchive_.password);
        }
        break;
    default: break;
    }
}

void App::setHdrRequested(bool enabled) {
    hdrRequested_ = enabled;
    hideReadingTooltip();
    if (image_.gainMapPending) {
        if (enabled) requestGainMap();
        else cancelQuickImage();
    } else {
        clearDetail();
        refresh();
    }
    layoutReadingHint();
}

void App::compareSdr(UINT key) {
    if (compareSdr_ == key || (key && (loading_ || !hasImage() || !renderer_->usingHdrOutput()))) return;
    compareSdr_ = key;
    invalidateCanvas();
    invalidateBar();
}

bool App::key(const MSG& message) {
    if (message.hwnd == zoomInput_) return false;
    const auto notice = updateBubble_.handle();
    if (notice && IsChild(notice, message.hwnd)) {
        if (message.wParam == VK_ESCAPE || message.wParam == VK_RETURN) {
            SendMessageW(message.hwnd, message.message, message.wParam, message.lParam);
            return true;
        }
        return false;
    }
    if (message.hwnd != window && !IsChild(window, message.hwnd) &&
        message.hwnd != outsideTitle_ && !IsChild(outsideTitle_, message.hwnd) &&
        (!readingPopup_ || (message.hwnd != readingPopup_ && !IsChild(readingPopup_, message.hwnd))) &&
        !ocrPane_.owns(message.hwnd)) return false;
    const auto key = message.wParam;
    if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) return false;
    const auto chord = readKeyChord(key);
    const bool repeated = (message.lParam & (1ll << 30)) != 0;
    const KeyTarget target{ocrPane_.isText(message.hwnd), !ocrWords_.empty(), visionAnchor_.has_value(),
                           visionCropStart_.has_value(), message.hwnd == zoomSlider_,
                           message.hwnd == canvas || message.hwnd == window || message.hwnd == liveVideo_};
    const auto route = routeKey(key, chord.modifiers, target,
        [&] { return animationBar_ && animationBar_->sliderFocused(); }, [&] { return reading() && hasImage(); });
    switch (route) {
    case KeyRoute::Control: return false;
    case KeyRoute::Consume: return true;
    case KeyRoute::SelectText:
        SendMessageW(message.hwnd, EM_SETSEL, 0, -1);
        return true;
    case KeyRoute::SelectWords:
        visionAnchor_ = 0;
        visionEnd_ = ocrWords_.size() - 1;
        invalidateCanvas();
        return true;
    case KeyRoute::CopyWords:
        copyText(window, selectedVisionText());
        return true;
    case KeyRoute::Tab:
        showOverlayToolbar();
        return focusReadingTool((chord.modifiers & Shift) != 0);
    case KeyRoute::Escape: {
        if (pixelTip_) { endInspector(); return true; }
        if (compare_.bitmap) { endCompare(); return true; }
        if (liveVideo_) {
            SendMessageW(liveVideo_, WM_KEYDOWN, VK_ESCAPE, message.lParam);
            return true;
        }
        const auto action = escapeAction(repeated, [&] { return cancelVisionCrop(); },
                                        [&] { return endVisionSelection(); }, [&] {
            return EscapeState{
                readingExpanded_ && readingKeyboardFocus_ && GetFocus() == readingKeyboardFocus_,
                slideshow_, inWebtoon(), borderless_, fullscreen_, reading(),
                readingTipOwner_ || (readingHint_ && (readingExpanded_ || readingReminderUntil_)),
                beforeWidth_.has_value()};
        });
        switch (action) {
        case EscapeAction::Consume: break;
        case EscapeAction::HideTools: suppressReadingReveal(); break;
        case EscapeAction::StopSlides: setSlideshow(false); break;
        case EscapeAction::LeaveWebtoon: leaveWebtoon(true); break;
        case EscapeAction::Borderless: toggleBorderless(); break;
        case EscapeAction::Fullscreen: toggleFullscreen(); break;
        case EscapeAction::EndReading:
            if (hasImage()) command(LongImageReading);
            else {
                endReading();
                readingCheckPending_ = carryReading_ = false;
                refresh();
            }
            break;
        case EscapeAction::RestoreWidth: setMode(ZoomMode::Width); break;
        case EscapeAction::Close: SendMessageW(window, WM_CLOSE, 0, 0); break;
        }
        return true;
    }
    case KeyRoute::Scroll: {
        const double page = canvasSize().y * 0.85;
        switch (key) {
        case VK_UP: scrollReading(-dip(80), true); break;
        case VK_DOWN: scrollReading(dip(80), true); break;
        case VK_PRIOR: scrollReading(-page, true); break;
        case VK_NEXT: scrollReading(page, true); break;
        case VK_HOME: scrollReading(-readingLimit(), false); break;
        case VK_END: scrollReading(readingLimit(), false); break;
        }
        return true;
    }
    case KeyRoute::Shortcut:
        return dispatchShortcut(prefs_.shortcuts, chord, repeated, [&](Command id) {
            if (id == CompareSdr) compareSdr(chord.key);
            else command(id);
        });
    }
    return false;
}

} // namespace ippview::viewer
