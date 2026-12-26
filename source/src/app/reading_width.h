#pragma once

namespace ippview {

enum class ReadingWidth { Comfortable, Wide, Fit, Actual, Percent, Pixels, WindowPercent };

inline constexpr unsigned maxReadingPercent = 800;
inline constexpr unsigned maxReadingPixels = 16384;
inline constexpr unsigned maxReadingWindowPercent = 100;

} // namespace ippview
