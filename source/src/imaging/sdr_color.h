#pragma once

#include <array>
#include <cstdint>

namespace ippview {

float srgbToLinear(float value);
std::array<float, 3> linearPrimariesToSrgb(std::array<float, 3> rgb, unsigned primaries);

// Converts supported RGB CICP signals to the viewer's 8-bit sRGB working space.
class SdrColorTransform {
public:
    bool configure(unsigned primaries, unsigned transfer);
    bool hdr() const { return transfer_ == 16 || transfer_ == 18; }
    unsigned hdrTransfer() const { return hdr() ? transfer_ : 0; }
    std::array<float, 3> linearPixel(unsigned r, unsigned g, unsigned b, unsigned maxCode) const;
    void pixel(unsigned r, unsigned g, unsigned b, unsigned maxCode, std::uint8_t* rgb) const;
    void pngRow(std::uint8_t* rgba, unsigned count, unsigned bits) const;
    static void sceneLinear(float r, float g, float b, std::uint8_t* rgb);

private:
    float decode(unsigned value, unsigned maxCode) const;
    std::array<float, 4097> linear_{};
    std::array<float, 256> linear8_{};
    unsigned primaries_{1}, transfer_{13};
};

} // namespace ippview
