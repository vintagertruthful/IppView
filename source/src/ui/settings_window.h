#pragma once

#include "preferences.h"
#include "update_ui.h"

#include <windows.h>
#include <functional>
#include <memory>

namespace ippview {

class SettingsWindow {
public:
    SettingsWindow(Preferences& preferences, const std::filesystem::path& path, std::function<bool()> changed);
    ~SettingsWindow();
    void open(HWND owner, HWND fallbackFocus);
    void openUpdates(HWND owner, HWND fallbackFocus);
    void setUpdateHandler(std::function<void(UpdateAction, HWND)> handler);
    void setUpdateView(const UpdateView& view);
    void update(bool dark, bool highContrast);
    void refreshValues();
    bool handle(MSG& message);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ippview
