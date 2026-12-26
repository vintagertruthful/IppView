#include "app.h"
#include "file_associations.h"
#include "portable_update.h"
#include "windows_compat.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>

namespace {
using namespace ippview;
using namespace ippview::viewer;

std::optional<int> associationCommand(std::wstring_view command) {
    if (command.starts_with(installedFormatsOption)) return applyInstalledFormats(command.substr(installedFormatsOption.size()));
    if (command == L"--register-image-viewer") return registerImageViewer();
    if (command == L"--unregister-image-viewer") return unregisterImageViewer();
    if (command == L"--register-image-viewer-machine") return registerImageViewer(AssociationScope::Machine);
    if (command == L"--unregister-image-viewer-machine") return unregisterImageViewer(AssociationScope::Machine);
    if (command == L"--windows-default-apps") return openDefaultApps(nullptr, hasDefaultAppsRegistration()) ? 0 : 1;
    return {};
}

bool registerWindows(HINSTANCE instance) {
    const auto add = [instance](const wchar_t* name, WNDPROC proc, UINT style, LPCWSTR cursor) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, cursor);
        wc.lpfnWndProc = proc;
        wc.style = style;
        wc.lpszClassName = name;
        if (proc == App::mainProc) {
            wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
            if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
            wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON,
                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
        }
        return RegisterClassExW(&wc) != 0;
    };
    return add(mainClass, App::mainProc, CS_DBLCLKS, IDC_ARROW) &&
           add(canvasClass, App::canvasProc, CS_DBLCLKS, IDC_ARROW) &&
           add(firstFrameClass, App::firstFrameProc, 0, IDC_ARROW) &&
           add(toolbarClass, App::toolbarProc, 0, IDC_ARROW) &&
           add(borderlessTitleClass, App::borderlessTitleProc, CS_DBLCLKS, IDC_SIZEALL);
}

int runViewer(HINSTANCE instance, int show, LaunchOptions options) {
    auto& paths = options.paths;
    const bool diagnostics = !options.smoke.report.empty();
    App app(options.graphics, options.jpegQuarterPreview, options.archivePreRender);
    app.prepareStartup(paths.size() == 1 && !isArchivePath(paths.front()), diagnostics);

    struct BufferScope {
        HRESULT result = BufferedPaintInit();
        ~BufferScope() { if (SUCCEEDED(result)) BufferedPaintUnInit(); }
    } buffered;

    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    if (!registerWindows(instance)) return 2;
    const UINT dpi = systemDpi();
    HWND window = CreateWindowExW(WS_EX_CONTROLPARENT, mainClass, viewerTitle,
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(1040, dpi, 96),
        MulDiv(740, dpi, 96), nullptr, nullptr, instance, &app);
    if (!window) return 2;
    initializeWindowChrome(window, options.legacyChrome);
    if (!app.init(instance, diagnostics)) {
        DestroyWindow(window);
        return 2;
    }
    const int initialShow = diagnostics ? SW_SHOWNOACTIVATE :
                            options.smoke.fourK ? show : app.restoreViewerPlacement(show);
    // A file launch may finish decoding while DWM is still scaling the opening window.
    if (!paths.empty() && initialShow != SW_HIDE && initialShow != SW_SHOWMINIMIZED &&
        initialShow != SW_SHOWMINNOACTIVE && initialShow != SW_MINIMIZE &&
        SetTimer(window, startupTransitionTimer, 400, nullptr)) {
        const BOOL disabled = TRUE;
        if (FAILED(DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED, &disabled, sizeof(disabled))))
            KillTimer(window, startupTransitionTimer);
    }
    ShowWindow(window, initialShow);
    if (diagnostics) app.startSmoke(std::move(options.smoke), paths);
    else {
        if (options.smoke.fourK) app.sizeSmokeCanvas();
        if (paths.size() == 1) app.open(paths.front());
        else if (!paths.empty()) app.drop(std::move(paths));
    }
    return app.runMessageLoop();
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    struct ComScope {
        HRESULT result = OleInitialize(nullptr);
        ~ComScope() { if (SUCCEEDED(result)) OleUninitialize(); }
    } com;
    int count{};
    std::unique_ptr<wchar_t*, decltype(&LocalFree)> arguments(
        CommandLineToArgvW(GetCommandLineW(), &count), LocalFree);
    if (!arguments || count < 1) return 2;
    if (count == 2) {
        if (const auto result = portableUpdateCommand(arguments.get()[1])) return *result;
    }
    if (count == 2 || (count == 3 && std::wstring_view(arguments.get()[2]) == L"--win10-1507")) {
        if (count == 3) forceWindows10Baseline();
        if (const auto result = associationCommand(arguments.get()[1])) return *result;
    }
    auto options = parseLaunchOptions({arguments.get() + 1, static_cast<size_t>(count - 1)});
    arguments.reset();
    if (!options.probe.report.empty())
        return options.paths.size() == 1 && options.validProbe ? probe(options.paths.front(), options.probe) : 2;
    return runViewer(instance, show, std::move(options));
}
