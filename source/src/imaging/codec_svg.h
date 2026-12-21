#pragma once

#include <cstddef>
#include <cstdint>

struct IppViewSvg;

extern "C" {
IppViewSvg* ippview_svg_open(const char* text, std::size_t length, double* width, double* height,
                            bool* usesResvg) noexcept;
bool ippview_svg_render(IppViewSvg* svg, unsigned width, unsigned height, std::uint8_t* pixels,
                        unsigned x, unsigned y, unsigned viewWidth, unsigned viewHeight) noexcept;
void ippview_svg_close(IppViewSvg* svg) noexcept;
}
