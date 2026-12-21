#pragma once

// Included only by the two pinned libjxl translation units.
#include "lib/jxl/image_ops.h"

namespace jxl::ippview_bands {

constexpr size_t batch = 2;
constexpr size_t retained = batch + 1;

// PreparePipeline allocates its borders synchronously on the calling thread.
// Worker threads use the allocated plane sizes, never this switch.
inline thread_local bool rolling = false;
struct Scope {
    const bool previous = rolling;
    explicit Scope(bool enabled) { rolling = enabled; }
    ~Scope() { rolling = previous; }
};

// Adjacent batches share the last group row. A rectangle crossing the
// wrap point is copied in two pieces, without changing its filter halo.
inline Status copy(const Rect& src, const ImageF& from, const Rect& dst, ImageF* to) {
    if (src.y1() <= from.ysize() && dst.y1() <= to->ysize())
        return CopyImageTo(src, from, dst, to);
    JXL_ENSURE(src.ysize() <= from.ysize() && dst.ysize() <= to->ysize());
    for (size_t i = 0; i < src.ysize();) {
        const size_t sy = (src.y0() + i) % from.ysize();
        const size_t dy = (dst.y0() + i) % to->ysize();
        const size_t rows = std::min({src.ysize() - i, from.ysize() - sy, to->ysize() - dy});
        JXL_RETURN_IF_ERROR(CopyImageTo(Rect(src.x0(), sy, src.xsize(), rows), from,
                                        Rect(dst.x0(), dy, dst.xsize(), rows), to));
        i += rows;
    }
    return true;
}

} // namespace jxl::ippview_bands
