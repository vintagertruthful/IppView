#pragma once

#include "chrome_theme.h"
#include "renderer.h"

#include <functional>

namespace ippview {

struct NavigatorPlacement {
    RECT bounds;
    std::optional<RECT> dockArea;
};

std::optional<NavigatorPlacement> navigatorPlacement(HWND owner, NavigatorMode mode,
    std::optional<NavigatorPosition> desktopPosition, unsigned dockY, int width, int height, int gap);

class NavigatorWindow {
public:
    void refreshLanguage();
    void refreshCorners();
    NavigatorWindow(HWND owner, std::function<void(Point)> seek, std::function<void(NavigatorPosition)> moved,
                    std::function<void(unsigned)> dockMoved);
    ~NavigatorWindow();

    void setThumbnail(const PixelBuffer& source);
    const PixelBuffer& thumbnail() const { return thumbnail_; }
    PixelBuffer takeThumbnail() { return std::exchange(thumbnail_, {}); }
    void restoreThumbnail(PixelBuffer thumbnail) { thumbnail_ = std::move(thumbnail); display_ = {}; }
    bool show(const NavigatorPlacement& placement, const Overview& geometry, OverviewStyle style, const View& view);
    void hide();

private:
    HWND owner_, window_{};
    std::function<void(Point)> seek_;
    std::function<void(NavigatorPosition)> moved_;
    std::function<void(unsigned)> dockMoved_;
    PixelBuffer thumbnail_, display_;
    ChromeSurface surface_;
    Overview geometry_{};
    OverviewStyle style_{};
    View orientation_{};
    std::optional<RECT> dockArea_;
    bool moving_{}, seeking_{}, movedPosition_{};
    Point grab_{};

    bool create();
    void prepareThumbnail();
    bool present();
    void paint(HDC dc, const RECT& client);
    void endDrag();
    static LRESULT CALLBACK procedure(HWND, UINT, WPARAM, LPARAM);
};

} // namespace ippview
