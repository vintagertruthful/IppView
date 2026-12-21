#pragma once

#include "preferences.h"

#include <windows.h>
#include <functional>
#include <memory>

namespace ippview {

class SettingsWindow {
public:
    SettingsWindow(Preferences& preferences, const std::filesystem::path& path, std::function<bool()> changed);
    ~SettingsWindow();
    void open(HWND owner, HWND fallbackFocus);
    void update(bool dark, bool highContrast);
    void refreshValues();
    bool handle(MSG& message);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ippview
