#include "app.h"
#include "windows_compat.h"
#include "menu_diagnostics.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <imm.h>

namespace ippview::viewer {

namespace {
constexpr UINT_PTR inspectorLeaveTimer = 0x43a2;
Paths droppedPaths(HDROP drop) {
    struct DropScope {
        HDROP handle;
        ~DropScope() { DragFinish(handle); }
    } scope{drop};
    return fileDropPaths(drop);
}

App* windowApp(HWND hwnd, UINT message, LPARAM lp) {
    if (message != WM_NCCREATE) return reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    auto* app = static_cast<App*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    return app;
}
} // namespace

void App::pointerOverToolbar() {
    setToolHover(nullptr);
    showOverlayToolbar();
    if (thumbnailStrip_) thumbnailStrip_->hover();
}

void App::setToolHover(HWND button) {
    if (hovered_ == button) return;
    const HWND previous = std::exchange(hovered_, button);
    if (previous) InvalidateRect(previous, nullptr, FALSE);
    if (button) InvalidateRect(button, nullptr, FALSE);
}

LRESULT CALLBACK App::toolProc(HWND button, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR appPtr) {
    auto* self = reinterpret_cast<App*>(appPtr);
    if (message == WM_NCHITTEST) {
        // Let the parent report the system hit codes, including HTMAXBUTTON for snap layouts.
        if (std::ranges::find(self->captionButtons_, button) != self->captionButtons_.end()) return HTTRANSPARENT;
        if (self->usesCompactFrame() &&
            compactChromeResizeHit(self->window, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) != HTCLIENT) return HTTRANSPARENT;
        if (GetParent(button) == self->window && !IsZoomed(self->window)) {
            POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(self->window, &point);
            if (point.y < self->resizeBorder() - 1) return HTTRANSPARENT;
        }
    }
    // Treat a fast second click as a new press, including a quick HDR comparison.
    if (message == WM_LBUTTONDBLCLK && (GetDlgCtrlID(button) == Exit || button == self->hdrButton_))
        message = WM_LBUTTONDOWN;
    if (message == WM_SETTEXT) {
        // Store the accessible label without letting the native button paint it directly.
        const auto result = DefWindowProcW(button, message, wp, lp);
        InvalidateRect(button, nullptr, FALSE);
        return result;
    }
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(button, &paint);
        if (self->isReadingButton(button)) self->invalidateReadingOverlay();
        else if (!IsRectEmpty(&paint.rcPaint)) paintBuffered(dc, paint.rcPaint, [&](HDC target) { self->paintButton(button, target); });
        EndPaint(button, &paint);
        return 0;
    }
    if (message == WM_PRINTCLIENT) {
        if (!self->isReadingButton(button)) self->paintButton(button, reinterpret_cast<HDC>(wp));
        return 0;
    }
    if (self->isReadingButton(button)) {
        if (message == WM_MOUSEMOVE || message == WM_MOUSELEAVE) self->updateReadingUi();
        if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN) self->readingKeyboardFocus_ = nullptr;
        if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_KEYDOWN)
            self->hideReadingTooltip(true);
    }
    if (message == WM_MOUSEMOVE) {
        if (GetDlgCtrlID(button) == Exit) self->revealBorderlessTitle();
        else if (GetParent(button) == self->bar_) {
            self->showOverlayToolbar();
            if (self->thumbnailStrip_) self->thumbnailStrip_->hover();
        }
        RECT box{};
        GetClientRect(button, &box);
        if (PtInRect(&box, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) && IsWindowEnabled(button)) {
            if (self->hovered_ != button) {
                self->setToolHover(button);
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, button, 0};
                TrackMouseEvent(&tracking);
            }
        } else if (self->hovered_ == button) self->setToolHover(nullptr);
    }
    if (self->hovered_ == button && (message == WM_MOUSELEAVE || message == WM_CANCELMODE ||
        message == WM_NCDESTROY || ((message == WM_SHOWWINDOW || message == WM_ENABLE) && !wp))) {
        self->setToolHover(nullptr);
    }
    if (message == WM_MOUSEWHEEL && self->isReadingButton(button))
        return SendMessageW(self->window, message, wp, lp);
    const auto result = DefSubclassProc(button, message, wp, lp);
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_UPDATEUISTATE || message == WM_ENABLE ||
        ((GetParent(button) == self->window || self->isReadingButton(button)) &&
         (message == BM_SETSTATE || message == WM_LBUTTONDOWN || message == WM_LBUTTONUP ||
                                       message == WM_CAPTURECHANGED)))
        InvalidateRect(button, nullptr, FALSE);
    return result;
}

void App::onTimer(UINT_PTR id) {
    if (id == inspectorLeaveTimer) {
        KillTimer(window, id);
        if (pixelTip_) inspectPoint({-1, -1}, false);
        return;
    }
    if (id == compareTimer) { checkCompare(); return; }
    switch (id) {
    case updateStartupTimer: scheduleUpdateCheck(); break;
    case updatePollTimer: updateTick(); break;
    case startupTransitionTimer: {
        KillTimer(window, id);
        const BOOL disabled = FALSE;
        DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED, &disabled, sizeof(disabled));
        break;
    }
    case sourceRevisionTimer:
        checkSourceRevision();
        if (thumbnailStrip_) thumbnailStrip_->checkFileRevisions();
        break;
    case visionScanTimer:
        KillTimer(window, id);
        startVision(false, false);
        break;
    case detailTimer: requestDetail(); break;
    case viewMotionTimer:
        if (Clock::now() >= viewMotionUntil_) finishViewMotion();
        break;
    case smokeTimer: checkSmoke(); break;
    case animationTimer: animateCanvas(); break;
    case readingScrollTimer: tickReadingScroll(); break;
    case progressTimer: flushProgress(true); break;
    case readingUiTimer: updateReadingUi(); break;
    case preloadTimer: preloadAdjacent(); break;
    case preloadNativeTimer:
        if (GetTickCount64() >= preloadNativeUntil_) releasePreloadedNative();
        break;
    case browseTimer:
        KillTimer(window, id);
        if (const auto steps = std::exchange(pendingBrowseSteps_, 0); IsWindowEnabled(window))
            navigate(steps);
        break;
    case playbackTimer: advanceAnimation(); break;
    case slideTimer:
        if (slideshow_ && !loading_ && !scanning_ && !archiveScanning_ &&
            IsWindowEnabled(window) && !IsIconic(window) && !activeContextMenu_) {
            if (canNavigate(1)) navigate(1);
            else setSlideshow(false);
        }
        break;
    case titleTimer: tickBorderlessTitle(); break;
    case resizeCueTimer: updateResizeCue(); break;
    case boundaryTimer:
        KillTimer(window, id);
        browseFeedback_.clear();
        invalidateBar();
        break;
    case previewRecoveryTimer:
        // A full message queue can lose either half of the quick/foreground handoff.
        // Reuse the normal completion paths, including cancellation and generation checks.
        if (loading_ && images_ && images_->missedNotification()) applyImage();
        if (loading_ && quickImages_ && quickImages_->missedNotification()) applyQuickImage();
        if (!loading_) KillTimer(window, id);
        break;
    case toolbarFadeTimer: tickToolbarFade(); break;
    case toolbarTimer: {
        const HWND focus = GetFocus();
        if (GetCapture() != zoomSlider_ &&
            (!IsChild(bar_, focus) || (SendMessageW(focus, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)))
            hideOverlayToolbar();
        break;
    }
    }
}

LRESULT CALLBACK App::mainProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* self = windowApp(hwnd, message, lp);
    if (!self) return DefWindowProcW(hwnd, message, wp, lp);
    if (message == WM_NCCREATE) self->window = hwnd;
    // A nested message pump during teardown must not re-enter released workers.
    if (self->shuttingDown_ && (message >= WM_APP || message == WM_TIMER)) return 0;
    if (message >= WM_APP) return self->appMessage(message, wp, lp);
    return self->windowMessage(message, wp, lp);
}

LRESULT App::appMessage(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case updateBubbleClick:
        if (updateBubble_.handle() && reinterpret_cast<HWND>(lp) == updateBubble_.handle())
            chooseUpdateBubble(static_cast<BubbleChoice>(wp));
        return 0;
    case readingPaintReady:
        readingPaintQueued_ = false;
        if (readingExpanded_) presentReadingOverlay(readingActivePanel_, readingBodyAlpha_);
        return 0;
    case livePhotoReady:
        if (const auto result = liveProbe_->take()) {
            livePhoto_ = std::move(result->second);
            if (livePhoto_ && liveAutoplay_ && !IsIconic(window)) playLivePhoto();
            layoutReadingHint();
        }
        return 0;
    case liveClipReady:
        if (const auto result = liveClip_->take()) {
            liveClipPreparing_ = false;
            if (!canPlayLivePhoto() || IsIconic(window)) return 0;
            if (result->second) liveVideo_ = showLiveClip(canvas, window, liveClipClosed, result->second, colors_.canvas);
            layoutReadingHint();
            if (!liveVideo_) showBrowseFeedback(L"无法播放此实况图（测试）。");
        }
        return 0;
    case liveClipClosed:
        if (liveVideo_ == reinterpret_cast<HWND>(wp)) {
            liveVideo_ = nullptr;
            layoutReadingHint();
            SetFocus(canvasWindow());
            if (lp) showBrowseFeedback(L"无法播放此实况图（测试）。");
            invalidateCanvas();
        }
        return 0;
    case imageReady: applyImage(); return 0;
    case qrReady: applyVision(false); return 0;
    case ocrReady: applyVision(true); return 0;
    case ocrPaneUpdate:
        ocrLayoutQueued_ = false;
        layout();
        return 0;
    case ocrPaneClose:
        endVisionSelection();
        return 0;
    case archiveReady: applyArchive(); return 0;
    case archivePasswordRequired:
        if (archivePromptQueued_) promptCurrentArchive();
        return 0;
    case archiveExtracted: applyArchiveExtract(); return 0;
    case exportFinished: applyPictureExport(); return 0;
    case sourceRevisionReady: applySourceRevision(); return 0;
    case webtoonLayoutReady: applyWebtoonLayout(); return 0;
    case webtoonPixelsReady:
        if (inWebtoon() && webtoon_->applyPixels(*renderer_)) {
            if (webtoon_->damaged() || webtoon_->limited()) syncWebtoonPosition();
            invalidateCanvas();
        }
        return 0;
    case quickImageReady: applyQuickImage(); return 0;
    case cachedPngReady: applyCachedPng(); return 0;
    case folderReady: applyFolder(); return 0;
    case detailReady: applyDetail(); return 0;
    case smokeSetEmbeddedIcc:
        if (smoke_.hold && wp <= 1 && prefs_.embeddedIcc != (wp != 0)) {
            prefs_.embeddedIcc = wp != 0;
            applySettings();
        }
        return 0;
    case smokeSnapshotCanvas: {
        if (wp == 2) {
            // PrintWindow cannot capture the separate borderless toolbar on a private desktop.
            if (!smoke_.hold || !readingPopup_ || readingActivePanel_ != readingPopup_ ||
                !IsWindowVisible(readingPopup_)) return 0;
            auto path = smoke_.report;
            path += L".popup.bgra";
            FILE* output{};
            if (_wfopen_s(&output, path.c_str(), L"wb") != 0) return 0;
            presentReadingOverlay(readingPopup_, readingBodyAlpha_, nullptr, output);
            const auto bytes = ftell(output);
            return fclose(output) == 0 && bytes > 0;
        }
        // Capture only this viewer's SDR render target, on demand and outside timed interactions.
        if (!smoke_.hold || !renderer_ || !hasImage() || loading_ ||
            pendingDetail_ || liveResize_ || dragging_ || wheelZoom_ ||
            viewInMotion()) return 0;
        renderer_->requestCanvasSnapshot();
        invalidateCanvas();
        UpdateWindow(canvasWindow());
        const auto snapshot = renderer_->takeCanvasSnapshot();
        if (snapshot.bgra.empty()) return 0;
        auto name = smoke_.report;
        name += L".canvas.bgra";
        FILE* output{};
        if (_wfopen_s(&output, name.c_str(), L"wb") != 0) return 0;
        const auto written = fwrite(snapshot.bgra.data(), 1, snapshot.bgra.size(), output);
        return fclose(output) == 0 && written == snapshot.bgra.size();
    }
    case diskPreviewWritten: if (diskPreviewWriter_) diskPreviewWriter_->take(); return 0;
    case diskRegionWritten: if (diskRegionWriter_) diskRegionWriter_->take(); return 0;
    case pngCacheReady: applyPngCache(); return 0;
    case animationFrameReady: applyAnimationFrame(); return 0;
    case graphicsReady: applyGraphics(); return 0;
    case archiveThumbnailReady: if (loading_ && archivePreview_) invalidateCanvas(); return 0;
    case refreshColorPreview:
        if (inWebtoon() || selectingFolder_ || archiveScanning_) return 0;
        if (!current_.empty() && renderer_->needsLinearPixels())
            open(current_, {.buildFolder = false, .page = page_, .preserveView = true});
        return 0;
    default: return DefWindowProcW(window, message, wp, lp);
    }
}

LRESULT App::windowMessage(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_NCCALCSIZE: return calculateClientArea(wp, lp);
    case WM_NCPAINT:
        if (borderless_) return 0;
        if (usesCompactFrame() && captionHeight_) {
            paintWindowFrame();
            return 0;
        }
        break;
    case WM_NCACTIVATE: {
        if (borderless_) return DefWindowProcW(window, message, wp, -1);
        if (!captionHeight_) break;
        const auto title = captionRect();
        InvalidateRect(window, &title, FALSE);
        InvalidateRect(captionPin_, nullptr, FALSE);
        for (const auto button : captionButtons_) if (button) InvalidateRect(button, nullptr, FALSE);
        const auto result = DefWindowProcW(window, message, wp, usesCompactFrame() ? -1 : lp);
        if (usesCompactFrame())
            paintWindowFrame();
        return result;
    }
    case WM_SETTEXT: {
        const auto result = DefWindowProcW(window, message, wp, lp);
        if (captionHeight_) {
            const auto title = captionRect();
            InvalidateRect(window, &title, FALSE);
        }
        return result;
    }
    case WM_NCHITTEST: return nonClientHitTest(wp, lp);
    case WM_NCMOUSEMOVE: {
        if (borderless_ && (wp == HTTOP || wp == HTTOPLEFT || wp == HTTOPRIGHT)) revealBorderlessTitle();
        if (captionHeight_) {
            setToolHover(captionButton(wp));
            if (hovered_) {
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_NONCLIENT | TME_LEAVE, window, 0};
                TrackMouseEvent(&tracking);
            }
        }
        break;
    }
    case WM_NCMOUSELEAVE:
        if (captionHeight_ && !pressedCaption_) setToolHover(nullptr);
        break;
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONDBLCLK:
        if (captionHeight_) {
            if (const HWND button = captionButton(wp)) {
                SetCapture(window);
                if (GetCapture() == window) {
                    pressedCaption_ = button;
                    setToolHover(button);
                    InvalidateRect(button, nullptr, FALSE);
                }
                return 0;
            }
        }
        break;
    case WM_NCLBUTTONUP:
        if (pressedCaption_) {
            const POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            releaseCaptionButton(&screen);
            return 0;
        }
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        if (!renderer_ || !renderer_->transparent()) {
            RECT body = paint.rcPaint;
            body.top = std::max<LONG>(body.top, captionHeight_);
            if (!IsRectEmpty(&body)) fill(dc, body, colors_.canvas);
            RECT caption = paint.rcPaint;
            caption.bottom = std::min<LONG>(caption.bottom, captionHeight_);
            if (!IsRectEmpty(&caption))
                paintBuffered(dc, caption, [&](HDC buffer) {
                    paintCaption(buffer);
                    paintChromeClientCorners(window, window, buffer);
                });
        } else paintCanvas(dc);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_ENTERSIZEMOVE: beginResize(); return 0;
    case WM_SIZING: case WM_MOVING:
        if (presentRoundedDrag(*reinterpret_cast<const RECT*>(lp))) return TRUE;
        break;
    case WM_EXITSIZEMOVE: endResize(); return 0;
    case WM_COMPACTING:
        releasePreloadedNative();
        return 0;
    case WM_SIZE: onSize(wp); return 0;
    case WM_WINDOWPOSCHANGED: {
        const auto result = DefWindowProcW(window, message, wp, lp);
        onWindowPosition(reinterpret_cast<const WINDOWPOS*>(lp)->flags);
        return result;
    }
    case WM_DPICHANGED: {
        const auto& rect = *reinterpret_cast<const RECT*>(lp);
        if (!restoringViewerPlacement_)
            SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                         SWP_NOZORDER | SWP_NOACTIVATE | (usesCompactFrame() ? SWP_FRAMECHANGED : 0));
        dpiChanged();
        return 0;
    }
    case WM_SETTINGCHANGE: case WM_THEMECHANGED:
        updateTheme();
        updateDisplayProfile(true);
        updateBorderlessTitle();
        return 0;
    case WM_DISPLAYCHANGE: onDisplayChange(); return 0;
    case WM_GETMINMAXINFO: {
        DefWindowProcW(window, message, wp, lp);
        auto& info = *reinterpret_cast<MINMAXINFO*>(lp);
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if (borderless_ && GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const auto& work = monitor.rcWork;
            info.ptMaxPosition = {work.left - monitor.rcMonitor.left, work.top - monitor.rcMonitor.top};
            info.ptMaxSize = {work.right - work.left, work.bottom - work.top};
        }
        info.ptMinTrackSize.x = dip(490);
        info.ptMinTrackSize.y = dip(290);
        info.ptMaxTrackSize.x = std::max(info.ptMaxTrackSize.x, smokeFrameSize_.cx);
        info.ptMaxTrackSize.y = std::max(info.ptMaxTrackSize.y, smokeFrameSize_.cy);
        return 0;
    }
    case WM_MEASUREITEM:
        if (activeContextMenu_ &&
            activeContextMenu_->measure(*reinterpret_cast<MEASUREITEMSTRUCT*>(lp))) return TRUE;
        break;
    case WM_ENTERMENULOOP:
        compareSdr(0);
        menuLoop_ = true;
        SendMessageW(tooltips_, TTM_POP, 0, 0);
        SendMessageW(tooltips_, TTM_ACTIVATE, FALSE, 0);
        setToolHover(nullptr);
        edgeOpacity_ = edgeTarget_ = {};
        updateEdgePointer(std::nullopt);
        InvalidateRect(canvas, nullptr, FALSE);
        break;
    case WM_EXITMENULOOP:
        menuLoop_ = false;
        SendMessageW(tooltips_, TTM_ACTIVATE, TRUE, 0);
        break;
    case WM_INITMENUPOPUP:
        if (menuDiagnosticsActive())
            menuDiagnostic("init menu=%p index=%u items=%d", reinterpret_cast<void*>(wp), unsigned(LOWORD(lp)),
                           GetMenuItemCount(reinterpret_cast<HMENU>(wp)));
        break;
    case WM_MENUSELECT:
        if (HIWORD(wp) != 0xffff && (HIWORD(wp) & MF_POPUP))
            menuDiagnostic("highlight submenu parent=%p item=%u flags=0x%x", reinterpret_cast<void*>(lp),
                           unsigned(LOWORD(wp)), unsigned(HIWORD(wp)));
        break;
    case WM_UNINITMENUPOPUP:
        menuDiagnostic("close menu=%p flags=0x%x", reinterpret_cast<void*>(wp), unsigned(HIWORD(lp)));
        break;
    case WM_ENTERIDLE:
        if (wp == MSGF_MENU && activeContextMenu_) {
            activeContextMenu_->updatePopups();
            return 0;
        }
        break;
    case WM_DRAWITEM:
        if (activeContextMenu_)
            activeContextMenu_->draw(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_CTLCOLORBTN:
        SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
        return reinterpret_cast<LRESULT>(GetStockObject(NULL_BRUSH));
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_MOUSELEAVE: case WM_XBUTTONUP: case WM_SETCURSOR:
        if (renderer_ && renderer_->transparent()) return canvasProc(window, message, wp, lp);
        break;
    case WM_MOUSEMOVE: {
        if (renderer_ && renderer_->transparent() && !windowDragOffset_)
            return canvasProc(window, message, wp, lp);
        if (pressedCaption_) {
            POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(window, &screen);
            RECT box{};
            GetWindowRect(pressedCaption_, &box);
            setToolHover(PtInRect(&box, screen) ? pressedCaption_ : nullptr);
        } else setToolHover(nullptr);
        if (windowDragOffset_) {
            POINT cursor{};
            if (GetCursorPos(&cursor)) moveWindowDrag(cursor);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (pressedCaption_) {
            POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(window, &screen);
            releaseCaptionButton(&screen);
            return 0;
        }
        [[fallthrough]];
    case WM_CANCELMODE:
    case WM_CAPTURECHANGED:
        if (pressedCaption_) { releaseCaptionButton(nullptr); return 0; }
        if (windowDragOffset_) { stopWindowDrag(); return 0; }
        if (renderer_ && renderer_->transparent()) return canvasProc(window, message, wp, lp);
        break;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) {
            compareSdr(0);
            if (visionCropStart_) cancelVisionCrop();
            hideReadingTooltip(true);
            releaseCaptionButton(nullptr);
            hideOverlayToolbar();
            if (thumbnailStrip_) thumbnailStrip_->dismiss();
            if (reinterpret_cast<HWND>(lp) != outsideTitle_ &&
                !windowDragOffset_)
                hideBorderlessTitle();
            updateEdgePointer(std::nullopt);
        } else {
            updateDisplayProfile(true);
            if (prefs_.folderOrder.by == FolderSort::Explorer && canSortFolder() && !scanning_)
                rescanFolderOrder();
        }
        if (readingActivePanel_) SetTimer(window, readingUiTimer, 15, nullptr);
        return DefWindowProcW(window, message, wp, lp);
    case WM_COMMAND:
        if (LOWORD(wp) == Open && reinterpret_cast<HWND>(lp) == canvasOpen_ &&
            activeArchive_ && archiveNeedsPassword(archiveProblem_)) promptCurrentArchive();
        else command(static_cast<Command>(LOWORD(wp)));
        return 0;
    case WM_DROPFILES: drop(droppedPaths(reinterpret_cast<HDROP>(wp))); return 0;
    case WM_TIMER: onTimer(wp); return 0;
    case WM_MOUSEWHEEL: wheel(GET_WHEEL_DELTA_WPARAM(wp), (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) != 0,
                                  wheelPoint(lp)); return 0;
    case WM_CONTEXTMENU: {
        if (pixelTip_) { endInspector(); return 0; }
        if (cancelVisionCrop()) return 0;
        POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (point.x == -1 || point.y == -1) GetCursorPos(&point);
        menu(point);
        return 0;
    }
    case WM_CLOSE:
        if (updates_.applying() && updates_.busy()) return 0;
        if (!editor_.confirmClose()) return 0;
        flushProgress();
        saveViewerPlacement();
        break;
    case WM_DESTROY: shutdown(); return 0;
    default: break;
    }
    return DefWindowProcW(window, message, wp, lp);
}

LRESULT CALLBACK App::firstFrameProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* self = windowApp(hwnd, message, lp);
    if (!self) return DefWindowProcW(hwnd, message, wp, lp);
    switch (message) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd, &paint);
        self->paintFirstFrame(dc);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_PRINTCLIENT: self->paintFirstFrame(reinterpret_cast<HDC>(wp)); return 0;
    case WM_DROPFILES: return SendMessageW(self->window, message, wp, lp);
    default: return DefWindowProcW(hwnd, message, wp, lp);
    }
}

LRESULT CALLBACK App::canvasProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* self = windowApp(hwnd, message, lp);
    if (!self) return DefWindowProcW(hwnd, message, wp, lp);
    const Point point{static_cast<float>(GET_X_LPARAM(lp)), static_cast<float>(GET_Y_LPARAM(lp))};
    if (self->pixelTip_) {
        if (message == WM_SETCURSOR) { SetCursor(LoadCursorW(nullptr, IDC_CROSS)); return TRUE; }
        if (message == WM_MOUSEMOVE || message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) {
            KillTimer(self->window, inspectorLeaveTimer);
            self->inspectPoint(point, message == WM_LBUTTONDOWN);
            return 0;
        }
        if (message == WM_MOUSELEAVE) SetTimer(self->window, inspectorLeaveTimer, 100, nullptr);
    }
    // Keep the loading label intact until the first opaque frame replaces it.
    // Its own buffered paint already includes the canvas background.
    const auto needsBackdrop = [self] {
        return self->renderer_ && self->renderer_->composed() && !self->loading_ &&
               (!self->hasImage() || self->presentedMs_ > 0);
    };
    switch (message) {
    case WM_NCHITTEST:
        if (self->borderless_ && self->borderlessResizeHit({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) != HTCLIENT)
            return HTTRANSPARENT;
        if (self->usesCompactFrame() &&
            compactChromeResizeHit(self->window, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) != HTCLIENT)
            return HTTRANSPARENT;
        break;
    case WM_SIZE:
        if (self->renderer_ && self->renderer_->composed())
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ERASENOW);
        return 0;
    case WM_ERASEBKGND:
        if (needsBackdrop()) {
            RECT client{};
            GetClientRect(hwnd, &client);
            fill(reinterpret_cast<HDC>(wp), client, self->colors_.canvas);
        }
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd, &paint);
        // The opaque visual already covers this area while panning. Only
        // initialize the GDI backing surface for new or exposed canvas areas.
        if (needsBackdrop() && !self->renderer_->compositionCovers(paint.rcPaint))
            fill(dc, paint.rcPaint, self->colors_.canvas);
        self->paintCanvas(dc);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_COMMAND: case WM_DRAWITEM:
        return SendMessageW(self->window, message, wp, lp);
    case WM_LBUTTONDOWN:
        if (self->pressVisionCrop(point)) return 0;
        if (self->showsReadingGrip() && self->readingGripBounds().contains(point)) {
            self->readingRevealBlocked_ = false;
            self->readingDirectAt_ = GetTickCount64();
            self->setReadingExpanded(true);
            self->updateReadingUi();
            return 0;
        }
        if (const auto match = self->visionWordAt(point)) {
            self->visionAnchor_ = self->visionEnd_ = match;
            self->visionSelecting_ = true;
            SetFocus(hwnd);
            SetCapture(hwnd);
            self->invalidateCanvas();
            return 0;
        }
        if (self->borderless_ && (GetKeyState(VK_MENU) & 0x8000)) {
            POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(hwnd, &screen);
            self->startWindowDrag(screen);
            return 0;
        }
        if (!self->pressReadingScrollbar(point) && !self->pressEdge(point)) self->mouseDown(point);
        return 0;
    case WM_MOUSEMOVE: {
        if (self->visionCropStart_) { self->moveVisionCrop(point); return 0; }
        if (self->visionSelecting_) {
            if (const auto match = self->visionWordAt(point); match && self->visionEnd_ != match) {
                self->visionEnd_ = match;
                self->invalidateCanvas();
            }
            return 0;
        }
        if (!self->trackingCanvas_) {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd, 0};
            self->trackingCanvas_ = TrackMouseEvent(&tracking) != FALSE;
        }
        // During capture the edge buttons stay hidden. Keep the last point
        // for mouseUp without hit-testing the chrome at mouse polling speed.
        if ((self->dragging_ && !self->reading() && !self->readingActivePanel_) ||
            ((self->dragging_ || self->readingGrab_) && !self->seeking_ && self->isPhotoshopReading())) {
            self->edgePointer_ = point;
            self->setToolHover(nullptr);
            if (!self->dragReadingScrollbar(point)) self->mouseMove(point);
            return 0;
        }
        const auto before = self->readingScrollbar();
        self->updateEdgePointer(point);
        if (self->readingActivePanel_ && (!self->dragging_ || self->readingExpanded_)) self->updateReadingUi();
        const auto after = self->readingScrollbar();
        if (before && after && before->active != after->active) self->invalidateCanvas();
        if (self->dragReadingScrollbar(point)) return 0;
        self->setToolHover(nullptr);
        if (!self->dragging_ && self->animationBar_) self->animationBar_->hover(point);
        if (!self->dragging_ && !self->seeking_ && self->thumbnailStrip_) self->thumbnailStrip_->hover();
        if (point.y >= 0 && point.y < self->dip(borderlessTitleHoverDip) && !self->dragging_ && !self->windowDragOffset_)
            self->revealBorderlessTitle();
        if (!self->dragging_ && !self->seeking_ && !self->movingOverview_ &&
            point.y >= self->canvasSize().y - self->dip(ui::overlayReveal)) self->showOverlayToolbar();
        self->mouseMove(point);
        return 0;
    }
    case WM_MOUSELEAVE: {
        self->trackingCanvas_ = false;
        const auto scrollbar = self->readingScrollbar();
        self->updateEdgePointer(std::nullopt);
        if (self->readingActivePanel_) self->updateReadingUi();
        // Capture can deliver a leave for every move outside the client.
        // Only a change to the hover highlight needs an extra paint.
        if (scrollbar && scrollbar->active && !self->readingGrab_) self->invalidateCanvas();
        return 0;
    }
    case WM_LBUTTONUP:
        if (self->visionCropStart_) { self->finishVisionCrop(point); return 0; }
        if (self->visionSelecting_) { self->visionSelecting_ = false; ReleaseCapture(); return 0; }
        if (self->readingGrab_ && self->isPhotoshopReading()) self->dragReadingScrollbar(point);
        if (!self->releaseReadingScrollbar() && !self->releaseEdge(point)) {
            // The last move can be coalesced or still queued when the button is released.
            if (self->dragging_ && !self->seeking_ && (!self->reading() || self->isPhotoshopReading()))
                self->mouseMove(point);
            self->mouseUp();
        }
        return 0;
    case WM_CANCELMODE: case WM_CAPTURECHANGED:
        if (self->visionCropStart_) self->cancelVisionCrop();
        self->visionSelecting_ = false;
        if (!self->releaseReadingScrollbar() && !self->releaseEdge(std::nullopt)) self->mouseUp();
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT cursor{};
            GetCursorPos(&cursor);
            ScreenToClient(hwnd, &cursor);
            const auto nav = self->overview();
            const Point local{static_cast<float>(cursor.x), static_cast<float>(cursor.y)};
            if (self->visionCrop_) { SetCursor(LoadCursorW(nullptr, IDC_CROSS)); return TRUE; }
            if (self->showsReadingGrip() && self->readingGripBounds().contains(local)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            if (self->visionWordAt(local)) { SetCursor(LoadCursorW(nullptr, IDC_IBEAM)); return TRUE; }
            if (nav && (self->movingOverview_ || nav->handle.contains(local))) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                return TRUE;
            }
            const auto scroll = self->readingScrollbar();
            if ((scroll && scroll->track.contains(local)) || self->edgeAt(local)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDBLCLK:
        if (self->pressVisionCrop(point)) return 0;
        if (const auto word = self->visionWordAt(point)) {
            auto first = *word, last = *word;
            while (first && !self->ocrWords_[first].newLine) --first;
            while (last + 1 < self->ocrWords_.size() && !self->ocrWords_[last + 1].newLine) ++last;
            self->visionAnchor_ = first;
            self->visionEnd_ = last;
            self->visionSelecting_ = false;
            if (GetCapture() == hwnd) ReleaseCapture();
            self->invalidateCanvas();
            return 0;
        }
        if ((self->loading_ && !self->firstFramePixels_) || self->pressReadingScrollbar(point) || self->pressEdge(point)) return 0;
        if (const auto nav = self->overview(); nav && nav->panel.contains(point)) {
            self->mouseDown(point);
            return 0;
        }
        self->mouseUp();
        if (self->reading() && self->hasImage()) {
            if (!self->readingLocked_) self->command(LongImageReading);
        }
        else if (self->hasImage() || self->firstFramePixels_)
            self->setMode(self->view_.mode == ZoomMode::Fit ? ZoomMode::Actual : ZoomMode::Fit);
        else self->choose();
        return 0;
    case WM_XBUTTONUP: self->navigate(GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? -1 : 1); return TRUE;
    case WM_DROPFILES: self->drop(droppedPaths(reinterpret_cast<HDROP>(wp))); return 0;
    case WM_MOUSEWHEEL: self->wheel(GET_WHEEL_DELTA_WPARAM(wp), (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) != 0,
                                  self->wheelPoint(lp)); return 0;
    default: break;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

LRESULT CALLBACK App::toolbarProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* self = windowApp(hwnd, message, lp);
    if (!self) return DefWindowProcW(hwnd, message, wp, lp);
    switch (message) {
    case WM_NCHITTEST:
        if (self->usesCompactFrame() &&
            compactChromeResizeHit(self->window, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) != HTCLIENT)
            return HTTRANSPARENT;
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        if (!IsRectEmpty(&paint.rcPaint))
            paintBuffered(dc, paint.rcPaint, [&](HDC buffer) {
                self->paintChrome(buffer);
                paintChromeClientCorners(self->window, hwnd, buffer);
            });
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_PRINTCLIENT: self->paintChrome(reinterpret_cast<HDC>(wp)); return 0;
    case WM_MOUSEMOVE:
        self->pointerOverToolbar();
        return 0;
    case WM_LBUTTONDOWN:
        if (POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; PtInRect(&self->zoomLabel_, point)) {
            self->beginZoomInput();
            return 0;
        } else if (PtInRect(&self->infoLabel_, point) && self->showingPreviewNotice()) {
            self->info();
            return 0;
        }
        break;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
        if (reinterpret_cast<HWND>(lp) == self->zoomInput_) {
            const auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, self->colors_.text);
            SetBkColor(dc, self->colors_.chrome);
            SetDCBrushColor(dc, self->colors_.chrome);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        break;
    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lp) == self->zoomSlider_) {
            if (LOWORD(wp) != TB_ENDTRACK)
                self->setSliderZoom(static_cast<int>(SendMessageW(self->zoomSlider_, TBM_GETPOS, 0, 0)));
            return 0;
        }
        break;
    case WM_COMMAND: case WM_DRAWITEM: case WM_CTLCOLORBTN: case WM_CONTEXTMENU: case WM_MOUSEWHEEL: case WM_DROPFILES:
        return SendMessageW(self->window, message, wp, lp);
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

LRESULT CALLBACK App::borderlessTitleProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* self = windowApp(hwnd, message, lp);
    if (!self) return DefWindowProcW(hwnd, message, wp, lp);
    switch (message) {
    case WM_NCHITTEST:
        if (hwnd == self->insideTitle_ && self->borderlessResizeHit({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) != HTCLIENT)
            return HTTRANSPARENT;
        break;
    case WM_MOUSEACTIVATE:
        if (hwnd == self->outsideTitle_) return MA_NOACTIVATE;
        break;
    case WM_SIZE:
        if (const HWND close = GetDlgItem(hwnd, Exit)) {
            const int width = std::min<int>(LOWORD(lp), self->dip(44));
            MoveWindow(close, LOWORD(lp) - width, 0, width, HIWORD(lp), TRUE);
        }
        return 0;
    case WM_SHOWWINDOW:
        if (!wp && self->hovered_ && GetParent(self->hovered_) == hwnd) self->setToolHover(nullptr);
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == Exit && HIWORD(wp) == BN_CLICKED && reinterpret_cast<HWND>(lp) == GetDlgItem(hwnd, Exit)) {
            PostMessageW(self->window, WM_CLOSE, 0, 0);
            return 0;
        }
        break;
    case WM_DRAWITEM:
        if (wp == Exit) {
            const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
            paintBuffered(item.hDC, item.rcItem, [&](HDC target) { self->paintButton(item.hwndItem, target); });
            return TRUE;
        }
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd, &paint);
        self->paintBorderlessTitle(hwnd, dc);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_PRINTCLIENT: self->paintBorderlessTitle(hwnd, reinterpret_cast<HDC>(wp)); return 0;
    case WM_MOUSEMOVE: self->revealBorderlessTitle(); return 0;
    case WM_LBUTTONDOWN: {
        POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ClientToScreen(hwnd, &point);
        self->startWindowDrag(point);
        return 0;
    }
    case WM_LBUTTONDBLCLK:
        self->stopWindowDrag();
        ShowWindow(self->window, IsZoomed(self->window) ? SW_RESTORE : SW_MAXIMIZE);
        return 0;
    case WM_CONTEXTMENU:
    case WM_DROPFILES:
    case WM_MOUSEWHEEL:
        return SendMessageW(self->window, message, wp, lp);
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

} // namespace ippview::viewer
