#include "app.h"
#include "localization.h"
#include "ui_font.h"
#include "windows_compat.h"
#include "menu_diagnostics.h"
#include <windowsx.h>
#include <commctrl.h>
#include <dxgi1_6.h>
#include <dwmapi.h>
#include <wrl/client.h>

namespace ippview::viewer {

namespace {
bool systemDark() {
    DWORD value = 1;
    DWORD bytes = sizeof(value);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &bytes);
    return value == 0;
}

DisplayColor monitorColor(const wchar_t* display, HMONITOR monitor) {
    DisplayColor color;
    if (windows10BaselineForced()) return color;
    UINT pathCount{}, modeCount{};
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS ||
        !pathCount || pathCount > 256 || modeCount > 1024) return color;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) !=
        ERROR_SUCCESS) return color;
    for (const auto& path : std::span(paths).first(pathCount)) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), path.sourceInfo.adapterId,
                         path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS || _wcsicmp(display, source.viewGdiDeviceName)) continue;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 state{};
        state.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof(state), path.targetInfo.adapterId,
                        path.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&state.header) == ERROR_SUCCESS) {
            color.advanced = state.advancedColorActive != 0;
            color.hdr = color.advanced && state.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
        } else {
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO legacy{};
            legacy.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(legacy), path.targetInfo.adapterId,
                             path.targetInfo.id};
            if (DisplayConfigGetDeviceInfo(&legacy.header) == ERROR_SUCCESS) color.advanced = legacy.advancedColorEnabled != 0;
        }
        if (!color.advanced) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
        white.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(white), path.targetInfo.adapterId,
                        path.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS && white.SDRWhiteLevel)
            color.sdrWhite = std::clamp(static_cast<float>(white.SDRWhiteLevel) * 0.08f, 80.0f, 500.0f);
        break;
    }
    if (!color.advanced) return color;
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return color;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf())); ++i) {
        ComPtr<IDXGIOutput> output;
        for (UINT j = 0; SUCCEEDED(adapter->EnumOutputs(j, output.ReleaseAndGetAddressOf())); ++j) {
            ComPtr<IDXGIOutput6> advanced;
            DXGI_OUTPUT_DESC1 info{};
            if (FAILED(output.As(&advanced)) || FAILED(advanced->GetDesc1(&info)) || info.Monitor != monitor) continue;
            color.hdr |= info.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            if (color.hdr && info.MaxLuminance >= 80 && info.MaxLuminance <= 10000) color.peakNits = info.MaxLuminance;
            return color;
        }
    }
    return color;
}

fs::path monitorProfile(const wchar_t* display) {
    const HDC dc = CreateDCW(L"DISPLAY", display, nullptr, nullptr);
    if (!dc) return {};
    DWORD count{};
    GetICMProfileW(dc, &count, nullptr);
    std::wstring path(count > 0 && count <= 32768 ? count : 0, L'\0');
    const bool found = !path.empty() && GetICMProfileW(dc, &count, path.data());
    DeleteDC(dc);
    if (!found) return {};
    path.resize(wcsnlen_s(path.c_str(), path.size()));
    std::error_code error;
    const auto bytes = fs::file_size(path, error);
    if (error || !bytes || bytes > 4 * 1024 * 1024) return {};
    return path;
}
} // namespace

void App::updateTheme() {
    const bool previousContrast = highContrast_;
    HIGHCONTRASTW state{sizeof(HIGHCONTRASTW)};
    highContrast_ = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(state), &state, 0) &&
                    (state.dwFlags & HCF_HIGHCONTRASTON);
    const BOOL isDark = prefs_.theme == Theme::Dark || (prefs_.theme == Theme::System && systemDark());
    darkMode_ = isDark != FALSE;
    colors_ = isDark ? dark : light;
    if (highContrast_) {
        colors_ = {chromePalette(darkMode_, true),
                   {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_HIGHLIGHT)},
                   GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_WINDOWTEXT)};
    }
    canvasInk_ = colors_.text;
    canvasHint_ = colors_.subtle;
    if (prefs_.canvasColor && !highContrast_) {
        colors_.canvas = *prefs_.canvasColor;
        const auto linear = [](BYTE value) {
            const double s = value / 255.0;
            return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
        };
        const double luminance = 0.2126 * linear(GetRValue(colors_.canvas)) +
                                 0.7152 * linear(GetGValue(colors_.canvas)) + 0.0722 * linear(GetBValue(colors_.canvas));
        canvasInk_ = canvasHint_ = luminance < 0.179 ? RGB(255, 255, 255) : RGB(0, 0, 0);
        colors_.prompt = colors_.promptHint = canvasInk_;
    }
    if (liveVideo_) setLiveClipBackground(liveVideo_, colors_.canvas);
    if (!usesLegacyWindowChrome()) {
        DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &isDark, sizeof(isDark));
        const COLORREF caption = highContrast_ ? DWMWA_COLOR_DEFAULT : colors_.chrome;
        const COLORREF captionText = highContrast_ ? DWMWA_COLOR_DEFAULT : colors_.text;
        DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
        DwmSetWindowAttribute(window, DWMWA_TEXT_COLOR, &captionText, sizeof(captionText));
    }
    InvalidateRect(window, nullptr, FALSE);
    InvalidateRect(captionPin_, nullptr, FALSE);
    InvalidateRect(captionMore_, nullptr, FALSE);
    for (auto button : galleryButtons_) if (button) InvalidateRect(button, nullptr, FALSE);
    for (const auto button : captionButtons_) if (button) InvalidateRect(button, nullptr, FALSE);
    updateFrameCorners();
    // The two drag bars use per-pixel alpha. A binary HWND region would clip off the antialiased edge.
    setChromeWindowCorners(outsideTitle_, false, CornerTarget::BorderlessTitle);
    setChromeWindowCorners(insideTitle_, false, CornerTarget::BorderlessTitle);
    setChromeWindowCorners(bottomGrip_, false, CornerTarget::ReadingTools);
    setChromeWindowCorners(borderlessScroll_, true, CornerTarget::ReadingTools);
    SetLayeredWindowAttributes(borderlessScroll_, 0, highContrast_ ? 255 : 218, LWA_ALPHA);
    InvalidateRect(borderlessScroll_, nullptr, FALSE);
    setChromeWindowCorners(tooltips_, true, CornerTarget::Tooltips);
    if (navigator_) navigator_->refreshCorners();
    updateBorderlessTitle(true);
    if (settings_) settings_->update(darkMode_, highContrast_);
    if (updateBubble_.handle()) layoutUpdateBubble();
    placeOcrPane();
    editor_.update(darkMode_, highContrast_);
    if (animationBar_) animationBar_->theme(darkMode_, highContrast_);
    if (thumbnailStrip_) thumbnailStrip_->theme({colors_.chrome, colors_.border, colors_.text,
                                                 colors_.subtle, colors_.selected}, highContrast_);
    if (previousContrast != highContrast_) {
        if (usesLegacyWindowChrome())
            SetWindowPos(window, nullptr, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
    }
    else refresh();
}

void App::updateShortcutLabels() {
    for (size_t i = 0; i < toolbar.size(); ++i) {
        auto& label = toolLabels_[i];
        const auto key = primaryShortcutLabel(prefs_.shortcuts, toolbar[i].command);
        label = toolbar[i].command == SlideShow && slideshow_ ? tr(L"停止幻灯片") : tr(toolbar[i].name);
        if (!key.empty()) label += L" (" + key + L")";
        SetWindowTextW(buttons_[i], label.c_str());
        TOOLINFOW tip{sizeof(TOOLINFOW)};
        tip.uFlags = TTF_IDISHWND;
        tip.hwnd = bar_;
        tip.uId = reinterpret_cast<UINT_PTR>(buttons_[i]);
        tip.lpszText = label.data();
        SendMessageW(tooltips_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tip));
    }
    const auto captionLabel = [&](HWND button, const wchar_t* label) {
        const auto* localized = tr(label);
        SetWindowTextW(button, localized);
        TOOLINFOW tip{sizeof(TOOLINFOW)};
        tip.uFlags = TTF_IDISHWND;
        tip.hwnd = window;
        tip.uId = reinterpret_cast<UINT_PTR>(button);
        tip.lpszText = const_cast<LPWSTR>(localized);
        SendMessageW(tooltips_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tip));
    };
    captionLabel(captionPin_, L"窗口置顶");
    captionLabel(captionMore_, L"更多");
    for (size_t i = 0; i < galleryButtons_.size(); ++i) captionLabel(galleryButtons_[i], galleryCaption[i].name);
    for (size_t i = 0; i < captionButtons_.size(); ++i)
        SetWindowTextW(captionButtons_[i], i == 1 && IsZoomed(window) ? tr(L"还原窗口") : tr(captionNames[i]));
    SetWindowTextW(zoomSlider_, tr(L"缩放滑条"));
    layoutCanvasActions();
    invalidateCanvas();
}

void App::updateDisplayProfile(bool force) {
    if (!renderer_) return;
    const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    if (!force && monitor == displayMonitor_) return;
    if (smoke_.hold && displayMonitor_ != monitor) {
        smokeDisplayChange_ = Clock::now();
        smokeDisplayFrameMs_ = -1;
    }
    compareSdr(0);
    displayMonitor_ = monitor;
    const bool hadLinear = renderer_->needsLinearPixels();
    const auto previousColor = renderer_->displayColor();
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    const bool found = GetMonitorInfoW(monitor, &info) != FALSE;
    const auto color = found ? monitorColor(info.szDevice, monitor) : DisplayColor{};
    const auto profile = found && prefs_.displayIcc && !color.advanced ? monitorProfile(info.szDevice) : fs::path{};
    renderer_->setDisplayColor(color);
    if (color != previousColor && hasImage()) layoutReadingHint();
    systemDisplayColor_ = color.advanced;
    if (profile != displayProfile_) {
        displayProfile_ = profile;
        renderer_->setDisplayProfile(profile);
        if (cachedPngSource_ && renderer_->hasDisplayProfile()) hideFirstFrame();
    }
    if (!inWebtoon() && !current_.empty() && ((!hadLinear && renderer_->needsLinearPixels()) ||
                              (color != previousColor && renderer_->imageDependsOnDisplay()) ||
                              (color.hdr && !previousColor.hdr && hdrRequested_ && image_.gainMapPending)))
        PostMessageW(window, refreshColorPreview, 0, 0);
    invalidateCanvas();
}

bool App::canvasChecker() const {
    return !highContrast_ && (borderless_ ? prefs_.borderlessBackground == BorderlessBackground::Checker
                                          : prefs_.canvasChecker);
}

void App::syncCanvasComposition() {
    if (!renderer_) return;
    const bool desired = borderless_ && prefs_.borderlessBackground == BorderlessBackground::Transparent &&
                         !highContrast_ && hasImage() && renderer_->canUseLayeredCanvas();
    if (desired == renderer_->transparent()) return;
    const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    const auto next = desired ? style | WS_EX_LAYERED : style & ~WS_EX_LAYERED;
    SetLastError(ERROR_SUCCESS);
    if (!SetWindowLongPtrW(window, GWL_EXSTYLE, next) && GetLastError() != ERROR_SUCCESS) return;
    if (!renderer_->setLayeredWindow(desired ? window : nullptr)) {
        SetWindowLongPtrW(window, GWL_EXSTYLE, style);
        return;
    }
    // The hidden swap-chain child must not obscure the per-pixel alpha of its parent.
    const bool restoreFocus = GetFocus() == (desired ? canvas : window);
    ShowWindow(canvas, desired ? SW_HIDE : SW_SHOWNA);
    if (restoreFocus) SetFocus(canvasWindow());
    if (desired) SetTimer(window, resizeCueTimer, 30, nullptr);
    else {
        KillTimer(window, resizeCueTimer);
        resizeCueLastSeen_ = 0;
        resizeCueOpacity_ = 0;
    }
    trackingCanvas_ = false;
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    updateBorderlessTitle();
    layoutReadingHint();
    if (ocrPane_.active()) queueOcrLayout();
}

bool App::applySettings() {
    const auto previous = std::exchange(appliedPrefs_, prefs_);
    const bool cornersChanged = previous.windowCorners != prefs_.windowCorners;
    if (cornersChanged) selectWindowCorners(prefs_.windowCorners);
    if (previous.menuDiagnostics != prefs_.menuDiagnostics)
        setMenuDiagnostics(prefs_.menuDiagnostics, configPath_);
    if (previous.autoUpdateCheck != prefs_.autoUpdateCheck) {
        if (!prefs_.autoUpdateCheck) {
            KillTimer(window, updateStartupTimer);
            updates_.cancelAutomatic();
            refreshUpdates();
        } else scheduleUpdateCheck();
    }
    if (previous.language != prefs_.language) {
        setUiLanguage(prefs_.language);
        updates_.localize();
        refreshUpdates();
        placeOcrPane();
        editor_.update(darkMode_, highContrast_);
        syncButtons();
        layoutCaption();
        for (HWND parent : {outsideTitle_, insideTitle_})
            SetWindowTextW(GetDlgItem(parent, Exit), tr(L"关闭窗口"));
        SetWindowTextW(GetDlgItem(bottomGrip_, RotateLeft), tr(L"向左旋转"));
        SetWindowTextW(GetDlgItem(bottomGrip_, RotateRight), tr(L"向右旋转"));
        SetWindowTextW(GetDlgItem(bottomGrip_, frameLockButton), tr(frameLocked_ ? L"解锁" : L"锁定"));
        SetWindowTextW(GetDlgItem(bottomGrip_, frameExitButton), tr(L"退出无边框模式"));
        if (animationBar_) animationBar_->refreshLanguage();
        if (thumbnailStrip_) thumbnailStrip_->refreshLanguage();
        if (navigator_) navigator_->refreshLanguage();
    }
    if (previous.windowLayout != prefs_.windowLayout) {
        if (prefs_.windowLayout == WindowLayout::Original) setSlideshow(false);
        layout();
    }
    if (previous.toolbar != prefs_.toolbar || previous.showThumbnails != prefs_.showThumbnails ||
        previous.pinThumbnails != prefs_.pinThumbnails) {
        hideOverlayToolbar();
        layout();
    }
    if (previous.showZoom != prefs_.showZoom || previous.showZoomSlider != prefs_.showZoomSlider) {
        RECT bounds{};
        GetClientRect(bar_, &bounds);
        layoutToolbar(bounds.right, bounds.bottom);
        invalidateBar();
    }
    if (previous.borderlessTitle != prefs_.borderlessTitle) updateBorderlessTitle();
    if (previous.animationBar != prefs_.animationBar || previous.animationBarPosition != prefs_.animationBarPosition)
        animationBar_->placement(prefs_.animationBar, prefs_.animationBarPosition);
    if (previous.animationBarOverThumbnails != prefs_.animationBarOverThumbnails) layout();
    if (previous.pinned != prefs_.pinned) {
        SetWindowPos(window, prefs_.pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        Button_SetCheck(captionPin_, prefs_.pinned ? BST_CHECKED : BST_UNCHECKED);
        InvalidateRect(captionPin_, nullptr, FALSE);
    }
    if (cornersChanged || previous.theme != prefs_.theme || previous.canvasColor != prefs_.canvasColor) updateTheme();
    if (previous.shortcuts != prefs_.shortcuts || previous.language != prefs_.language) updateShortcutLabels();
    if (previous.displayIcc != prefs_.displayIcc) updateDisplayProfile(true);
    if (previous.imageShadow != prefs_.imageShadow || previous.checker != prefs_.checker ||
        previous.canvasChecker != prefs_.canvasChecker || previous.borderlessBackground != prefs_.borderlessBackground ||
        previous.srgbFallback != prefs_.srgbFallback)
        refresh();
    if (previous.readingWidth != prefs_.readingWidth || previous.readingPercent != prefs_.readingPercent ||
        previous.readingPixels != prefs_.readingPixels || previous.readingWindowPercent != prefs_.readingWindowPercent) {
        if (reading() && !readingLocked_) setReadingWidth(prefs_.readingWidth);
    }
    if (previous.longImageDetection != prefs_.longImageDetection) {
        dismissReadingHint();
        if (hasImage() && prefs_.longImageDetection != LongImageDetection::Off) {
            const auto size = view_.orientedSize(imageSize());
            readingHint_ = hasLongAspect(size);
            layoutReadingHint();
        }
    }
    if (previous.readingReminder != prefs_.readingReminder && !prefs_.readingReminder) hideReadingReminder();
    if (!prefs_.showBorderlessBottomBar && revealBottom_) hideBorderlessTitle();
    if (previous.readingScrollbar != prefs_.readingScrollbar) {
        releaseReadingScrollbar();
        updateBorderlessScroll();
        refresh();
    }
    if (previous.sequentialBrowse != prefs_.sequentialBrowse) cancelQueuedBrowse();
    if (previous.folderOrder != prefs_.folderOrder)
        rescanFolderOrder(prefs_.folderOrder.by == FolderSort::Explorer);
    if (previous.freePan != prefs_.freePan) {
        view_.freePan = prefs_.freePan;
        if (savedView_) savedView_->freePan = prefs_.freePan;
        if (beforeReading_) beforeReading_->freePan = prefs_.freePan;
        if (beforeWidth_) beforeWidth_->freePan = prefs_.freePan;
        if (savedBeforeWidth_) savedBeforeWidth_->freePan = prefs_.freePan;
        if (hasImage()) view_.clamp(canvasSize(), imageSize());
        refresh();
    }
    const bool exifChanged = previous.autoExif != prefs_.autoExif;
    if (previous.autoSaveRotate && !prefs_.autoSaveRotate) {
        cancelPendingRotateSave();
        retryRotateSaveAfterLoad_ = false;
    }
    const bool embeddedChanged = previous.embeddedIcc != prefs_.embeddedIcc;
    const bool cacheChanged = previous.cache != prefs_.cache;
    if (cacheChanged) jpegDetail_.reset();
    const bool diskSettingsChanged = previous.diskCacheFolder != prefs_.diskCacheFolder ||
                                     previous.diskCacheCapacityMiB != prefs_.diskCacheCapacityMiB;
    const bool rawChanged = previous.rawFull != prefs_.rawFull;
    const bool reloadRaw = rawChanged && isRawPath(current_);
    if (exifChanged || embeddedChanged || cacheChanged || diskSettingsChanged || rawChanged) {
        image_.pngViewportRows.reset();
        previewCache_.clearEntries();
        if (!loading_) cancelPreload();
    }
    if (cacheChanged && prefs_.cache == CacheMode::Disabled) {
        clearIppStillDetailCache();
        readingPixels_.reset();
        image_.ippStillSource.reset();
        if (image_.regionDecoder == RegionDecoder::IppStill) {
            clearDetail();
            scheduleDetail();
            invalidateCanvas();
        }
    }
    const bool reloadWithoutCache = cacheChanged && prefs_.cache == CacheMode::Disabled && loading_;
    const bool restoreMemoryCache = cacheChanged && prefs_.cache == CacheMode::Memory &&
        (pngCacheStarted_ || (previous.cache == CacheMode::Disabled && image_.regionDecoder == RegionDecoder::Png));
    if (diskSettingsChanged || (cacheChanged && prefs_.cache != CacheMode::Disk)) {
        pendingDiskPreview_.reset();
        if (diskPreviewWriter_) diskPreviewWriter_->cancel();
        if (diskRegionWriter_) diskRegionWriter_->cancel();
        if (diskSettingsChanged) submitDiskWrite({configuredDiskCache()});
    }
    if ((diskSettingsChanged && prefs_.cache == CacheMode::Disk) || (cacheChanged && prefs_.cache == CacheMode::Disabled)) {
        cancelPngCache();
        image_.pngRows.reset();
        if (!loading_ && pendingDetail_) { cancelDetailRequest(); scheduleDetail(); }
    }
    if ((exifChanged || embeddedChanged || reloadRaw || reloadWithoutCache || restoreMemoryCache) && !current_.empty()) {
        open(current_, {.buildFolder = false, .page = page_, .preserveView = !exifChanged});
    } else if (previous.loop != prefs_.loop) {
        syncButtons();
    } else {
        if (previous.pixels != prefs_.pixels) {
            invalidateCanvas();
        }
        if (previous.showImageInfo != prefs_.showImageInfo) invalidateBar();
    }
    if (previous.navigator != prefs_.navigator || previous.navigatorCanvas != prefs_.navigatorCanvas ||
        previous.navigatorDesktop != prefs_.navigatorDesktop || previous.navigatorDockY != prefs_.navigatorDockY) {
        syncNavigator();
        invalidateCanvas();
    }
    if (cacheChanged || rawChanged || previous.loop != prefs_.loop) schedulePreload();
    const bool livePhotoChanged = previous.livePhotoPlayback != prefs_.livePhotoPlayback;
    if (livePhotoChanged) {
        if (!prefs_.livePhotoPlayback) resetLivePhoto();
        else if (presentedMs_ != 0) probeLivePhoto();
    }
    const bool hdrButtonChanged = previous.showHdrButton != prefs_.showHdrButton;
    if (previous.readingTools != prefs_.readingTools) {
        suppressReadingReveal();
        readingDirectAt_ = prefs_.readingTools == ReadingToolsMode::Timed && hasImage() ? GetTickCount64() : 0;
        invalidateCanvas();
    }
    if (hdrButtonChanged && !prefs_.showHdrButton && hdrRequested_) {
        compareSdr(0);
        setHdrRequested(false);
    } else if (previous.readingTools != prefs_.readingTools || previous.visionToolbar != prefs_.visionToolbar ||
               livePhotoChanged || hdrButtonChanged) layoutReadingHint();
    if (previous.qrAutoScan != prefs_.qrAutoScan) {
        if (prefs_.qrAutoScan) {
            if (!visionOpenQr_ && qrResults_.empty()) visionQrArea_ = {};
            scheduleVision();
        } else if (qrWorker_ && !visionOpenQr_) {
            KillTimer(window, visionScanTimer);
            qrWorker_->cancel();
        }
    }
    const bool saved = savePreferences(configPath_, savedPrefs_, prefs_);
    if (saved) savedPrefs_ = prefs_;
    if (previous.rememberReading != prefs_.rememberReading) {
        resetProgress();
        loadReadingProgress(false, false);
        if (prefs_.rememberReading && saved) scheduleProgress();
    }
    // Both the settings dialog and viewer commands publish the final values and save result here.
    if (settings_) settings_->refreshValues(saved);
    return saved;
}

void App::openSettings(bool showUpdates) {
    if (!settings_) {
        settings_ = std::make_unique<SettingsWindow>(prefs_, configPath_, [this] { applySettings(); });
        settings_->update(darkMode_, highContrast_);
        settings_->setUpdateHandler([this](UpdateAction action, HWND owner) { updateAction(action, owner); });
        settings_->setUpdateView(updates_.view());
    }
    if (showUpdates) {
        updates_.dismiss(true);
        refreshUpdates();
        settings_->openUpdates(window, canvas);
    }
    else settings_->open(window, canvas);
}

} // namespace ippview::viewer
