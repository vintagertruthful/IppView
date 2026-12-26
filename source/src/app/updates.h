#pragma once
#include "github_update.h"
#include "launch.h"
#include "update_ui.h"
#include <thread>

namespace ippview::viewer {

class UpdateSession {
public:
    ~UpdateSession();
    void initialize(const fs::path& settings, const SmokeOptions& smoke);
    void start(UpdateAction action, HWND owner, bool automatic = false);
    void cancelAutomatic();
    void stop();
    bool poll();
    void postpone();
    void localize();
    bool busy() const { return worker_.joinable(); }
    bool canCheckAutomatically() const { return !diagnostic_ || fixture_ != SmokeUpdate::None; }
    bool applying() const { return view_.phase == UpdatePhase::Applying; }
    bool shouldClose() const { return applying() && !busy(); }
    bool hasBadge() const { return badge_; }
    bool hasNotice() const { return notify_; }
    void dismiss(bool viewed = false) {
        notify_ = false;
        if (viewed) badge_ = false;
    }
    const UpdateView& view() const { return view_; }

private:
    UpdateView view_;
    ReleaseUpdate release_;
    fs::path config_, package_;
    bool diagnostic_{}, automatic_{}, notify_{}, badge_{};
    SmokeUpdate fixture_{};
    UpdateError error_{};
    // UI reads worker results only after joining. Progress and cancellation may cross threads.
    std::thread worker_;
    std::atomic_bool cancel_{}, done_{};
    std::atomic_uint progress_{};
    UpdateError result_{};
    ReleaseUpdate checked_;
    bool deferred_{};

    UpdateError execute(UpdateAction action, HWND owner);
    UpdateError simulate(UpdateAction action);
    void finishCheck();
};

} // namespace ippview::viewer
