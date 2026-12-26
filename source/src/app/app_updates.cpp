#include "app.h"
#include "confirm_removal.h"

namespace ippview::viewer {

void App::scheduleUpdateCheck() {
    using namespace std::chrono;
    KillTimer(window, updateStartupTimer);
    if (!prefs_.autoUpdateCheck || !updates_.canCheckAutomatically() ||
        updates_.view().phase != UpdatePhase::Idle) return;
    if (loading_ || IsIconic(window) || !IsWindowVisible(window)) {
        updateFirstIdle_ = {};
        SetTimer(window, updateStartupTimer, 750, nullptr);
        return;
    }
    const auto now = Clock::now();
    if (updateFirstIdle_ == Clock::time_point{}) updateFirstIdle_ = now;
    const auto remaining = duration_cast<milliseconds>(seconds(5) - (now - updateFirstIdle_)).count();
    if (remaining > 0) {
        SetTimer(window, updateStartupTimer, static_cast<UINT>(remaining), nullptr);
        return;
    }
    updateAction(UpdateAction::Check, window, true);
}

void App::updateAction(UpdateAction action, HWND owner, bool automatic) {
    if (shuttingDown_ || updates_.applying()) return;
    if (action == UpdateAction::Check) KillTimer(window, updateStartupTimer);
    if (action == UpdateAction::Apply) {
        if (updates_.view().phase != UpdatePhase::Ready) return;
        if (exportWorker_ || extractingArchive_) {
            warn(tr(L"请等待文件操作完成后再更新。"));
            return;
        }
        if (!confirmUpdate(owner, darkMode_, highContrast_, updates_.view().portable) ||
            !smoke_.report.empty() || !editor_.confirmClose() || shuttingDown_) return;
    }
    updates_.start(action, owner, automatic);
    if (updates_.applying()) {
        // Keep the session alive until the installer or the portable helper
        // acknowledges launch. A cancelled elevation must leave the viewer open.
        updateOwner_ = owner;
        EnableWindow(owner, FALSE);
        EnableWindow(window, FALSE);
    }
    refreshUpdates();
}

void App::refreshUpdates() {
    if (settings_) settings_->setUpdateView(updates_.view());
    if (const auto gear = GetDlgItem(bar_, Options)) InvalidateRect(gear, nullptr, FALSE);
    if (!updates_.hasNotice()) {
        updateBubble_.hide();
        noticeTick_ = {};
    }
    if (updates_.busy() || updates_.hasNotice()) SetTimer(window, updatePollTimer, 100, nullptr);
    else KillTimer(window, updatePollTimer);
}

void App::layoutUpdateBubble() {
    RECT bounds{};
    if (!updates_.hasNotice() || !GetWindowRect(canvas, &bounds)) return;
    MapWindowPoints(HWND_DESKTOP, window, reinterpret_cast<POINT*>(&bounds), 2);
    if (!borderless_) bounds.bottom = std::min<LONG>(bounds.bottom, toolbarTop_);
    if (thumbnailStripVisible() && !prefs_.pinThumbnails)
        bounds.bottom -= dip(ui::stripHeight);
    updateBubble_.place(window, bounds, dpi_, colors_, font_, headingFont_, highContrast_, updates_.view());
}

void App::updateTick() {
    using namespace std::chrono;
    if (updates_.poll()) {
        if (updateOwner_ && !updates_.busy()) {
            EnableWindow(window, TRUE);
            if (IsWindow(updateOwner_)) EnableWindow(updateOwner_, TRUE);
            updateOwner_ = nullptr;
        }
        refreshUpdates();
        if (updates_.shouldClose()) {
            SendMessageW(window, WM_CLOSE, 0, 0);
            return;
        }
    }
    if (!updates_.hasNotice()) return;
    const bool blocked = fullscreen_ || slideshow_ || menuLoop_ || fileDialogOpen_ || liveVideo_ ||
        IsIconic(window) || !IsWindowVisible(window) || !IsWindowEnabled(window) ||
        (GetActiveWindow() != window && smoke_.report.empty());
    if (blocked || loading_ || liveResize_ || dragging_) {
        if (blocked) updateBubble_.hide();
        noticeTick_ = {};
        SetTimer(window, updatePollTimer, 750, nullptr);
        return;
    }
    const auto now = Clock::now();
    if (noticeTick_ == Clock::time_point{}) {
        noticeLeft_ = seconds(10);
        layoutUpdateBubble();
        SetTimer(window, updatePollTimer, 150, nullptr);
    } else if (!updateBubble_.paused()) {
        noticeLeft_ -= duration_cast<milliseconds>(now - noticeTick_);
    }
    noticeTick_ = now;
    if (noticeLeft_ <= milliseconds::zero()) chooseUpdateBubble(BubbleChoice::Close);
}

void App::chooseUpdateBubble(BubbleChoice choice) {
    const bool retry = updates_.view().phase == UpdatePhase::Error;
    if (updateBubble_.handle() && IsChild(updateBubble_.handle(), GetFocus())) SetFocus(canvas);
    if (choice == BubbleChoice::Later && !retry) updates_.postpone();
    else updates_.dismiss();
    refreshUpdates();
    if (choice == BubbleChoice::Open) {
        openSettings(true);
        if (retry) updateAction(UpdateAction::Check, window);
    }
}

} // namespace ippview::viewer
