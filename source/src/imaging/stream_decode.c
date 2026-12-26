#include "stream_decode.h"
#include "png_scanlines.h"

#include <jpeglib.h>
#include <jerror.h>
#include <png.h>
#include <process.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#if defined(_M_X64)
#include <emmintrin.h>
#endif

static int allocate_output(struct IppViewStreamImage* image, unsigned width, unsigned height, unsigned max_bytes) {
    if (!width || !height || height > max_bytes / 4 / width) return 0;
    image->width = width;
    image->height = height;
    image->pixels = image->allocate(image->context, (size_t)width * height * 4);
    return image->pixels != NULL;
}

static int preview_buffer(struct IppViewStreamImage* image, unsigned width, unsigned height) {
    double scale = (double)image->limit_width / width;
    double y_scale = (double)image->limit_height / height;
    if (y_scale < scale) scale = y_scale;
    if (scale > 1.0) scale = 1.0;
    const unsigned out_width = (unsigned)(width * scale);
    const unsigned out_height = (unsigned)(height * scale);
    return allocate_output(image, out_width ? out_width : 1, out_height ? out_height : 1, 16u * 1024u * 1024u);
}

static int region_buffer(struct IppViewStreamImage* image, const struct IppViewStreamRegion* region,
                         unsigned width, unsigned height) {
    return region->source_width == width && region->source_height == height &&
           region->x < width && region->y < height && region->width <= width - region->x &&
           region->height <= height - region->y &&
           image->limit_width <= region->width && image->limit_height <= region->height &&
           allocate_output(image, image->limit_width, image->limit_height, IPPVIEW_NATIVE_REGION_BYTE_LIMIT);
}

static unsigned premultiply(unsigned channel, unsigned alpha) { return (channel * alpha + 127) / 255; }

static int opaque_rgba_row(const uint8_t* row, unsigned width) {
    unsigned x = 0;
#if defined(_M_X64)
    const __m128i mask = _mm_set1_epi32((int)0xff000000u);
    for (; width - x >= 4; x += 4) {
        const __m128i pixels = _mm_loadu_si128((const __m128i*)(row + (size_t)x * 4));
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(_mm_and_si128(pixels, mask), mask)) != 0xffff) return 0;
    }
#endif
    for (; x < width; ++x) if (row[(size_t)x * 4 + 3] != 255) return 0;
    return 1;
}

struct ColumnSpan {
    unsigned first, last, first_weight, last_weight;
};

struct PixelDivisor {
    uint32_t value, reciprocal, shift;
};

static struct PixelDivisor pixel_divisor(uint32_t value, unsigned maximum) {
    // For n < 2^31 and 2^shift < value <= 2^(shift+1), rounding the
    // reciprocal up adds less than 1/value to n/value. Its floor is exact.
    if (value <= 1 || (uint64_t)value * maximum + value / 2 > INT32_MAX)
        return (struct PixelDivisor){value, 0, 0};
    unsigned shift = 0;
    while ((2u << shift) < value) ++shift;
    const uint64_t unit = (uint64_t)1 << (32 + shift);
    return (struct PixelDivisor){value, (uint32_t)((unit + value - 1) / value), shift};
}

static __inline unsigned rounded_average(uint32_t sum, struct PixelDivisor divisor) {
    const uint32_t n = sum + divisor.value / 2;
    if (!divisor.reciprocal) return n / divisor.value;
    return (uint32_t)(((uint64_t)n * divisor.reciprocal) >> (32 + divisor.shift));
}

struct RowFilter {
    unsigned y, filled;
    uint32_t* sums;
    uint16_t* horizontal;
    struct ColumnSpan* columns;
    struct PixelDivisor horizontal_divisor, vertical_divisor;
};

// Keep four fractional bits between passes. Both weighted sums fit in uint32_t
// at the decoder's maximum source dimension of 1,048,576 pixels.
enum { samplePrecision = 16 };

static int init_row_filter(struct RowFilter* filter, const struct IppViewStreamImage* image,
                           unsigned width, unsigned height) {
    if (width == image->width && height == image->height) return 1;
    const size_t count = (size_t)image->width * 4;
    filter->horizontal_divisor = pixel_divisor(width, 255 * samplePrecision);
    filter->vertical_divisor = pixel_divisor(height * samplePrecision, 255);
    filter->sums = calloc(count, sizeof(*filter->sums));
    filter->horizontal = malloc(count * sizeof(*filter->horizontal));
    if (width > image->width) {
        filter->columns = malloc((size_t)image->width * sizeof(*filter->columns));
        if (filter->columns) {
            for (unsigned x = 0; x < image->width; ++x) {
                const uint64_t left = (uint64_t)x * width;
                const uint64_t right = left + width - 1;
                filter->columns[x] = (struct ColumnSpan){
                    (unsigned)(left / image->width), (unsigned)(right / image->width),
                    image->width - (unsigned)(left % image->width), (unsigned)(right % image->width) + 1
                };
            }
        }
    }
    return filter->sums && filter->horizontal;
}

#if defined(_M_X64)
static __inline __m128i divide_pixels(__m128i n, __m128i reciprocal, __m128i shift) {
    const __m128i even = _mm_srl_epi64(_mm_mul_epu32(n, reciprocal), shift);
    const __m128i odd = _mm_srl_epi64(_mm_mul_epu32(_mm_srli_si128(n, 4), reciprocal), shift);
    // Each quotient occupies the low half of its 64-bit lane.
    return _mm_or_si128(even, _mm_slli_epi64(odd, 32));
}

static __inline __m128i unpack_pixel(const uint8_t* rgba) {
    int value;
    memcpy(&value, rgba, sizeof(value));
    return _mm_unpacklo_epi8(_mm_cvtsi32_si128(value), _mm_setzero_si128());
}

static __inline __m128i premultiply_rgba_pair(__m128i rgba) {
    const __m128i rgb = _mm_set_epi16(0, -1, -1, -1, 0, -1, -1, -1);
    __m128i alpha = _mm_shufflelo_epi16(rgba, _MM_SHUFFLE(3, 3, 3, 3));
    alpha = _mm_shufflehi_epi16(alpha, _MM_SHUFFLE(3, 3, 3, 3));
    const __m128i product = _mm_add_epi16(_mm_mullo_epi16(rgba, alpha), _mm_set1_epi16(128));
    // This division by 255 has the same rounding as premultiply().
    const __m128i divided = _mm_srli_epi16(_mm_add_epi16(product, _mm_srli_epi16(product, 8)), 8);
    return _mm_or_si128(_mm_and_si128(divided, rgb), _mm_andnot_si128(rgb, rgba));
}

static void filter_rgba_row(struct RowFilter* filter, const struct IppViewStreamImage* image,
                            const uint8_t* row, int opaque) {
    const struct PixelDivisor d = filter->horizontal_divisor;
    const __m128i reciprocal = _mm_set1_epi32((int)d.reciprocal);
    const __m128i shift = _mm_cvtsi32_si128(32 + d.shift);
    const __m128i bias = _mm_set1_epi32((int)(d.value / 2));
    const __m128i zero = _mm_setzero_si128();
    const __m128i width = _mm_set1_epi32((int)image->width);
    for (unsigned x = 0; x < image->width; ++x) {
        const struct ColumnSpan span = filter->columns[x];
        const uint8_t* first = row + (size_t)span.first * 4;
        const uint8_t* last = row + (size_t)span.last * 4;
        int left, right;
        memcpy(&left, first, sizeof(left));
        memcpy(&right, last, sizeof(right));
        const __m128i pair_bytes = _mm_unpacklo_epi32(_mm_cvtsi32_si128(left), _mm_cvtsi32_si128(right));
        __m128i endpoints = _mm_unpacklo_epi8(pair_bytes, zero);
        if (!opaque) endpoints = premultiply_rgba_pair(endpoints);
        const __m128i edges = _mm_unpacklo_epi16(endpoints, _mm_srli_si128(endpoints, 8));
        __m128i weighted = _mm_madd_epi16(edges, _mm_set1_epi32((int)(span.first_weight | (span.last_weight << 16))));
        __m128i inside = zero;
        const uint8_t* src = first + 4;
        for (; last - src >= 8; src += 8) {
            const __m128i bytes = _mm_loadl_epi64((const __m128i*)src);
            __m128i pair = _mm_unpacklo_epi8(bytes, zero);
            if (!opaque) pair = premultiply_rgba_pair(pair);
            inside = _mm_add_epi16(inside, pair);
        }
        inside = _mm_add_epi16(inside, _mm_srli_si128(inside, 8));
        if (src < last) {
            __m128i pixel = unpack_pixel(src);
            if (!opaque) pixel = premultiply_rgba_pair(pixel);
            inside = _mm_add_epi16(inside, pixel);
        }
        weighted = _mm_add_epi32(weighted, _mm_madd_epi16(_mm_unpacklo_epi16(inside, zero), width));
        const __m128i sum = _mm_add_epi32(_mm_slli_epi32(weighted, 4), bias);
        const __m128i rounded = divide_pixels(sum, reciprocal, shift);
        const __m128i bgra = _mm_shufflelo_epi16(_mm_packs_epi32(rounded, zero), _MM_SHUFFLE(3, 0, 1, 2));
        _mm_storel_epi64((__m128i*)(filter->horizontal + (size_t)x * 4), bgra);
    }
}
#endif

static void filter_opaque_row(struct RowFilter* filter, const struct IppViewStreamImage* image,
                              const uint8_t* row, unsigned channels) {
    // Each output interval spans at least two source columns. Apply weights
    // to the boundary pixels and sum any complete pixels between them.
    for (unsigned x = 0; x < image->width; ++x) {
        const struct ColumnSpan span = filter->columns[x];
        const uint8_t* first = row + (size_t)span.first * channels;
        const uint8_t* last = row + (size_t)span.last * channels;
        unsigned blue = 0, green = 0, red = 0;
        for (const uint8_t* src = first + channels; src < last; src += channels) {
            blue += src[2];
            green += src[1];
            red += src[0];
        }
        blue = blue * image->width + first[2] * span.first_weight + last[2] * span.last_weight;
        green = green * image->width + first[1] * span.first_weight + last[1] * span.last_weight;
        red = red * image->width + first[0] * span.first_weight + last[0] * span.last_weight;
        uint16_t* dst = filter->horizontal + (size_t)x * 4;
        dst[0] = (uint16_t)rounded_average(blue * samplePrecision, filter->horizontal_divisor);
        dst[1] = (uint16_t)rounded_average(green * samplePrecision, filter->horizontal_divisor);
        dst[2] = (uint16_t)rounded_average(red * samplePrecision, filter->horizontal_divisor);
        dst[3] = 255 * samplePrecision;
    }
}

static void filter_horizontal_row(struct RowFilter* filter, const struct IppViewStreamImage* image,
                                  const uint8_t* row, unsigned width, unsigned channels) {
    const int opaque = channels == 3 || !image->alpha || opaque_rgba_row(row, width);
#if defined(_M_X64)
    // Signed 16-bit weights and interior channel sums must both fit for PMADDWD.
    if (channels == 4 && filter->columns && width <= INT16_MAX && width <= image->width * 128) {
        filter_rgba_row(filter, image, row, opaque);
        return;
    }
#endif
    if (opaque && filter->columns) {
        filter_opaque_row(filter, image, row, channels);
        return;
    }

    // Each input pixel covers image->width units. Each output pixel is the
    // weighted average over width units, including fractional edge pixels.
    unsigned span = image->width;
    for (unsigned x = 0; x < image->width; ++x) {
        unsigned remaining = width;
        unsigned blue = 0, green = 0, red = 0, opacity = 0;
        while (remaining) {
            const unsigned weight = span < remaining ? span : remaining;
            if (opaque) {
                blue += row[2] * weight;
                green += row[1] * weight;
                red += row[0] * weight;
            } else {
                const unsigned alpha = row[3];
                if (alpha == 255) {
                    blue += row[2] * weight;
                    green += row[1] * weight;
                    red += row[0] * weight;
                } else {
                    blue += premultiply(row[2], alpha) * weight;
                    green += premultiply(row[1], alpha) * weight;
                    red += premultiply(row[0], alpha) * weight;
                }
                opacity += alpha * weight;
            }
            remaining -= weight;
            span -= weight;
            if (!span) {
                row += channels;
                span = image->width;
            }
        }
        uint16_t* dst = filter->horizontal + (size_t)x * 4;
        dst[0] = (uint16_t)rounded_average(blue * samplePrecision, filter->horizontal_divisor);
        dst[1] = (uint16_t)rounded_average(green * samplePrecision, filter->horizontal_divisor);
        dst[2] = (uint16_t)rounded_average(red * samplePrecision, filter->horizontal_divisor);
        dst[3] = opaque ? 255 * samplePrecision : (uint16_t)rounded_average(opacity * samplePrecision, filter->horizontal_divisor);
    }
}

#if defined(_M_X64)
static void filter_vertical_sse2(struct RowFilter* filter, size_t count, unsigned weight, uint8_t* dst) {
    const struct PixelDivisor divider = filter->vertical_divisor;
    const __m128i w = _mm_set1_epi16((short)weight);
    const __m128i reciprocal = _mm_set1_epi32((int)divider.reciprocal);
    const __m128i shift = _mm_cvtsi32_si128(32 + divider.shift);
    const __m128i round = _mm_set1_epi32((int)(divider.value / 2));
    const __m128i zero = _mm_setzero_si128();
    for (size_t i = 0; i < count; i += 4) {
        const __m128i row = _mm_loadl_epi64((const __m128i*)(filter->horizontal + i));
        const __m128i values = _mm_unpacklo_epi16(_mm_mullo_epi16(row, w), _mm_mulhi_epu16(row, w));
        const __m128i sum = _mm_add_epi32(values, _mm_loadu_si128((const __m128i*)(filter->sums + i)));
        if (!dst) {
            _mm_storeu_si128((__m128i*)(filter->sums + i), sum);
            continue;
        }
        const __m128i numerators = _mm_add_epi32(sum, round);
        const __m128i rounded = divide_pixels(numerators, reciprocal, shift);
        const uint32_t pixels = (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(_mm_packs_epi32(rounded, zero), zero));
        memcpy(dst + i, &pixels, sizeof(pixels));
        _mm_storeu_si128((__m128i*)(filter->sums + i), zero);
    }
}
#endif

static void filter_row(struct RowFilter* filter, const struct IppViewStreamImage* image,
                       const uint8_t* row, unsigned width, unsigned height, unsigned channels) {
    if (!filter->horizontal) {
        uint8_t* dst = image->pixels + (size_t)filter->y++ * image->width * 4;
        unsigned x = 0;
#if defined(_M_X64)
        if (channels == 4 && !image->alpha) {
            const __m128i red = _mm_set1_epi32(0x000000ff);
            const __m128i blue = _mm_set1_epi32(0x00ff0000);
            const __m128i keep = _mm_set1_epi32((int)0xff00ff00u);
            for (; width - x >= 4; x += 4, row += 16, dst += 16) {
                const __m128i rgba = _mm_loadu_si128((const __m128i*)row);
                const __m128i rb = _mm_or_si128(_mm_slli_epi32(_mm_and_si128(rgba, red), 16),
                                               _mm_srli_epi32(_mm_and_si128(rgba, blue), 16));
                _mm_storeu_si128((__m128i*)dst, _mm_or_si128(_mm_and_si128(rgba, keep), rb));
            }
        }
#endif
        for (; x < width; ++x, row += channels, dst += 4) {
            const unsigned alpha = channels == 4 ? row[3] : 255;
            dst[0] = (uint8_t)premultiply(row[2], alpha);
            dst[1] = (uint8_t)premultiply(row[1], alpha);
            dst[2] = (uint8_t)premultiply(row[0], alpha);
            dst[3] = (uint8_t)alpha;
        }
        return;
    }
    filter_horizontal_row(filter, image, row, width, channels);
    // The vertical pass follows the same coverage rule, retaining one partial
    // output row while processing the source in scanline order.
    const size_t count = (size_t)image->width * 4;
    unsigned remaining = image->height;
    while (remaining) {
        const unsigned available = height - filter->filled;
        const unsigned weight = available < remaining ? available : remaining;
        remaining -= weight;
        filter->filled += weight;
        uint8_t* dst = NULL;
        if (filter->filled == height) {
            dst = image->pixels + (size_t)filter->y++ * count;
            filter->filled = 0;
        }
#if defined(_M_X64)
        if (weight <= UINT16_MAX && filter->vertical_divisor.reciprocal) {
            filter_vertical_sse2(filter, count, weight, dst);
            continue;
        }
#endif
        if (dst) {
            for (size_t i = 0; i < count; ++i) {
                const unsigned sum = filter->sums[i] + filter->horizontal[i] * weight;
                dst[i] = (uint8_t)rounded_average(sum, filter->vertical_divisor);
                filter->sums[i] = 0;
            }
        } else {
            for (size_t i = 0; i < count; ++i) filter->sums[i] += filter->horizontal[i] * weight;
        }
    }
}

static void release_row_filter(struct RowFilter* filter) {
    free(filter->sums);
    free(filter->horizontal);
    free(filter->columns);
}

static int64_t stream_clock(const void* timing) {
    LARGE_INTEGER value;
    return timing && QueryPerformanceCounter(&value) ? value.QuadPart : 0;
}

enum { rowBandRows = 24 };

struct RowFilterWork {
    HANDLE ready, done, thread;
    struct RowFilter* filter;
    struct IppViewStreamImage* image;
    unsigned width, height, count, first_row;
    size_t row_bytes;
    uint8_t* slots[2];
    unsigned filling, queued;
    int stopping, convert_rows;
    struct IppViewPngTiming* png_timing;
    int64_t* filter_ticks;
    int png;
};

static unsigned __stdcall filter_bands(void* context) {
    struct RowFilterWork* work = context;
    struct IppViewPngTiming* timing = work->png_timing;
    for (;;) {
        WaitForSingleObject(work->ready, INFINITE);
        if (work->stopping) break;
        uint8_t* row = work->slots[work->queued];
        if (work->convert_rows) {
            const int64_t start = stream_clock(timing);
            for (unsigned i = 0; i < work->count; ++i)
                work->image->png_convert_row(work->image->context, row + i * work->row_bytes, work->width, 8);
            if (timing) timing->color_ticks += stream_clock(timing) - start;
        }
        if (work->png && work->image->store_row) {
            const int64_t start = stream_clock(timing);
            for (unsigned i = 0; i < work->count; ++i)
                work->image->store_row(work->image->context, work->first_row + i, row + i * work->row_bytes,
                                       work->row_bytes);
            if (timing) timing->cache_ticks += stream_clock(timing) - start;
        }
        const int64_t start = stream_clock(work->filter_ticks);
        for (unsigned i = 0; i < work->count; ++i, row += work->row_bytes)
            filter_row(work->filter, work->image, row, work->width, work->height, 4);
        if (work->filter_ticks) *work->filter_ticks += stream_clock(work->filter_ticks) - start;
        SetEvent(work->done);
    }
    return 0;
}

static void close_row_worker(struct RowFilterWork* work) {
    if (work->thread) {
        WaitForSingleObject(work->done, INFINITE);
        work->stopping = 1;
        SetEvent(work->ready);
        WaitForSingleObject(work->thread, INFINITE);
        CloseHandle(work->thread);
        work->thread = NULL;
    }
    if (work->ready) CloseHandle(work->ready);
    if (work->done) CloseHandle(work->done);
    free(work->slots[0]);
    free(work->slots[1]);
}

static void start_row_worker(struct RowFilterWork* work, struct RowFilter* filter,
                             struct IppViewStreamImage* image, unsigned width, unsigned height, int png) {
    // Strip workers already run in the background. Don't fan out a second
    // normal-priority filter thread for a single tile.
    if (image->thumbnail) return;
    const unsigned min_threads = png ? 4 : 2;
    const unsigned min_bytes = (png ? 48u : 16u) * 1024u * 1024u;
    if (!filter->horizontal || (uint64_t)width * height * 4 < min_bytes ||
        width > 16384 || GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) <= min_threads) return;
    DWORD_PTR available, system;
    if (GetProcessAffinityMask(GetCurrentProcess(), &available, &system)) {
        for (unsigned i = 0; i < min_threads && available; ++i) available &= available - 1;
        if (!available) return;
    }
    work->png = png;
    work->png_timing = png ? image->png_timing : NULL;
    work->filter_ticks = png ? (image->png_timing ? &image->png_timing->filter_ticks : NULL) :
                               (image->jpeg_timing ? &image->jpeg_timing->filter_ticks : NULL);
    work->filter = filter;
    work->image = image;
    work->width = width;
    work->height = height;
    work->row_bytes = (size_t)width * 4;
    work->slots[0] = malloc(work->row_bytes * rowBandRows);
    work->slots[1] = malloc(work->row_bytes * rowBandRows);
    if (!work->slots[0] || !work->slots[1]) return;
    work->ready = CreateEventW(NULL, FALSE, FALSE, NULL);
    work->done = CreateEventW(NULL, FALSE, TRUE, NULL);
    if (work->ready && work->done)
        work->thread = (HANDLE)_beginthreadex(NULL, 0, filter_bands, work, 0, NULL);
}

static void submit_row_band(struct RowFilterWork* work, unsigned first_row, unsigned count) {
    // The decoder can fill the other slot while the ordered area filter consumes this one.
    WaitForSingleObject(work->done, INFINITE);
    work->count = count;
    work->first_row = first_row;
    work->queued = work->filling;
    work->filling ^= 1;
    SetEvent(work->ready);
}

static void wait_for_row_band(struct RowFilterWork* work) {
    WaitForSingleObject(work->done, INFINITE);
    SetEvent(work->done);
}

struct JpegFileSource {
    struct jpeg_source_mgr source;
    FILE* file;
    int start;
    JOCTET buffer[64 * 1024];
};

static void jpeg_file_init(j_decompress_ptr decoder) {
    ((struct JpegFileSource*)decoder->src)->start = 1;
}

static boolean jpeg_file_fill(j_decompress_ptr decoder) {
    struct JpegFileSource* file = (struct JpegFileSource*)decoder->src;
    size_t count = fread(file->buffer, 1, sizeof(file->buffer), file->file);
    if (!count) {
        if (file->start) ERREXIT(decoder, JERR_INPUT_EMPTY);
        WARNMS(decoder, JWRN_JPEG_EOF);
        file->buffer[0] = 0xff;
        file->buffer[1] = JPEG_EOI;
        count = 2;
    }
    file->source.next_input_byte = file->buffer;
    file->source.bytes_in_buffer = count;
    file->start = 0;
    return TRUE;
}

static void jpeg_file_skip(j_decompress_ptr decoder, long bytes) {
    if (bytes <= 0) return;
    struct jpeg_source_mgr* source = decoder->src;
    while ((size_t)bytes > source->bytes_in_buffer) {
        bytes -= (long)source->bytes_in_buffer;
        jpeg_file_fill(decoder);
    }
    source->next_input_byte += bytes;
    source->bytes_in_buffer -= bytes;
}

static void jpeg_file_term(j_decompress_ptr decoder) { (void)decoder; }

static void jpeg_file_src(j_decompress_ptr decoder, FILE* file) {
    struct JpegFileSource* source = (*decoder->mem->alloc_small)((j_common_ptr)decoder, JPOOL_PERMANENT, sizeof(*source));
    source->file = file;
    source->source = (struct jpeg_source_mgr){NULL, 0, jpeg_file_init, jpeg_file_fill, jpeg_file_skip,
                                             jpeg_resync_to_restart, jpeg_file_term};
    decoder->src = &source->source;
}

struct JpegBand {
    uint64_t offset;
    DWORD stride;
    JDIMENSION height, capacity, max_access;
    JDIMENSION first, count, saved;
    JBLOCKARRAY rows;
    uint8_t* compact;
    JCOEF* dc;
    int dirty;
};

struct JpegStore {
    HANDLE file;  // Borrowed for this decode.
    uint64_t size, next, io_left;
    unsigned memory_left, dc_left, planes;
    int thumbnail_dc;
    struct JpegBand bands[4];
};

struct JpegRead {
    struct jpeg_decompress_struct decoder;
    struct jpeg_error_mgr error;
    jmp_buf recover;
    struct RowFilter filter;
    struct RowFilterWork rows;
    struct JpegStore store;
    JSAMPARRAY scanline;
    int retainable;
};

static void jpeg_cmyk_row(uint8_t* rgba, unsigned width, int inverted, int bgra) {
    for (unsigned x = 0; x < width; ++x, rgba += 4) {
        const unsigned k = inverted ? rgba[3] : 255 - rgba[3];
        const unsigned c = inverted ? rgba[0] : 255 - rgba[0];
        const unsigned m = inverted ? rgba[1] : 255 - rgba[1];
        const unsigned y = inverted ? rgba[2] : 255 - rgba[2];
        rgba[bgra ? 2 : 0] = (uint8_t)((c * k + 127) / 255);
        rgba[1] = (uint8_t)((m * k + 127) / 255);
        rgba[bgra ? 0 : 2] = (uint8_t)((y * k + 127) / 255);
        rgba[3] = 255;
    }
}

static int jpeg_color_row(struct IppViewStreamImage* image, uint8_t* row, unsigned width, int inverted, int bgra) {
    if (image->jpeg_mapped_color) return image->jpeg_convert_cmyk(image->context, row, width, inverted, bgra);
    jpeg_cmyk_row(row, width, inverted, bgra);
    return 1;
}

static void jpeg_failure(j_common_ptr decoder) {
    struct JpegRead* reader = decoder->client_data;
    longjmp(reader->recover, 1);
}

static void jpeg_message(j_common_ptr decoder) {
    (void)decoder;
}

static int jpeg_bgra_rows(j_decompress_ptr decoder, struct IppViewStreamImage* image) {
    for (unsigned y = 0; y < image->height;) {
        if (image->cancelled(image->context)) return 0;
        const unsigned count = image->height - y < rowBandRows ? image->height - y : rowBandRows;
        JSAMPROW rows[rowBandRows];
        for (unsigned i = 0; i < count; ++i) rows[i] = image->pixels + (size_t)(y + i) * image->width * 4;
        const unsigned got = jpeg_read_scanlines(decoder, rows, count);
        if (!got) return 0;
        y += got;
    }
    return 1;
}

static int read_jpeg_bands(struct JpegRead* reader, struct IppViewStreamImage* image,
                           unsigned height, const int64_t setup_start) {
    struct RowFilterWork* work = &reader->rows;
    struct IppViewJpegTiming* timing = image->jpeg_timing;
    if (timing) timing->setup_ticks = stream_clock(timing) - setup_start;
    for (unsigned y = 0; y < height;) {
        if (image->cancelled(image->context)) return 0;
        const unsigned count = height - y < rowBandRows ? height - y : rowBandRows;
        JSAMPROW rows[rowBandRows];
        uint8_t* target = work->slots[work->filling];
        for (unsigned i = 0; i < count; ++i) rows[i] = target + i * work->row_bytes;
        const int64_t start = stream_clock(timing);
        unsigned read = 0;
        while (read < count) {
            const unsigned available = jpeg_read_scanlines(&reader->decoder, rows + read, count - read);
            if (!available) return 0;
            read += available;
        }
        if (timing) timing->scanline_ticks += stream_clock(timing) - start;
        submit_row_band(work, y, count);
        y += count;
    }
    wait_for_row_band(work);
    return !image->cancelled(image->context);
}

struct PushJpegSource {
    struct jpeg_source_mgr manager;
    const struct IppViewJpegSource* input;
    JOCTET buffer[64 * 1024];
};

static void push_jpeg_noop(j_decompress_ptr decoder) { (void)decoder; }

static boolean push_jpeg_fill(j_decompress_ptr decoder) {
    struct PushJpegSource* source = (struct PushJpegSource*)decoder->src;
    const size_t read = source->input->read(source->input->context, source->buffer, sizeof(source->buffer));
    if (!read || read > sizeof(source->buffer)) ERREXIT(decoder, JERR_INPUT_EOF);
    source->manager.next_input_byte = source->buffer;
    source->manager.bytes_in_buffer = read;
    return TRUE;
}

static void push_jpeg_skip(j_decompress_ptr decoder, long length) {
    if (length <= 0) return;
    while ((size_t)length > decoder->src->bytes_in_buffer) {
        length -= (long)decoder->src->bytes_in_buffer;
        push_jpeg_fill(decoder);
    }
    decoder->src->next_input_byte += length;
    decoder->src->bytes_in_buffer -= (size_t)length;
}

static void push_jpeg_source(j_decompress_ptr decoder, const struct IppViewJpegSource* input) {
    struct PushJpegSource* source = (*decoder->mem->alloc_large)((j_common_ptr)decoder,
                                                                JPOOL_PERMANENT, sizeof(*source));
    memset(source, 0, sizeof(*source));
    source->input = input;
    source->manager.init_source = push_jpeg_noop;
    source->manager.fill_input_buffer = push_jpeg_fill;
    source->manager.skip_input_data = push_jpeg_skip;
    source->manager.resync_to_restart = jpeg_resync_to_restart;
    source->manager.term_source = push_jpeg_noop;
    decoder->src = &source->manager;
}

// Only replace libjpeg's virtual coefficient arrays. The underlying pools own
// each resident window, so aborting a scan also releases partially built planes.
static jvirt_barray_ptr jpeg_request_band(j_common_ptr decoder, int pool, boolean pre_zero,
                                         JDIMENSION columns, JDIMENSION height, JDIMENSION max_access) {
    (void)pre_zero;
    struct JpegStore* store = &((struct JpegRead*)decoder->client_data)->store;
    if (pool != JPOOL_IMAGE || store->planes >= 4 || !columns || !height || !max_access ||
        columns > MAXDWORD / sizeof(JBLOCK)) ERREXIT(decoder, JERR_BAD_VIRTUAL_ACCESS);
    const DWORD stride = (DWORD)(columns * sizeof(JBLOCK));
    const uint64_t size = (uint64_t)height * stride;
    if (size > store->size - store->next) ERREXIT(decoder, JERR_BAD_VIRTUAL_ACCESS);
    JDIMENSION capacity = (1u << 20) / stride;
    if (capacity < max_access) capacity = max_access;
    if (store->thumbnail_dc) capacity = (JDIMENSION)((j_decompress_ptr)decoder)->max_v_samp_factor;
    if (capacity > height) capacity = height;
    const uint64_t resident = (uint64_t)capacity * (stride + sizeof(JBLOCKROW)) + 63;
    if (resident > store->memory_left) ERREXIT(decoder, JERR_BAD_VIRTUAL_ACCESS);
    store->memory_left -= (unsigned)resident;
    struct JpegBand* band = &store->bands[store->planes++];
    band->offset = store->next;
    store->next += size;
    band->stride = stride;
    band->height = height;
    band->capacity = capacity;
    band->max_access = max_access;
    band->rows = decoder->mem->alloc_large(decoder, pool, capacity * sizeof(JBLOCKROW));
    uint8_t* data = decoder->mem->alloc_large(decoder, pool, (size_t)capacity * stride + 63);
    data += (64u - ((uintptr_t)data & 63u)) & 63u;
    for (JDIMENSION i = 0; i < capacity; ++i) band->rows[i] = (JBLOCKROW)(data + (size_t)i * stride);
    if (!store->thumbnail_dc) {
        // During the first scan even a detailed photo has only DC terms.
        // A later AC scan can promote each row independently to disk.
        band->compact = decoder->mem->alloc_small(decoder, pool, height);
        memset(band->compact, 0, height);
        const uint64_t dc_bytes = size / DCTSIZE2;
        if (dc_bytes <= store->dc_left) {
            band->dc = malloc((size_t)dc_bytes);
            if (band->dc) store->dc_left -= (unsigned)dc_bytes;
        }
    }
    return (jvirt_barray_ptr)band;
}

static int jpeg_pack_dc(struct JpegBand* band, JDIMENSION row) {
    static const JBLOCK zero = {0};
    const size_t columns = band->stride / sizeof(JBLOCK);
    JCOEF* dc = band->dc ? band->dc + (band->first + row) * columns : NULL;
    for (size_t x = 0; x < columns; ++x) {
        const JCOEF* block = band->rows[row][x];
        if ((!dc && block[0]) || memcmp(block + 1, zero + 1, sizeof(JBLOCK) - sizeof(JCOEF))) return 0;
        if (dc) dc[x] = block[0];
    }
    return 1;
}

static void jpeg_transfer_band(j_common_ptr decoder, struct JpegBand* band, JDIMENSION count, int write) {
    struct JpegStore* store = &((struct JpegRead*)decoder->client_data)->store;
    const uint64_t base = band->offset + (uint64_t)band->first * band->stride;
    const uint64_t span = (uint64_t)count * band->stride;
    if (base > store->size || span > store->size - base || span > store->io_left)
        ERREXIT(decoder, JERR_BAD_VIRTUAL_ACCESS);
    store->io_left -= span;  // Bound logical work even when there is no disk I/O.
    uint8_t* compact = band->compact + band->first;
    if (write) {
        for (JDIMENSION i = 0; i < count; ++i) compact[i] = (uint8_t)jpeg_pack_dc(band, i);
    }
    for (JDIMENSION i = 0; i < count;) {
        if (compact[i]) {
            if (!write) {
                memset(band->rows[i], 0, band->stride);
                if (band->dc) {
                    const size_t columns = band->stride / sizeof(JBLOCK);
                    const JCOEF* dc = band->dc + (band->first + i) * columns;
                    for (size_t x = 0; x < columns; ++x) band->rows[i][x][0] = dc[x];
                }
            }
            ++i;
            continue;
        }
        if (!store->file) ERREXIT(decoder, JERR_TFILE_WRITE);
        const JDIMENSION first = i++;
        while (i < count && !compact[i]) ++i;
        const uint64_t start = base + (uint64_t)first * band->stride;
        const DWORD bytes = (i - first) * band->stride;
        OVERLAPPED position = {0};
        position.Offset = (DWORD)start;
        position.OffsetHigh = (DWORD)(start >> 32);
        DWORD done = 0;
        if (write) {
            if (!WriteFile(store->file, band->rows[first], bytes, &done, &position) || done != bytes)
                ERREXIT(decoder, JERR_TFILE_WRITE);
        } else if (!ReadFile(store->file, band->rows[first], bytes, &done, &position) || done != bytes) {
            ERREXIT(decoder, JERR_TFILE_READ);
        }
    }
}

static JBLOCKARRAY jpeg_access_band(j_common_ptr decoder, jvirt_barray_ptr handle, JDIMENSION first,
                                    JDIMENSION count, boolean writable) {
    struct JpegBand* band = (struct JpegBand*)handle;
    if (!count || count > band->max_access || count > band->capacity ||
        first >= band->height || count > band->height - first)
        ERREXIT(decoder, JERR_BAD_VIRTUAL_ACCESS);
    if (((struct JpegRead*)decoder->client_data)->store.thumbnail_dc) {
        // Without smoothing, output scan 1 consumes and presents one MCU row
        // at a time. Never serve the previous row if the access order changes.
        if (writable) {
            band->first = first;
            band->count = count;
            memset(band->rows[0], 0, (size_t)count * band->stride);
        } else if (first != band->first || count > band->count) {
            ERREXIT(decoder, JERR_BAD_VIRTUAL_ACCESS);
        }
        return band->rows;
    }
    if (first < band->first || first + count > band->first + band->count) {
        if (band->dirty) {
            jpeg_transfer_band(decoder, band, band->count, 1);
            const JDIMENSION end = band->first + band->count;
            if (band->saved < end) band->saved = end;
            band->dirty = 0;
        }
        // A component's first scan fills rows in order. Never read unwritten
        // bytes, including padding at the last MCU and unvisited components.
        if (writable && first > band->saved) ERREXIT(decoder, JERR_BAD_VIRTUAL_ACCESS);
        band->first = first;
        band->count = band->height - first;
        if (band->count > band->capacity) band->count = band->capacity;
        JDIMENSION load = first < band->saved ? band->saved - first : 0;
        if (load > band->count) load = band->count;
        if (load) jpeg_transfer_band(decoder, band, load, 0);
        if (load < band->count) memset(band->rows[load], 0, (size_t)(band->count - load) * band->stride);
    }
    if (writable) band->dirty = 1;
    return band->rows + (first - band->first);
}

static int budget_jpeg_scans(j_decompress_ptr decoder, const struct IppViewStreamImage* image) {
    const uint64_t regular_limit = 48u << 20, large_limit = 256u << 20;
    const uint64_t pixels = (uint64_t)decoder->image_width * decoder->image_height;
    const uint64_t full_output = image->jpeg_full_limit ? pixels * 4 : 0;
    if (full_output > image->jpeg_full_limit || image->cancelled(image->context)) return 0;
    // Even a cropped or scaled decode keeps all coefficients. libjpeg pads
    // each component to complete interleaved MCUs before allocating its rows.
    const unsigned overhead = 8u << 20;  // Decoder pools and sample rows.
    uint64_t bytes = overhead, coefficients = 0;
    for (int i = 0; i < decoder->num_components; ++i) {
        const jpeg_component_info* component = &decoder->comp_info[i];
        const unsigned h = component->h_samp_factor, v = component->v_samp_factor;
        if (!h || !v || h > MAX_SAMP_FACTOR || v > MAX_SAMP_FACTOR) return 0;
        const uint64_t columns = (component->width_in_blocks + h - 1) / h * h;
        const uint64_t rows = (component->height_in_blocks + v - 1) / v * v;
        coefficients += rows * columns * sizeof(JBLOCK);
        bytes += rows * sizeof(JBLOCKROW);
    }
    bytes += coefficients;
    struct JpegStore* store = &((struct JpegRead*)decoder->client_data)->store;
    // At strip sizes the first interleaved DC scan already supplies at
    // least one sample per output pixel. This also applies below 48 MiB.
    const int small_tile = image->limit_width <= decoder->image_width / DCTSIZE &&
                           image->limit_height <= decoder->image_height / DCTSIZE;
    store->thumbnail_dc = image->thumbnail && decoder->progressive_mode &&
        ((small_tile && decoder->Al <= 2) || bytes + full_output > regular_limit) &&
        decoder->comps_in_scan == decoder->num_components &&
        !decoder->Ss && !decoder->Se && !decoder->Ah;
    if (bytes + full_output > regular_limit || store->thumbnail_dc) {
        MEMORYSTATUSEX memory = {0};
        memory.dwLength = sizeof(memory);
        if ((!store->thumbnail_dc && (!image->lock_large || !image->lock_large(image->context))) ||
            image->cancelled(image->context) || !GlobalMemoryStatusEx(&memory)) return 0;
        uint64_t limit = large_limit;
        if (limit > memory.ullAvailPhys / 8) limit = memory.ullAvailPhys / 8;
        if (limit > memory.ullAvailPageFile / 8) limit = memory.ullAvailPageFile / 8;
        if (limit > memory.ullAvailVirtual / 4) limit = memory.ullAvailVirtual / 4;
        if (store->thumbnail_dc || bytes + full_output > limit) {
            if (full_output + overhead >= limit) return 0;
            const uint64_t available = limit - full_output - overhead;
            const unsigned window_limit = (unsigned)(available < (64u << 20) ? available : (64u << 20));
            if (store->thumbnail_dc) {
                decoder->do_block_smoothing = FALSE;
            } else {
                if (!image->open_scratch) return 0;
                store->file = image->open_scratch(image->context, coefficients);
                // If scratch space is unavailable, an exact DC-only image can
                // still finish. The first dense eviction must then fail closed.
                const uint64_t spare = available - window_limit;
                store->dc_left = (unsigned)(spare < (64u << 20) ? spare : (64u << 20));
            }
            store->size = coefficients;
            store->memory_left = window_limit;
            // A refinement pass can read and rewrite a whole component.
            store->io_left = coefficients > (1ull << 30) ? 32 * coefficients : 32ull << 30;
            decoder->mem->request_virt_barray = jpeg_request_band;
            decoder->mem->access_virt_barray = jpeg_access_band;
            bytes = overhead + window_limit;
        }
    }
    decoder->mem->max_memory_to_use = (long)(bytes > regular_limit ? bytes : regular_limit);
    if (image->retain_jpeg_scans && !store->thumbnail_dc) {
        // Keep just this image's working set. Never create a scratch file
        // for caching, or keep one larger than the interactive budget.
        MEMORYSTATUSEX memory = {0};
        memory.dwLength = sizeof(memory);
        const uint64_t dc_bytes = coefficients / DCTSIZE2;
        uint64_t markers = 0;
        for (jpeg_saved_marker_ptr marker = decoder->marker_list; marker; marker = marker->next)
            markers += sizeof(*marker) + (uint64_t)marker->data_length + 64;
        // A 24 MP 4:4:4 image already needs about 140 MiB of coefficients.
        // Use the existing large-decode ceiling with stricter headroom for
        // retention. Don't pin oversized marker payloads with the image.
        const uint64_t resident = bytes + (dc_bytes < store->dc_left ? dc_bytes : store->dc_left) + markers;
        ((struct JpegRead*)decoder->client_data)->retainable =
            markers <= (4u << 20) && resident <= large_limit && store->size <= (2ull << 30) &&
            GlobalMemoryStatusEx(&memory) && memory.dwMemoryLoad < 85 &&
            resident <= memory.ullAvailPhys / 16 && resident <= memory.ullAvailPageFile / 16;
    }
    return 1;
}

static int jpeg_display_row(j_decompress_ptr decoder, JSAMPARRAY row) {
    if (decoder->data_precision == 8) return jpeg_read_scanlines(decoder, row, 1) == 1;
    // alloc_sarray uses the input precision. Pack normalized samples in place
    // before the common color and area filters see this display row.
    J12SAMPARRAY wide = (J12SAMPARRAY)row;
    if (jpeg12_read_scanlines(decoder, wide, 1) != 1) return 0;
    for (size_t i = 0; i < (size_t)decoder->output_width * 4; ++i)
        row[0][i] = (uint8_t)(((unsigned)wide[0][i] * 255 + 2047) / 4095);
    return 1;
}

void ippview_free_jpeg_scans(struct JpegRead* reader) {
    if (!reader) return;
    for (unsigned i = 0; i < reader->store.planes; ++i) free(reader->store.bands[i].dc);
    jpeg_destroy_decompress(&reader->decoder);
    release_row_filter(&reader->filter);
    free(reader);
}

// Buffered-image mode permits another output pass after jpeg_finish_output,
// even if the previous crop ended early. jpeg_crop_scanline changes the
// decoder's geometry, so keep a single full-width row and slice it instead.
static int output_jpeg_region(struct JpegRead* reader, struct IppViewStreamImage* image,
                              const struct IppViewStreamRegion* region) {
    j_decompress_ptr decoder = &reader->decoder;
    if (!reader->scanline)
        reader->scanline = decoder->mem->alloc_sarray((j_common_ptr)decoder, JPOOL_IMAGE, decoder->output_width * 4, 1);
    if (!init_row_filter(&reader->filter, image, region->width, region->height) ||
        !jpeg_start_output(decoder, decoder->input_scan_number)) return 0;
    // All scans have reached EOI; skipping complete MCU rows needs no input.
    if (jpeg_skip_scanlines(decoder, region->y) != region->y) return 0;
    for (unsigned y = 0; y < region->height; ++y) {
        if (image->cancelled(image->context)) break;
        if (!jpeg_read_scanlines(decoder, reader->scanline, 1)) return 0;
        filter_row(&reader->filter, image, reader->scanline[0] + (size_t)region->x * 4,
                   region->width, region->height, 4);
    }
    if (!jpeg_finish_output(decoder) || reader->error.num_warnings) return 0;
    reader->retainable = 1;
    const int ok = reader->filter.y == image->height;
    release_row_filter(&reader->filter);
    reader->filter = (struct RowFilter){0};
    return ok;
}

int ippview_read_jpeg_scans(struct JpegRead* reader, struct IppViewStreamImage* image,
                           const struct IppViewStreamRegion* region) {
    if (!reader->retainable || !region ||
        !region_buffer(image, region, reader->decoder.image_width, reader->decoder.image_height)) return 0;
    // A codec error leaves the pass unusable. Cancellation between rows
    // still closes it normally, allowing the next generation to start.
    reader->retainable = 0;
    if (setjmp(reader->recover)) return 0;
    return output_jpeg_region(reader, image, region);
}

static int read_jpeg(FILE* file, const uint8_t* bytes, unsigned long byteCount,
                     struct IppViewStreamImage* image, const struct IppViewStreamRegion* region,
                     const struct IppViewJpegSource* input) {
    struct IppViewJpegTiming* timing = image->jpeg_timing;
    const int64_t setup_start = stream_clock(timing);
    struct JpegRead* reader = calloc(1, sizeof(*reader));
    if (!reader) return 0;
    struct jpeg_decompress_struct* decoder = &reader->decoder;
    decoder->err = jpeg_std_error(&reader->error);
    reader->error.error_exit = jpeg_failure;
    reader->error.output_message = jpeg_message;
    decoder->client_data = reader;
    // Only heap state is used for cleanup across libjpeg's longjmp.
    volatile int ok = 0;
    if (setjmp(reader->recover)) goto cleanup;
    jpeg_create_decompress(decoder);
    if (input) push_jpeg_source(decoder, input);
    else if (bytes) jpeg_mem_src(decoder, bytes, byteCount);
    else jpeg_file_src(decoder, file);
    if (image->jpeg_start_cmyk) jpeg_save_markers(decoder, JPEG_APP0 + 2, 0xffff);
    jpeg_read_header(decoder, TRUE);
    // Only the header's APP2 markers are used for color management. Later
    // markers must not grow a buffered decoder beyond its retention budget.
    if (image->jpeg_start_cmyk && image->retain_jpeg_scans)
        jpeg_save_markers(decoder, JPEG_APP0 + 2, 0);
    image->jpeg_progressive = decoder->progressive_mode;
    if (image->jpeg_full_limit && !image->jpeg_progressive) goto cleanup;
    const int cmyk = decoder->jpeg_color_space == JCS_CMYK || decoder->jpeg_color_space == JCS_YCCK;
    const int wide = decoder->data_precision == 12 && decoder->progressive_mode;
    const int multiscans = jpeg_has_multiple_scans(decoder);
    if (image->jpeg_quick_only && (multiscans || cmyk)) goto cleanup;
    // Retain the bounded WIC path for non-progressive variants.
    if (!decoder->progressive_mode && (cmyk || multiscans) && !region &&
        (uint64_t)decoder->image_width * decoder->image_height * 4 <= IPPVIEW_WIC_SOURCE_BYTE_LIMIT) goto cleanup;
    if (cmyk && image->jpeg_start_cmyk) {
        JOCTET* profile = NULL;
        unsigned size = 0;
        if (jpeg_read_icc_profile(decoder, &profile, &size)) {
            image->jpeg_mapped_color = image->jpeg_start_cmyk(image->context, profile, size);
            free(profile);
            if (!image->jpeg_mapped_color) goto cleanup;
        }
    }
    if (cmyk && image->color_profile && !image->jpeg_mapped_color) goto cleanup;
    if ((!wide && decoder->data_precision != 8) ||
        (!cmyk && decoder->jpeg_color_space != JCS_RGB && decoder->jpeg_color_space != JCS_YCbCr &&
         decoder->jpeg_color_space != JCS_GRAYSCALE)) goto cleanup;
    const int full = image->jpeg_full_limit != 0;
    if (full && (region || image->jpeg_quarter_preview || image->limit_width != decoder->image_width ||
                 image->limit_height != decoder->image_height)) goto cleanup;
    if (multiscans) {
        decoder->buffered_image = TRUE;
        if (!budget_jpeg_scans(decoder, image)) goto cleanup;
    }
    const int direct_preview = !cmyk && !region && !multiscans && image->jpeg_quarter_preview;
    const int direct_region = region && image->limit_width == region->width && image->limit_height == region->height;
    const int reusable = reader->retainable && decoder->progressive_mode && !wide && !cmyk && !full && !input;
    decoder->out_color_space = cmyk ? JCS_CMYK : (direct_preview || (direct_region && !reusable)) ? JCS_EXT_BGRA : JCS_EXT_RGBA;
    decoder->scale_num = 1;
    decoder->scale_denom = 1;
    int fit_from_source = 0;
    if (full) {
        if (!allocate_output(image, decoder->image_width, decoder->image_height, image->jpeg_full_limit)) goto cleanup;
    } else if (region) {
        if (!region_buffer(image, region, decoder->image_width, decoder->image_height)) goto cleanup;
    } else if (direct_preview) {
        decoder->scale_denom = 4;
    } else {
        const double x_scale = (double)image->limit_width / decoder->image_width;
        const double y_scale = (double)image->limit_height / decoder->image_height;
        const double scale = x_scale < y_scale ? x_scale : y_scale;
        const double finer_scale_limit = 0.33;
        // Use the half-size IDCT for fitted previews with room for area filtering.
        // Keep the more conservative threshold for the smaller IDCT sizes.
        fit_from_source = scale > finer_scale_limit && scale <= 0.40;
        if (fit_from_source) decoder->scale_denom = 2;
        while (decoder->scale_denom < 8 && scale <= finer_scale_limit / decoder->scale_denom)
            decoder->scale_denom *= 2;
    }
    int direct_fit = full && !cmyk && !wide;
    if (!full && !region && !direct_preview) {
        jpeg_calc_output_dimensions(decoder);
        // Reduced IDCT rounds odd dimensions up. Preserve the dimensions used by the fit filter.
        const unsigned fit_width = fit_from_source ? decoder->image_width : decoder->output_width;
        const unsigned fit_height = fit_from_source ? decoder->image_height : decoder->output_height;
        if (!preview_buffer(image, fit_width, fit_height)) goto cleanup;
        direct_fit = !cmyk && !multiscans && image->width == decoder->output_width && image->height == decoder->output_height;
    }
    if (direct_fit) decoder->out_color_space = JCS_EXT_BGRA;
    // Buffered output keeps its original IDCT scale. For a foreground
    // half-size fit, filter full-resolution rows into the same preview
    // buffer so the first zoom can use the scans too. Keep reduced IDCT
    // for larger or scratch-backed images to protect first presentation.
    if (reusable && decoder->scale_denom == 2 && !reader->store.size &&
        (uint64_t)decoder->image_width * decoder->image_height <= 32u * 1024 * 1024)
        decoder->scale_denom = 1;
    const int retain = reusable && decoder->scale_denom == 1;
    if (!jpeg_start_decompress(decoder)) goto cleanup;
    if (reader->store.thumbnail_dc) {
        if (!jpeg_start_output(decoder, 1)) goto cleanup;
    } else if (multiscans) {
        // Consume MCU rows cooperatively so changing images can cancel the coefficient pass.
        while (!jpeg_input_complete(decoder)) {
            if (image->cancelled(image->context) || jpeg_consume_input(decoder) == JPEG_SUSPENDED ||
                decoder->input_scan_number > 256 || reader->error.num_warnings) goto cleanup;
        }
        if (retain && region) {
            ok = output_jpeg_region(reader, image, region);
            goto cleanup;
        }
        if (!jpeg_start_output(decoder, decoder->input_scan_number)) goto cleanup;
    }
    if (direct_preview || direct_fit) {
        if (direct_preview && !allocate_output(image, decoder->output_width, decoder->output_height, 16u * 1024u * 1024u))
            goto cleanup;
        if (timing) timing->setup_ticks = stream_clock(timing) - setup_start;
        const int64_t rows_start = stream_clock(timing);
        if (!jpeg_bgra_rows(decoder, image)) goto cleanup;
        ok = (!multiscans || jpeg_finish_output(decoder)) && jpeg_finish_decompress(decoder) &&
             !reader->error.num_warnings;
        if (timing) timing->scanline_ticks = stream_clock(timing) - rows_start;
        goto cleanup;
    }

    JDIMENSION left = 0;
    if (region) {
        // Retain neighbouring chroma samples at artificial crop boundaries.
        const unsigned halo = MAX_SAMP_FACTOR * DCTSIZE;
        const unsigned right = region->x + region->width;
        const unsigned remaining = decoder->output_width - right;
        left = region->x > halo ? region->x - halo : 0;
        JDIMENSION crop_width = right + (remaining < halo ? remaining : halo) - left;
        if (wide) jpeg12_crop_scanline(decoder, &left, &crop_width);
        else jpeg_crop_scanline(decoder, &left, &crop_width);
    }

    const unsigned width = region ? region->width : decoder->output_width;
    const unsigned height = region ? region->height : decoder->output_height;
    if (!direct_region && !init_row_filter(&reader->filter, image, width, height)) goto cleanup;
    const unsigned channels = 4;
    JSAMPARRAY row = (*decoder->mem->alloc_sarray)((j_common_ptr)decoder, JPOOL_IMAGE,
                                                  decoder->output_width * channels, 1);
    size_t offset = 0;
    if (region) {
        offset = (size_t)(region->x - left) * channels;
        while (decoder->output_scanline < region->y) {
            if (image->cancelled(image->context)) goto cleanup;
            const unsigned remaining = region->y - decoder->output_scanline;
            const unsigned rows = remaining < 128 ? remaining : 128;
            if ((wide ? jpeg12_skip_scanlines(decoder, rows) : jpeg_skip_scanlines(decoder, rows)) != rows) goto cleanup;
        }
    }
    if (direct_region) {
        const size_t stride = (size_t)width * 4;
        for (unsigned y = 0; y < height; ++y) {
            if (image->cancelled(image->context) || !jpeg_display_row(decoder, row)) goto cleanup;
            if (cmyk && !jpeg_color_row(image, row[0] + offset, width, decoder->saw_Adobe_marker, 1)) goto cleanup;
            memcpy(image->pixels + y * stride, row[0] + offset, stride);
        }
        ok = !reader->error.num_warnings;
        goto cleanup;
    }
    if (!region && !cmyk && (!multiscans || retain))
        start_row_worker(&reader->rows, &reader->filter, image, width, height, 0);
    if (reader->rows.thread) {
        if (!read_jpeg_bands(reader, image, height, setup_start)) goto cleanup;
    } else if (timing) {
        timing->setup_ticks = stream_clock(timing) - setup_start;
        int64_t start = stream_clock(timing);
        for (unsigned source_y = 0; source_y < height; ++source_y) {
            if (image->cancelled(image->context) || !jpeg_display_row(decoder, row)) goto cleanup;
            const int64_t decoded = stream_clock(timing);
            if (cmyk && !jpeg_color_row(image, row[0] + offset, width, decoder->saw_Adobe_marker, 0)) goto cleanup;
            filter_row(&reader->filter, image, row[0] + offset, width, height, channels);
            const int64_t filtered = stream_clock(timing);
            timing->scanline_ticks += decoded - start;
            timing->filter_ticks += filtered - decoded;
            start = filtered;
        }
    } else {
        for (unsigned source_y = 0; source_y < height; ++source_y) {
            if (image->cancelled(image->context) || !jpeg_display_row(decoder, row)) goto cleanup;
            if (cmyk && !jpeg_color_row(image, row[0] + offset, width, decoder->saw_Adobe_marker, 0)) goto cleanup;
            filter_row(&reader->filter, image, row[0] + offset, width, height, channels);
        }
    }
    ok = reader->filter.y == image->height &&
         (region || reader->store.thumbnail_dc ||
          ((!multiscans || jpeg_finish_output(decoder)) && (retain || jpeg_finish_decompress(decoder)))) &&
         !reader->error.num_warnings;
cleanup:
    if (ok) {
        image->jpeg_direct_preview = image->jpeg_quarter_preview && decoder->scale_denom == 4 &&
                                     decoder->out_color_space == JCS_EXT_BGRA && !region;
        if (timing) {
            timing->scale_denominator = decoder->scale_denom;
            timing->direct_preview = image->jpeg_direct_preview;
        }
    }
    close_row_worker(&reader->rows);
    if (ok && retain) {
        // No input is needed after EOI. Drop pointers into the preview's
        // temporary FILE / memory source before handing off to the worker.
        decoder->src = NULL;
        reader->rows = (struct RowFilterWork){0};
        release_row_filter(&reader->filter);
        reader->filter = (struct RowFilter){0};
        *image->retain_jpeg_scans = reader;
    } else ippview_free_jpeg_scans(reader);
    return ok;
}

int ippview_read_jpeg_stream(const struct IppViewJpegSource* input, struct IppViewStreamImage* image) {
    return read_jpeg(NULL, NULL, 0, image, NULL, input);
}

int ippview_read_jpeg(FILE* file, struct IppViewStreamImage* image, const struct IppViewStreamRegion* region) {
    return read_jpeg(file, NULL, 0, image, region, NULL);
}

int ippview_read_jpeg_memory(const uint8_t* bytes, size_t size, struct IppViewStreamImage* image,
                            const struct IppViewStreamRegion* region) {
    if (!bytes || !size || size > MAXDWORD) return 0;
    return read_jpeg(NULL, bytes, (unsigned long)size, image, region, NULL);
}

static void png_failure(png_structp png, png_const_charp message) {
    (void)message;
    png_longjmp(png, 1);
}

static void png_warning_message(png_structp png, png_const_charp message) {
    (void)png;
    (void)message;
}

struct PngRead {
    uint8_t* row;
    uint8_t* staging;
    struct RowFilter filter;
    struct RowFilterWork filter_work;
    struct PngScanlines* scanlines;
};

// Adam7 passes 1–6 contain only even source rows. Pass 7 delivers every odd
// row in order, so it can be filtered immediately next to its even neighbour.
// On disk each pass occupies one contiguous range of cropped RGBA samples.
struct Adam7Pass {
    unsigned x, step;
    DWORD bytes;
    uint64_t offset;
};

static void scatter_adam7_row(uint8_t* dest, const uint8_t* samples, const struct Adam7Pass* pass) {
    size_t x = pass->x;
    for (size_t i = 0; i < pass->bytes; i += 4, x += pass->step)
        memcpy(dest + x * 4, samples + i, 4);
}

static void convert_adam7_row(struct IppViewStreamImage* image, uint8_t* row, unsigned count,
                               unsigned bits, unsigned y, unsigned start, unsigned step) {
    if (image->png_capture_row) image->png_capture_row(image->context, row, count, bits, y, start, step);
    if (image->png_color_mode == IPPVIEW_PNG_COLOR_CONVERT)
        image->png_convert_row(image->context, row, count, bits);
}

static int load_adam7_row(HANDLE file, struct Adam7Pass* passes, unsigned y, size_t stride,
                          uint8_t* samples, uint8_t* dest) {
    size_t filled = 0;
    for (int p = 0; p < 6; ++p) {
        struct Adam7Pass* pass = &passes[p];
        if (!pass->bytes || y % PNG_PASS_ROW_OFFSET(p) != PNG_PASS_START_ROW(p)) continue;
        OVERLAPPED position = {0};
        position.Offset = (DWORD)pass->offset;
        position.OffsetHigh = (DWORD)(pass->offset >> 32);
        DWORD got = 0;
        if (!ReadFile(file, samples, pass->bytes, &got, &position) || got != pass->bytes) return 0;
        scatter_adam7_row(dest, samples, pass);
        pass->offset += got;
        filled += got;
    }
    return filled == stride;
}

static int read_adam7(png_structp png, struct PngRead* reader, struct IppViewStreamImage* image,
                      unsigned width, unsigned height, unsigned decoded_bits, const struct IppViewStreamRegion* region) {
    const unsigned left = region ? region->x : 0;
    const unsigned top = region ? region->y : 0;
    const unsigned output_width = region ? region->width : width;
    const unsigned rows = region ? region->height : height;
    const unsigned right = left + output_width;
    const unsigned bottom = top + rows;
    const size_t stride = (size_t)output_width * 4;
    const unsigned even_rows = (bottom + 1) / 2 - (top + 1) / 2;
    const uint64_t bytes = (uint64_t)even_rows * stride;
    uint8_t* target = !region && image->target_image ? image->target_image(image->context, width, height) : NULL;
    HANDLE file = NULL;
    if (!target && bytes) {
        MEMORYSTATUSEX memory = {0};
        memory.dwLength = sizeof(memory);
        if (bytes <= (64u << 20) && GlobalMemoryStatusEx(&memory) && bytes <= memory.ullAvailPhys / 8 &&
            bytes <= memory.ullAvailPageFile / 8 && bytes <= memory.ullAvailVirtual / 4)
            reader->staging = malloc((size_t)bytes);
        if (!reader->staging) {
            if (bytes > (2ull << 30) || !image->lock_large || !image->open_scratch ||
                !image->lock_large(image->context) || image->cancelled(image->context)) return 0;
            file = image->open_scratch(image->context, bytes);
            if (!file) return 0;
            reader->staging = malloc(stride);
            if (!reader->staging) return 0;
        }
    }

    struct Adam7Pass passes[6] = {0};
    uint64_t written = 0;
    for (int p = 0; p < 6; ++p) {
        const unsigned count = PNG_PASS_COLS(width, p);
        if (!count) continue;
        const unsigned start = PNG_PASS_START_COL(p);
        const unsigned step = PNG_PASS_COL_OFFSET(p);
        const unsigned first = left > start ? (left - start + step - 1) / step : 0;
        const unsigned x = start + first * step;
        struct Adam7Pass* pass = &passes[p];
        pass->x = x - left;
        pass->step = step;
        pass->bytes = x < right ? ((right - x + step - 1) / step) * 4 : 0;
        pass->offset = written;
        for (unsigned y = PNG_PASS_START_ROW(p); y < height; y += PNG_PASS_ROW_OFFSET(p)) {
            if (image->cancelled(image->context)) return 0;
            png_read_row(png, reader->row, NULL);
            if (y < top || y >= bottom || !pass->bytes) continue;
            convert_adam7_row(image, reader->row, count, decoded_bits, y, start, step);
            const uint8_t* samples = reader->row + (size_t)first * 4;
            if (file) {
                DWORD done = 0;
                if (pass->bytes > bytes - written ||
                    !WriteFile(file, samples, pass->bytes, &done, NULL) || done != pass->bytes) return 0;
                written += done;
            } else {
                uint8_t* dest = target ? target + y * stride : reader->staging + (y - top) / 2 * stride;
                scatter_adam7_row(dest, samples, pass);
            }
        }
    }
    if (file && written != bytes) return 0;

    for (unsigned y = 0; y < height; ++y) {
        if (image->cancelled(image->context)) return 0;
        if (y & 1) png_read_row(png, reader->row, NULL);
        if (y < top || y >= bottom) continue;
        const uint8_t* scanline;
        if (y & 1) {
            convert_adam7_row(image, reader->row, width, decoded_bits, y, 0, 1);
            scanline = reader->row + (size_t)left * 4;
            if (target) memcpy(target + y * stride, scanline, stride);
        } else if (file) {
            if (!load_adam7_row(file, passes, y, stride, reader->row, reader->staging)) return 0;
            scanline = reader->staging;
        } else {
            scanline = target ? target + y * stride : reader->staging + (y - top) / 2 * stride;
        }
        if (!region && image->store_row) image->store_row(image->context, y, scanline, stride);
        if (!image->collect_rows_only) filter_row(&reader->filter, image, scanline, output_width, rows, 4);
    }
    png_read_end(png, NULL);
    return image->collect_rows_only || reader->filter.y == image->height;
}

struct PngMemory { const uint8_t* bytes; size_t remaining; };

static void read_png_memory(png_structp png, png_bytep out, png_size_t count) {
    struct PngMemory* source = png_get_io_ptr(png);
    if (count > source->remaining) png_error(png, "Incomplete PNG data");
    memcpy(out, source->bytes, count);
    source->remaining -= count;
    source->bytes += count;
}

static int read_png(FILE* file, struct PngMemory* memory, struct IppViewStreamImage* image,
                    const struct IppViewStreamRegion* region, int parallel_inflate) {
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, png_failure, png_warning_message);
    if (!png) return 0;
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, NULL, NULL);
        return 0;
    }
    struct PngRead* const reader = calloc(1, sizeof(*reader));
    if (!reader) {
        png_destroy_read_struct(&png, &info, NULL);
        return 0;
    }
    volatile int ok = 0;
    if (setjmp(png_jmpbuf(png))) goto cleanup;
    if (memory) png_set_read_fn(png, memory, read_png_memory);
    else png_init_io(png, file);
    png_set_user_limits(png, 1048576, 1048576);
    png_set_chunk_malloc_max(png, 1024 * 1024);
    png_read_info(png, info);
    const unsigned width = png_get_image_width(png, info);
    const unsigned height = png_get_image_height(png, info);
    const int color = png_get_color_type(png, info);
    const int bits = png_get_bit_depth(png, info);
    const int interlaced = png_get_interlace_type(png, info) == PNG_INTERLACE_ADAM7;
#ifdef PNG_READ_cICP_SUPPORTED
    png_byte primaries, transfer, matrix, range;
    if (image->png_start_color && png_get_cICP(png, info, &primaries, &transfer, &matrix, &range))
        image->png_color_mode = image->png_start_color(image->context, primaries, transfer, matrix, range);
#endif
    if (image->png_color_mode == IPPVIEW_PNG_COLOR_NONE && !image->color_profile && !image->png_allow_unmanaged &&
        (png_get_valid(png, info, PNG_INFO_iCCP) || (!png_get_valid(png, info, PNG_INFO_sRGB) &&
         png_get_valid(png, info, PNG_INFO_gAMA | PNG_INFO_cHRM)))) goto cleanup;
#ifdef PNG_READ_eXIf_SUPPORTED
    png_uint_32 exif_size = 0;
    png_bytep exif = NULL;
    if (!region && image->png_read_orientation && png_get_eXIf_1(png, info, &exif_size, &exif))
        image->png_read_orientation(image, exif, exif_size, width, height);
#endif
    if (image->png_begin_capture && image->png_color_mode == IPPVIEW_PNG_COLOR_CONVERT)
        image->png_begin_capture(image, width, height);
    image->alpha = (color & PNG_COLOR_MASK_ALPHA) || png_get_valid(png, info, PNG_INFO_tRNS);
    const unsigned decoded_bits = bits == 16 && image->png_color_mode == IPPVIEW_PNG_COLOR_CONVERT ? 16 : 8;
    if (bits == 16 && decoded_bits == 8) png_set_scale_16(png);
    if (color == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (color == PNG_COLOR_TYPE_GRAY && bits < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (color == PNG_COLOR_TYPE_GRAY || color == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(png);
    if (!image->alpha) png_set_add_alpha(png, decoded_bits == 16 ? 65535 : 255, PNG_FILLER_AFTER);
    png_read_update_info(png, info);
    const size_t raw_stride = (size_t)width * (decoded_bits / 2);
    if (png_get_rowbytes(png, info) != raw_stride) goto cleanup;
    const unsigned source_width = region ? region->width : width;
    const unsigned source_height = region ? region->height : height;
    if (image->collect_rows_only) {
        if (region || !image->store_row) goto cleanup;
    } else {
        if (region ? !region_buffer(image, region, width, height) : !preview_buffer(image, width, height)) goto cleanup;
        if (!init_row_filter(&reader->filter, image, source_width, source_height)) goto cleanup;
    }
    reader->row = malloc(raw_stride);
    if (!reader->row) goto cleanup;
    if (interlaced) {
        ok = read_adam7(png, reader, image, width, height, decoded_bits, region);
        goto cleanup;
    }
    const unsigned top = region ? region->y : 0;
    const unsigned bottom = top + source_height;
    const unsigned decode_end = region && image->store_until > bottom ? image->store_until : bottom;
    const size_t offset = region ? (size_t)region->x * 4 : 0;
    const size_t stride = (size_t)width * 4;
    struct IppViewPngTiming* timing = image->png_timing;
    struct RowFilterWork* work = &reader->filter_work;
    if (parallel_inflate && !image->thumbnail && !region && !image->collect_rows_only && bits == 8 &&
        color == PNG_COLOR_TYPE_RGBA && image->png_color_mode == IPPVIEW_PNG_COLOR_NONE)
        reader->scanlines = ippview_start_png_scanlines(file, width, height, image->cancelled, image->context);
    if (!region && !image->collect_rows_only) start_row_worker(work, &reader->filter, image, width, height, 1);
    const int read_into_band = work->thread && decoded_bits == 8 && !image->target_row;
    work->convert_rows = read_into_band && image->png_color_mode == IPPVIEW_PNG_COLOR_CONVERT;
    unsigned band_count = 0;
    for (unsigned source_y = 0; source_y < decode_end; ++source_y) {
        if (image->cancelled(image->context)) goto cleanup;
        uint8_t* decoded = !region && image->target_row ? image->target_row(image->context, source_y, stride) : NULL;
        if (!decoded) decoded = read_into_band ? work->slots[work->filling] + band_count * stride : reader->row;
        uint8_t* raw = decoded_bits == 16 ? reader->row : decoded;
        const int64_t start = stream_clock(timing);
        if (reader->scanlines) {
            if (!ippview_next_png_scanline(reader->scanlines, raw)) {
                ok = -1;
                goto cleanup;
            }
        } else png_read_row(png, raw, NULL);
        const int64_t after_read = stream_clock(timing);
        if (image->png_capture_row)
            image->png_capture_row(image->context, raw, width, decoded_bits, source_y, 0, 1);
        const int64_t after_linear = stream_clock(timing);
        if (image->png_color_mode == IPPVIEW_PNG_COLOR_CONVERT && !work->convert_rows)
            image->png_convert_row(image->context, raw, width, decoded_bits);
        if (raw != decoded) memcpy(decoded, raw, stride);
        const int64_t after_color = stream_clock(timing);
        if (!work->thread && image->store_row) image->store_row(image->context, source_y, decoded, stride);
        const int64_t after_cache = stream_clock(timing);
        if (!image->collect_rows_only && source_y >= top && source_y < bottom) {
            if (work->thread) {
                if (!read_into_band) memcpy(work->slots[work->filling] + band_count * stride, decoded, stride);
                if (++band_count == rowBandRows) {
                    submit_row_band(work, source_y + 1 - band_count, band_count);
                    band_count = 0;
                }
            } else filter_row(&reader->filter, image, decoded + offset, source_width, source_height, 4);
        }
        if (timing) {
            timing->scanline_ticks += after_read - start;
            timing->linear_ticks += after_linear - after_read;
            if (!work->convert_rows) timing->color_ticks += after_color - after_linear;
            if (!work->thread) {
                timing->cache_ticks += after_cache - after_color;
                timing->filter_ticks += stream_clock(timing) - after_cache;
            }
        }
    }
    if (decode_end == height && !reader->scanlines) png_read_end(png, NULL);
    if (work->thread) {
        if (band_count) submit_row_band(work, decode_end - band_count, band_count);
        wait_for_row_band(work);
    }
    ok = image->collect_rows_only || reader->filter.y == image->height;
cleanup:
    ippview_close_png_scanlines(reader->scanlines);
    close_row_worker(&reader->filter_work);
    free(reader->staging);
    free(reader->row);
    release_row_filter(&reader->filter);
    free(reader);
    png_destroy_read_struct(&png, &info, NULL);
    return ok;
}

int ippview_read_png(FILE* file, struct IppViewStreamImage* image, const struct IppViewStreamRegion* region) {
    const struct IppViewStreamImage original = *image;
    const int result = read_png(file, NULL, image, region, 1);
    if (result >= 0) return result;
    if (image->cancelled(image->context) || _fseeki64(file, 0, SEEK_SET)) return 0;
    *image = original;
    if (image->png_timing) memset(image->png_timing, 0, sizeof(*image->png_timing));
    return read_png(file, NULL, image, region, 0);
}

int ippview_read_png_memory(const uint8_t* bytes, size_t size, struct IppViewStreamImage* image,
                            const struct IppViewStreamRegion* region) {
    struct PngMemory memory = {bytes, size};
    return read_png(NULL, &memory, image, region, 0);
}

int ippview_read_png_rows(struct IppViewStreamImage* image, const struct IppViewStreamRegion* region, int alpha) {
    if (!region_buffer(image, region, region->source_width, region->source_height)) return 0;
    struct RowFilter filter = {0};
    uint8_t* row = malloc((size_t)region->width * 4);
    int ok = 0;
    image->alpha = alpha;
    if (!row || !init_row_filter(&filter, image, region->width, region->height)) goto cleanup;
    for (unsigned y = 0; y < region->height; ++y) {
        if (image->cancelled(image->context) ||
            !image->load_row(image->context, region->y + y, region->x, region->width, row)) goto cleanup;
        filter_row(&filter, image, row, region->width, region->height, 4);
    }
    ok = filter.y == image->height;
cleanup:
    release_row_filter(&filter);
    free(row);
    return ok;
}
