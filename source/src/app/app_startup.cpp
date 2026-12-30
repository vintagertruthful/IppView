#include "app.h"
#include "localization.h"
#include "ui_font.h"
#include "windows_compat.h"
#include "menu_diagnostics.h"
#include <windowsx.h>
#include <bit>
#include <commctrl.h>
#include <wrl/implements.h>

namespace ippview::viewer {

Paths fileDropPaths(HDROP drop) {
    Paths paths;
    const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
    paths.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        const UINT size = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring value(size + 1, L'\0');
        if (DragQueryFileW(drop, i, value.data(), size + 1)) {
            value.resize(size);
            paths.emplace_back(std::move(value));
        }
    }
    return paths;
}

namespace {
constexpr size_t zoomOutIndex = std::ranges::find(toolbar, ZoomOut, &Tool::command) - toolbar.begin();
constexpr int zoomSliderId = 300;

class FileDropTarget final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IDropTarget> {
public:
    explicit FileDropTarget(App& app) : app_(app) {}

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        auto format = files();
        acceptsFiles_ = data && data->QueryGetData(&format) == S_OK;
        if (acceptsFiles_ && effect && (*effect & DROPEFFECT_COPY)) app_.beginDropHover();
        return DragOver(0, {}, effect);
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        if (!effect) return E_POINTER;
        *effect = acceptsFiles_ ? (*effect & DROPEFFECT_COPY) : DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        acceptsFiles_ = false;
        app_.endDropHover();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        struct HoverScope {
            App& app;
            ~HoverScope() { app.endDropHover(); }
        } hover{app_};
        if (!effect) return E_POINTER;
        const bool copy = (*effect & DROPEFFECT_COPY) != 0;
        *effect = DROPEFFECT_NONE;
        acceptsFiles_ = false;
        if (!data || !copy) return S_OK;
        auto format = files();
        STGMEDIUM medium{};
        const auto received = data->GetData(&format, &medium);
        if (FAILED(received)) return received;
        struct MediumScope {
            STGMEDIUM& medium;
            ~MediumScope() { ReleaseStgMedium(&medium); }
        } scope{medium};
        if (medium.tymed != TYMED_HGLOBAL || !medium.hGlobal) return DV_E_TYMED;
        try {
            auto paths = fileDropPaths(reinterpret_cast<HDROP>(medium.hGlobal));
            if (!paths.empty()) {
                app_.drop(std::move(paths));
                *effect = DROPEFFECT_COPY;
            }
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
        return S_OK;
    }

private:
    static FORMATETC files() { return {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; }

    App& app_;
    bool acceptsFiles_{};
};
} // namespace

void App::prepareStartup(bool startupImage, bool diagnostics, ViewerCpuBudget budget) {
    cpuBudget_ = std::move(budget);
    DWORD_PTR affinity{}, systemAffinity{};
    const auto logicalProcessors = GetProcessAffinityMask(GetCurrentProcess(), &affinity, &systemAffinity) && affinity
        ? static_cast<unsigned>(std::popcount(affinity)) : GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    limitedCpu_ = logicalProcessors > 0 && logicalProcessors <= 4;
    configPath_ = preferencesPath();
    prefs_ = appliedPrefs_ = savedPrefs_ = loadPreferences(configPath_);
    if (prefs_.softwareRendering && graphicsPreference_ == GraphicsPreference::LowPower)
        graphicsPreference_ = GraphicsPreference::Warp;
    // Under a shared quota let the decoder produce a visible frame before
    // the driver consumes the startup budget. Empty windows prewarm below.
    if (startupImage && !limitedCpu_ && graphicsPreference_ == GraphicsPreference::LowPower)
        startGraphics(diagnostics);
}

bool App::init(HINSTANCE instance, bool diagnostics) {
    selectWindowCorners(prefs_.windowCorners);
    setUiLanguage(prefs_.language);
    setMenuDiagnostics(prefs_.menuDiagnostics, configPath_);
    captionPin_ = CreateWindowExW(0, L"BUTTON", tr(L"窗口置顶"), WS_CHILD | WS_TABSTOP | BS_CHECKBOX,
                                 0, 0, 1, 1, window, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(Pin)),
                                 instance, nullptr);
    if (!captionPin_ || !SetWindowSubclass(captionPin_, toolProc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    Button_SetCheck(captionPin_, prefs_.pinned ? BST_CHECKED : BST_UNCHECKED);
    captionMore_ = CreateWindowExW(0, L"BUTTON", tr(L"更多"), WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
                                   0, 0, 1, 1, window, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(CaptionMore)),
                                   instance, nullptr);
    if (!captionMore_ || !SetWindowSubclass(captionMore_, toolProc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    for (size_t i = 0; i < galleryCaption.size(); ++i) {
        const auto& tool = galleryCaption[i];
        galleryButtons_[i] = CreateWindowExW(0, L"BUTTON", tr(tool.name), WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | BS_OWNERDRAW,
                                              0, 0, 1, 1, window, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(tool.command)),
                                              instance, nullptr);
        if (!galleryButtons_[i] || !SetWindowSubclass(galleryButtons_[i], toolProc, 1, reinterpret_cast<DWORD_PTR>(this)))
            return false;
    }
    for (size_t i = 0; i < captionButtons_.size(); ++i) {
        HWND button = CreateWindowExW(0, L"BUTTON", tr(captionNames[i]), WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
                                      0, 0, 1, 1, window, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(captionCommands[i])),
                                      instance, nullptr);
        if (!button || !SetWindowSubclass(button, toolProc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
        captionButtons_[i] = button;
    }
    canvas = CreateWindowExW(WS_EX_CONTROLPARENT, canvasClass, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                            0, 0, 1, 1, window, nullptr, instance, this);
    if (!canvas) return false;
    // The viewer canvas receives shortcuts, while settings and file dialogs keep their text input contexts.
    ImmAssociateContext(window, nullptr);
    ImmAssociateContext(canvas, nullptr);
    firstFrame_ = CreateWindowExW(0, firstFrameClass, nullptr, WS_CHILD,
                                 0, 0, 1, 1, canvas, nullptr, instance, this);
    if (firstFrame_) DragAcceptFiles(firstFrame_, TRUE);
    animationBar_ = std::make_unique<AnimationBar>(window, canvas,
        [this](AnimationAction action, unsigned index) { animationAction(action, index); },
        [this](NavigatorPosition position) {
            if (prefs_.animationBarPosition == position) return;
            prefs_.animationBarPosition = position;
            applySettings();
        });
    animationBar_->placement(prefs_.animationBar, prefs_.animationBarPosition);
    bar_ = CreateWindowExW(WS_EX_CONTROLPARENT, toolbarClass, nullptr,
                           WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                           0, 0, 1, 1, window, nullptr, instance, this);
    if (!bar_) return false;
    const auto createAction = [&](HWND parent, Command id, const wchar_t* label) {
        const HWND button = CreateWindowExW(0, L"BUTTON", tr(label), WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 1, 1, parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance, nullptr);
        if (button) SetWindowSubclass(button, toolProc, 1, reinterpret_cast<DWORD_PTR>(this));
        return button;
    };
    overflowBottom_ = createAction(bar_, BottomOverflow, L"更多");
    overflowAlbum_ = createAction(window, AlbumOverflow, L"更多");
    canvasOpen_ = createAction(canvas, Open, L"打开图片");
    canvasPaste_ = createAction(canvas, PastePicture, L"从剪贴板打开");
    canvasLocate_ = createAction(canvas, FileLocation, L"在资源管理器中定位");
    canvasRead_ = createAction(canvas, LongImageReading, L"长图阅读");
    readingButtons_ = {
        .width = createAction(canvas, ReadingWidthMenu, L"阅读宽度"),
        .lock = createAction(canvas, ReadingLock, L"锁定当前宽度"),
        .borderless = createAction(canvas, Borderless, L"无边框模式"),
        .exit = createAction(canvas, ReadingExit, L"退出长图阅读"),
    };
    visionButtons_ = {createAction(canvas, ScanQr, L"扫描二维码"),
                      createAction(canvas, RecognizeText, L"识别图中文字"),
                      createAction(canvas, PlayLivePhoto, L"LIVE（测试）")};
    folderSortButton_ = createAction(canvas, FolderSortMenu, L"文件夹排序");
    hdrButton_ = createAction(canvas, ToggleHdr, L"HDR");
    const auto tools = readingTools();
    if (std::ranges::find(tools, HWND{}) != tools.end()) return false;
    if (!overflowBottom_ || !overflowAlbum_ || !canvasOpen_ || !canvasPaste_ || !canvasLocate_) return false;
    outsideTitle_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED, borderlessTitleClass, nullptr,
                                    WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1, 1, window, nullptr, instance, this);
    insideTitle_ = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_LAYERED, borderlessTitleClass, nullptr,
                                   WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                   0, 0, 1, 1, window, nullptr, instance, this);
    bottomGrip_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED, borderlessTitleClass, nullptr,
                                  WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1, 1, window, nullptr, instance, this);
    borderlessScroll_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED, borderlessScrollClass,
                                       nullptr, WS_POPUP, 0, 0, 1, 1, window, nullptr, instance, this);
    if (!outsideTitle_ || !insideTitle_ || !bottomGrip_ || !borderlessScroll_) return false;
    for (const int id : std::array<int, 4>{RotateLeft, RotateRight, frameLockButton, frameExitButton}) {
        const auto label = id == RotateLeft ? L"向左旋转" : id == RotateRight ? L"向右旋转" :
                           id == frameLockButton ? L"锁定" : L"退出无边框模式";
        const HWND button = CreateWindowExW(0, L"BUTTON", tr(label),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 1, 1, bottomGrip_,
            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance, nullptr);
        if (!button || !SetWindowSubclass(button, toolProc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    }
    for (HWND title : {outsideTitle_, insideTitle_}) {
        const HWND close = CreateWindowExW(0, L"BUTTON", tr(L"关闭窗口"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                           0, 0, 1, 1, title, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(Exit)),
                                           instance, nullptr);
        if (!close || !SetWindowSubclass(close, toolProc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    }
    if (!usesLegacyWindowChrome()) {
        const COLORREF noBorder = DWMWA_COLOR_NONE;
        DwmSetWindowAttribute(outsideTitle_, DWMWA_BORDER_COLOR, &noBorder, sizeof(noBorder));
        DwmSetWindowAttribute(bottomGrip_, DWMWA_BORDER_COLOR, &noBorder, sizeof(noBorder));
    }
    renderer_ = std::make_unique<Renderer>(canvas, graphicsPreference_);
    if (graphics_) graphics_->bindWindow(window);
    images_ = std::make_unique<ImageWorker>(window, imageReady, decodePreview);
    folders_ = std::make_unique<FolderWorker>(window, folderReady, scanFolder);
    tooltips_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                window, nullptr, instance, nullptr);
    SendMessageW(tooltips_, TTM_SETDELAYTIME, TTDT_INITIAL, 500);
    TOOLINFOW pinTip{sizeof(TOOLINFOW)};
    pinTip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    pinTip.hwnd = window;
    pinTip.uId = reinterpret_cast<UINT_PTR>(captionPin_);
    pinTip.lpszText = const_cast<LPWSTR>(tr(L"窗口置顶"));
    SendMessageW(tooltips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&pinTip));
    pinTip.uId = reinterpret_cast<UINT_PTR>(captionMore_);
    pinTip.lpszText = const_cast<LPWSTR>(tr(L"更多"));
    SendMessageW(tooltips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&pinTip));
    for (size_t i = 0; i < galleryCaption.size(); ++i) {
        pinTip.uId = reinterpret_cast<UINT_PTR>(galleryButtons_[i]);
        pinTip.lpszText = const_cast<LPWSTR>(tr(galleryCaption[i].name));
        SendMessageW(tooltips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&pinTip));
    }
    for (size_t i = 0; i < toolbar.size(); ++i) {
        const Tool& item = toolbar[i];
        HWND button = CreateWindowExW(0, L"BUTTON", tr(item.name), WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS |
                                      BS_OWNERDRAW, 0, 0, 1, 1, bar_,
                                      reinterpret_cast<HMENU>(static_cast<UINT_PTR>(item.command)), instance, nullptr);
        if (!button) return false;
        buttons_[i] = button;
        SetWindowSubclass(button, toolProc, 1, reinterpret_cast<DWORD_PTR>(this));
        TOOLINFOW tip{sizeof(TOOLINFOW)};
        tip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tip.hwnd = bar_;
        tip.uId = reinterpret_cast<UINT_PTR>(button);
        tip.lpszText = const_cast<LPWSTR>(tr(item.name));
        SendMessageW(tooltips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tip));
    }
    zoomSlider_ = CreateWindowExW(0, TRACKBAR_CLASSW, tr(L"缩放滑条"), WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | TBS_NOTICKS,
                                 0, 0, 1, 1, bar_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(zoomSliderId)),
                                 instance, nullptr);
    if (!zoomSlider_ || !SetWindowSubclass(zoomSlider_, zoomSliderProc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    SetWindowPos(zoomSlider_, buttons_[zoomOutIndex], 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SendMessageW(zoomSlider_, TBM_SETRANGEMAX, FALSE, zoomSliderMax);
    SendMessageW(zoomSlider_, TBM_SETLINESIZE, 0, 10);
    SendMessageW(zoomSlider_, TBM_SETPAGESIZE, 0, 50);
    updateShortcutLabels();
    DragAcceptFiles(window, TRUE);
    DragAcceptFiles(canvas, TRUE);
    DragAcceptFiles(bar_, TRUE);
    DragAcceptFiles(outsideTitle_, TRUE);
    DragAcceptFiles(insideTitle_, TRUE);
    DragAcceptFiles(bottomGrip_, TRUE);
    if (const auto target = Microsoft::WRL::Make<FileDropTarget>(*this))
        registeredDropTarget_ = SUCCEEDED(RegisterDragDrop(window, target.Get()));
    navigator_ = std::make_unique<NavigatorWindow>(window, [this](Point target) { seekTarget(target); },
        [this](NavigatorPosition position) { prefs_.navigatorDesktop = position; applySettings(); },
        [this](unsigned position) { prefs_.navigatorDockY = position; applySettings(); });
    thumbnailStrip_ = std::make_unique<ThumbnailStrip>(window, [this] { return collectionSize(); },
        [this](size_t index) { return collectionRequest(index); }, [this](size_t index) {
        if (index >= collectionSize()) return;
        if (index != index_) browseDirection_ = index > index_ ? 1 : -1;
        if (index != index_ || (!hasImage() && !loading_)) openCollectionIndex(index);
    }, [this](POINT point) {
        if (prefs_.animationBar == AnimationBarPlacement::Bottom && prefs_.animationBarOverThumbnails &&
            ScreenToClient(canvas, &point))
            animationBar_->hover({static_cast<float>(point.x), static_cast<float>(point.y)});
    }, [this](const fs::path& path) {
        previewCache_.forgetFile(path);
        if (!loading_ && previewCache_.preloadingFile(path)) cancelPreload();
    });
    dpiChanged();
    SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    updateTheme();
    updateDisplayProfile(true);
    if (prefs_.pinned) SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
    syncButtons();
    if (!diagnostics) SetTimer(window, sourceRevisionTimer, 350, nullptr);
    return true;
}

int App::restoreViewerPlacement(int show) {
    trackViewerPlacement_ = true;
    GetWindowRect(window, &normalWindowBounds_);
    const auto saved = prefs_.viewerPlacement;
    if (!saved) return show;
    const RECT requested{saved->x, saved->y, saved->x + saved->width, saved->y + saved->height};
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromRect(&requested, MONITOR_DEFAULTTONEAREST), &monitor)) return show;
    const auto& work = monitor.rcWork;
    const LONG width = std::min<LONG>(saved->width, work.right - work.left);
    const LONG height = std::min<LONG>(saved->height, work.bottom - work.top);
    normalWindowBounds_ = {std::clamp(requested.left, work.left, work.right - width),
                           std::clamp(requested.top, work.top, work.bottom - height), 0, 0};
    normalWindowBounds_.right = normalWindowBounds_.left + width;
    normalWindowBounds_.bottom = normalWindowBounds_.top + height;
    restoringViewerPlacement_ = true;
    SetWindowPos(window, nullptr, normalWindowBounds_.left, normalWindowBounds_.top, width, height,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    restoringViewerPlacement_ = false;
    if (saved->maximized && (show == SW_SHOWNORMAL || show == SW_SHOW || show == SW_SHOWDEFAULT))
        return SW_SHOWMAXIMIZED;
    return show;
}

void App::saveViewerPlacement() {
    if (!trackViewerPlacement_) return;
    if (!fullscreen_ && !borderless_ && !IsZoomed(window) && !IsIconic(window))
        GetWindowRect(window, &normalWindowBounds_);
    if (IsRectEmpty(&normalWindowBounds_)) return;
    WINDOWPLACEMENT placement{sizeof(placement)};
    if (fullscreen_ || borderless_) placement = placement_;
    else GetWindowPlacement(window, &placement);
    const bool maximized = placement.showCmd == SW_SHOWMAXIMIZED ||
                           (placement.flags & WPF_RESTORETOMAXIMIZED) != 0;
    const auto& rect = normalWindowBounds_;
    prefs_.viewerPlacement = ViewerPlacement{rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, maximized};
    if (savePreferences(configPath_, savedPrefs_, prefs_)) savedPrefs_ = prefs_;
}

Point App::canvasSize() const {
    if (roundedDragCanvasSize_) return *roundedDragCanvasSize_;
    RECT rect{};
    GetClientRect(canvas, &rect);
    return {static_cast<float>(rect.right), static_cast<float>(rect.bottom)};
}

void App::freeFonts() {
    for (HFONT& font : {std::ref(font_), std::ref(titleFont_), std::ref(metaFont_), std::ref(headingFont_)}) {
        if (font) DeleteObject(font);
        font = nullptr;
    }
}

void App::dpiChanged() {
    const UINT dpi = windowDpi(window);
    dpi_ = static_cast<float>(dpi) / 96.0f;
    freeFonts();
    font_ = createUiFont(dip(ui::body));
    titleFont_ = createUiFont(dip(ui::emptyTitle), UiWeight::Bold);
    metaFont_ = createUiFont(dip(ui::meta));
    headingFont_ = createUiFont(dip(ui::heading), UiWeight::Semibold);
    if (tooltips_) SendMessageW(tooltips_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    layout();
}

int App::runMessageLoop() {
    SetFocus(canvas);
    updates_.initialize(configPath_, smoke_);
    scheduleUpdateCheck();
    // File drops can arrive without any DragEnter (WM_DROPFILES). Warm only
    // the device after the empty window is visible, on its actual monitor.
    if (viewerParallelPreview() && current_.empty() && !loading_ && !archiveScanning_ &&
        !renderer_->ready() && graphicsPreference_ == GraphicsPreference::LowPower && IsWindowVisible(window)) {
        try {
            startGraphics();
        } catch (const std::exception&) {
            graphicsPending_ = false;
        }
    }
    MSG message{};
    while (nextMessage(message)) {
        if (message.message == WM_MOUSEMOVE && message.hwnd == canvas && dragging_) {
            DispatchMessageW(&message);
            continue;
        }
        if (compareSdr_ && message.wParam == compareSdr_ &&
            (message.message == WM_KEYUP || message.message == WM_SYSKEYUP)) {
            compareSdr(0);
            continue;
        }
        if (editor_.handle(message) || (settings_ && settings_->handle(message))) continue;
        if ((message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) && key(message)) continue;
        if (ocrPane_.handlePopup(message)) continue;
        if ((message.hwnd == window || IsChild(window, message.hwnd)) && IsDialogMessageW(window, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}

void App::ensureFrameTimer() {
    if (frameTimer_) return;
    frameTimer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                           TIMER_MODIFY_STATE | SYNCHRONIZE));
    if (!frameTimer_) frameTimer_.reset(CreateWaitableTimerW(nullptr, FALSE, nullptr));
}

bool App::nextMessage(MSG& message) {
    using namespace std::chrono;
    // WM_TIMER is limited to 10 ms. Wait for input and a one-shot frame
    // deadline together, falling back to a timed message wait on older builds.
    while (wheelZoom_ || frameZoom_ || panPending_) {
        const auto now = steady_clock::now();
        if (panPending_ && now >= nextPanFrame_) presentPanFrame(now);
        if (frameZoom_ && now >= frameZoom_->next) advanceFrameZoom(now);
        if (wheelZoom_ && now >= wheelZoom_->next) {
            advanceWheelZoom(now);
            invalidateCanvas();
        }
        if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) return message.message != WM_QUIT;
        if (!wheelZoom_ && !panPending_ && !frameZoom_) break; // PeekMessage can dispatch sent messages.
        auto deadline = panPending_ ? nextPanFrame_ : Clock::time_point::max();
        if (wheelZoom_) deadline = std::min(deadline, wheelZoom_->next);
        if (frameZoom_) deadline = std::min(deadline, frameZoom_->next);
        const auto remaining = deadline - steady_clock::now();
        if (remaining <= steady_clock::duration::zero()) continue;
        HANDLE timer = frameTimer_.get();
        LARGE_INTEGER due{};
        due.QuadPart = -ceil<duration<LONGLONG, std::ratio<1, 10000000>>>(remaining).count();
        // Input can wake the loop many times before the same frame is due.
        const bool armed = timer && (armedFrame_ == deadline || SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE));
        if (armed) armedFrame_ = deadline;
        const auto timeout = static_cast<DWORD>(ceil<milliseconds>(remaining).count());
        const auto result = MsgWaitForMultipleObjectsEx(armed ? 1 : 0, armed ? &timer : nullptr,
            armed ? INFINITE : timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (result != WAIT_OBJECT_0 + 1) armedFrame_ = {};
        if (result == WAIT_FAILED) {
            wheelZoom_.reset();
            frameZoom_.reset();
            if (panPending_) presentPanFrame(steady_clock::now());
            invalidateCanvas();
        }
    }
    return GetMessageW(&message, nullptr, 0, 0) > 0;
}

void App::shutdown() {
    if (std::exchange(shuttingDown_, true)) return;
    KillTimer(window, updateStartupTimer);
    KillTimer(window, updatePollTimer);
    updates_.stop();
    endInspector();
    compare_ = {};
    flushProgress();
    wheelZoom_.reset();
    frameZoom_.reset();
    resetLivePhoto();
    liveProbe_.reset();
    liveClip_.reset();
    clearVision();
    qrWorker_.reset();
    ocrWorker_.reset();
    if (registeredDropTarget_) RevokeDragDrop(window);
    thumbnailStrip_.reset();
    settings_.reset();
    animationBar_.reset();
    navigator_.reset();
    details_.reset();
    quickImages_.reset();
    cachedPngWorker_.reset();
    animationWorker_.reset();
    pngCache_.reset();
    diskPreviewWriter_.reset();
    diskRegionWriter_.reset();
    images_.reset();
    graphics_.reset();
    folders_.reset();
    archiveWorker_.reset();
    archiveExtractWorker_.reset();
    exportWorker_.reset();
    rotateSaveWorker_.reset();
    rotateSaveDone_.reset();
    sourceRevisionWorker_.reset();
    webtoon_.reset();
    handoff_.clearWaiting();
    previewCache_.resetCollection();
    if (renderer_) renderer_->clearDetail();
    const auto finalGpuBytes = renderer_ ? renderer_->detailTextureBytes() : 0;
    renderer_.reset();
    clearIppStillDetailCache();
    image_.ippStillSource.reset();
    if (smokeDetailEvents_) fclose(std::exchange(smokeDetailEvents_, nullptr));
    if (smoke_.hold) {
        FILE* report{};
        if (_wfopen_s(&report, smoke_.report.c_str(), L"ab") == 0) {
            fprintf(report, "ippStillFinalCpuBytes=%llu\nippStillFinalNativeBytes=%llu\nippStillFinalGpuBytes=%llu\n",
                    static_cast<unsigned long long>(ippStillCpuBytes_),
                    static_cast<unsigned long long>(ippStillNativeCacheBytes()), static_cast<unsigned long long>(finalGpuBytes));
            fclose(report);
        }
    }
    freeFonts();
    PostQuitMessage(smokeExit);
}

} // namespace ippview::viewer
