#include "updates.h"
#include "portable_update.h"
#include "preferences.h"
#include "win_handle.h"
#include <shellapi.h>
#include <shlobj.h>
#include <chrono>
#include <ctime>
#include <utility>

namespace ippview::viewer {
namespace {
unsigned nowSeconds() {
    return static_cast<unsigned>(std::time(nullptr));
}

UpdateError downloadPackage(const ReleaseUpdate& release, fs::path& package,
                            const std::atomic_bool& cancel, std::atomic_uint& progress) {
    // Keep a completed download for the user. Never overwrite an earlier copy or
    // run the installer next to unrelated files in the root Downloads directory.
    PWSTR raw{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Downloads, KF_FLAG_CREATE, nullptr, &raw))) return UpdateError::Disk;
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> downloads(raw, CoTaskMemFree);
    GUID id{};
    wchar_t suffix[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, 40)) return UpdateError::Disk;
    const auto folder = fs::path(raw) / (L"IppView " + release.version + L" - " + std::wstring(suffix + 1, 8));
    const auto path = folder / release.name;
    if (path.parent_path() != folder || !CreateDirectoryW(folder.c_str(), nullptr)) return UpdateError::Disk;
    struct EmptyFolder {
        const fs::path& path;
        ~EmptyFolder() { RemoveDirectoryW(path.c_str()); }
    } empty{folder};
    const auto result = downloadGitHubUpdate(release, path, cancel, [&](unsigned n) { progress.store(n); });
    if (result != UpdateError::None) return result;
    package = path;
    return UpdateError::None;
}

UpdateError launchInstaller(HWND owner, const fs::path& file, const ReleaseUpdate& release) {
    // Deny replacement between re-verifying the package and shell activation.
    const auto pin = takeHandle(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!pin || !verifyUpdateFile(file, release.sha256, release.bytes)) return UpdateError::Integrity;
    const auto folder = file.parent_path();
    SHELLEXECUTEINFOW run{sizeof(run)};
    run.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    run.hwnd = owner;
    run.lpFile = file.c_str();
    run.lpDirectory = folder.c_str();
    run.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&run)) return UpdateError::None;
    return GetLastError() == ERROR_CANCELLED ? UpdateError::Cancelled : UpdateError::Busy;
}
} // namespace

UpdateSession::~UpdateSession() { stop(); }

void UpdateSession::initialize(const fs::path& settings, const SmokeOptions& smoke) {
    config_ = settings;
    // preferencesPath() selects <exe>/data/settings.json only for portable.flag.
    view_.portable = settings.parent_path().filename() == L"data";
    diagnostic_ = !smoke.report.empty();
    if (diagnostic_) fixture_ = smoke.update;
}

void UpdateSession::localize() {
    const wchar_t* text = L"";
    switch (error_) {
    case UpdateError::Timeout: text = L"GitHub连接超时，请检查网络配置"; break;
    case UpdateError::Server: text = L"GitHub 暂时无法提供更新，请稍后重试。"; break;
    case UpdateError::Invalid: text = L"无法读取更新信息。"; break;
    case UpdateError::NoPackage: text = L"此版本缺少匹配的更新包。"; break;
    case UpdateError::Disk: text = L"无法写入文件，请检查权限和可用空间。"; break;
    case UpdateError::Integrity: text = L"更新包校验失败，请重新下载。"; break;
    case UpdateError::Blocked: text = L"更新包未通过 Windows 检查。"; break;
    case UpdateError::Busy:
        text = view_.portable ? L"请用普通权限运行，并关闭其他 IppView 窗口。" :
                                L"无法启动更新，请关闭其他 IppView 窗口后重试。";
        break;
    default: break;
    }
    view_.message = tr(text);
}

void UpdateSession::start(UpdateAction action, HWND owner, bool automatic) {
    if (action == UpdateAction::Cancel) {
        if (view_.phase == UpdatePhase::Downloading) cancel_ = true;
        return;
    }
    if (busy()) return;
    if (action == UpdateAction::Skip) {
        if (view_.phase != UpdatePhase::Available) return;
        error_ = UpdateError::None;
        if (setUpdateReminder(config_, view_.skipped ? L"" : view_.version, 0)) {
            view_.skipped = !view_.skipped;
            badge_ = !view_.skipped;
            notify_ = false;
        } else error_ = UpdateError::Disk;
        localize();
        return;
    }
    if (action == UpdateAction::Check) {
        if (automatic && (!canCheckAutomatically() || view_.phase != UpdatePhase::Idle)) return;
        if (view_.phase == UpdatePhase::Ready || applying()) return;
        view_.phase = UpdatePhase::Checking;
        badge_ = false;
    } else if (action == UpdateAction::Download && view_.phase == UpdatePhase::Available) {
        view_.phase = UpdatePhase::Downloading;
        view_.progress = 0;
        badge_ = false;
    } else if (action == UpdateAction::Apply && view_.phase == UpdatePhase::Ready) {
        if (diagnostic_) return;
        view_.phase = UpdatePhase::Applying;
    } else return;

    automatic_ = automatic;
    notify_ = deferred_ = false;
    error_ = UpdateError::None;
    view_.message.clear();
    cancel_ = done_ = false;
    progress_ = 0;
    try {
        worker_ = std::thread([this, action, owner] {
            try { result_ = execute(action, owner); }
            catch (...) { result_ = UpdateError::Disk; }
            done_ = true;
        });
    } catch (...) {
        view_.phase = UpdatePhase::Error;
        error_ = UpdateError::Busy;
        localize();
    }
}

UpdateError UpdateSession::execute(UpdateAction action, HWND owner) {
    if (action == UpdateAction::Check) {
        checked_ = {};
        if (!claimUpdateCheck(config_, nowSeconds(), automatic_) && automatic_) {
            deferred_ = true;
            return UpdateError::Cancelled;
        }
    }
    if (diagnostic_) return simulate(action);
    if (cancel_) return UpdateError::Cancelled;
    if (action == UpdateAction::Check)
        return checkGitHubUpdate(IPPVIEW_VERSION_STRING, view_.portable, cancel_, checked_);
    struct Apartment {
        HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    } apartment;
    if (FAILED(apartment.result)) return UpdateError::Busy;
    if (action == UpdateAction::Download)
        return downloadPackage(release_, package_, cancel_, progress_);
    if (action != UpdateAction::Apply || package_.empty()) return UpdateError::Invalid;
    if (!view_.portable) return launchInstaller(owner, package_, release_);
    if (!verifyUpdateFile(package_, release_.sha256, release_.bytes)) return UpdateError::Integrity;
    return startPortableUpdate(package_, release_.sha256, release_.bytes, release_.version)
        ? UpdateError::None : UpdateError::Busy;
}

// The smoke harness has no network, package path, executable, or apply action.
UpdateError UpdateSession::simulate(UpdateAction action) {
    const unsigned count = action == UpdateAction::Check ? 10 : 100;
    for (unsigned i = 0; i < count; ++i) {
        if (cancel_) return UpdateError::Cancelled;
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        progress_ = i + 1;
    }
    if (fixture_ != SmokeUpdate::Available) return UpdateError::Timeout;
    if (action == UpdateAction::Check) {
        checked_.version = L"0.5.14";
        checked_.notes = L"修复部分渐进式 JPEG 大图无法打开的问题。";
        checked_.bytes = 8700000;
    }
    return UpdateError::None;
}

void UpdateSession::finishCheck() {
    release_ = std::move(checked_);
    view_.version = release_.version;
    view_.notes = diagnostic_ ? tr(release_.notes.c_str()) : release_.notes;
    view_.bytes = release_.bytes;
    view_.skipped = false;
    if (deferred_ || error_ == UpdateError::Cancelled) {
        view_.phase = UpdatePhase::Idle;
        return;
    }
    if (error_ != UpdateError::None) {
        view_.phase = UpdatePhase::Error;
        notify_ = automatic_ && error_ == UpdateError::Timeout;
        return;
    }
    if (release_.version.empty()) {
        view_.phase = UpdatePhase::Current;
        return;
    }
    view_.phase = UpdatePhase::Available;
    const auto reminder = updateReminder(config_);
    view_.skipped = reminder.skipped == view_.version;
    const bool later = reminder.postponed == view_.version && nowSeconds() < reminder.remindAfter;
    badge_ = reminder.enabled && !view_.skipped && !later;
    notify_ = automatic_ && badge_;
}

bool UpdateSession::poll() {
    if (!busy()) return false;
    if (!done_) {
        const auto next = progress_.load();
        if (view_.phase != UpdatePhase::Downloading || view_.progress == next) return false;
        view_.progress = next;
        return true;
    }
    worker_.join();
    error_ = result_;
    if (view_.phase == UpdatePhase::Checking) {
        if (cancel_) error_ = UpdateError::Cancelled;
        finishCheck();
    } else if (view_.phase == UpdatePhase::Downloading) {
        view_.phase = error_ == UpdateError::None ? UpdatePhase::Ready : UpdatePhase::Available;
        view_.progress = error_ == UpdateError::None ? 100 : 0;
    } else if (applying() && error_ != UpdateError::None) {
        view_.phase = error_ == UpdateError::Integrity ? UpdatePhase::Available : UpdatePhase::Ready;
    }
    localize();
    return true;
}

void UpdateSession::postpone() {
    notify_ = false;
    if (setUpdateReminder(config_, view_.version, nowSeconds() + 3 * 86400)) badge_ = false;
    else {
        error_ = UpdateError::Disk;
        localize();
    }
}

void UpdateSession::cancelAutomatic() {
    if (busy() && automatic_) cancel_ = true;
    badge_ = notify_ = false;
}

void UpdateSession::stop() {
    cancel_ = true;
    if (busy()) worker_.join();
}

} // namespace ippview::viewer
