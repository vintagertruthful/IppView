#pragma once
#include <windows.h>
#include <memory>

namespace ippview {

// Only for handles released by CloseHandle.
struct HandleCloser {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
using WinHandle = std::unique_ptr<void, HandleCloser>;

[[nodiscard]] inline WinHandle takeHandle(HANDLE handle) noexcept {
    return WinHandle(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}

} // namespace ippview
