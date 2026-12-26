#pragma once

#include <stdint.h>
#include <stdio.h>

enum {
    IPPVIEW_WIC_SOURCE_BYTE_LIMIT = 24 * 1024 * 1024,
    IPPVIEW_NATIVE_REGION_BYTE_LIMIT = 32 * 1024 * 1024
};

enum IppViewPngColor { IPPVIEW_PNG_COLOR_NONE, IPPVIEW_PNG_COLOR_CONVERT, IPPVIEW_PNG_COLOR_SRGB };

#ifdef __cplusplus
extern "C" {
#endif

struct IppViewJpegTiming {
    int64_t setup_ticks, scanline_ticks, filter_ticks;
    unsigned scale_denominator;
    int direct_preview;
};

struct IppViewPngTiming {
    int64_t scanline_ticks, filter_ticks, color_ticks, linear_ticks, cache_ticks;
};

struct JpegRead;

struct IppViewStreamImage {
    unsigned width;
    unsigned height;
    unsigned limit_width;
    unsigned limit_height;
    uint8_t* pixels;
    int alpha;
    int color_profile;
    int png_allow_unmanaged;
    enum IppViewPngColor png_color_mode;
    enum IppViewPngColor (*png_start_color)(void*, unsigned primaries, unsigned transfer, unsigned matrix,
                                          unsigned full_range);
    void (*png_convert_row)(void*, uint8_t*, unsigned pixels, unsigned bits);
    void (*png_begin_capture)(struct IppViewStreamImage*, unsigned width, unsigned height);
    void (*png_capture_row)(void*, const uint8_t*, unsigned count, unsigned bits,
                            unsigned y, unsigned first_column, unsigned column_step);
    unsigned png_orientation;
    void (*png_read_orientation)(struct IppViewStreamImage*, const uint8_t*, size_t, unsigned, unsigned);
    int jpeg_quarter_preview;
    int jpeg_quick_only;
    int jpeg_direct_preview;
    int jpeg_mapped_color;
    int thumbnail;
    int jpeg_progressive;
    // Optional transfer of the completed native coefficient pass to the
    // display worker. The caller keeps its scratch file alive with it.
    struct JpegRead** retain_jpeg_scans;
    unsigned jpeg_full_limit;
    // The caller owns both the decode lock and the delete-on-close scratch file.
    int (*lock_large)(void*);
    void* (*open_scratch)(void*, uint64_t bytes);
    int (*jpeg_start_cmyk)(void*, const uint8_t*, unsigned);
    int (*jpeg_convert_cmyk)(void*, uint8_t*, unsigned, int, int);
    struct IppViewJpegTiming* jpeg_timing;
    struct IppViewPngTiming* png_timing;
    int collect_rows_only;
    unsigned store_until;
    uint8_t* (*allocate)(void*, size_t);
    int (*cancelled)(void*);
    void* context;
    uint8_t* (*target_image)(void*, unsigned, unsigned);
    uint8_t* (*target_row)(void*, unsigned, size_t);
    void (*store_row)(void*, unsigned, const uint8_t*, size_t);
    int (*load_row)(void*, unsigned, unsigned, unsigned, uint8_t*);
};

struct IppViewStreamRegion {
    unsigned source_width;
    unsigned source_height;
    unsigned x;
    unsigned y;
    unsigned width;
    unsigned height;
};

struct IppViewJpegSource {
    void* context;
    size_t (*read)(void*, uint8_t*, size_t);
};

int ippview_read_jpeg_stream(const struct IppViewJpegSource*, struct IppViewStreamImage*);
void ippview_free_jpeg_scans(struct JpegRead* reader);
int ippview_read_jpeg_scans(struct JpegRead* reader, struct IppViewStreamImage* image,
                           const struct IppViewStreamRegion* region);
int ippview_read_jpeg(FILE* file, struct IppViewStreamImage* image, const struct IppViewStreamRegion* region);
int ippview_read_jpeg_memory(const uint8_t* bytes, size_t size, struct IppViewStreamImage* image,
                             const struct IppViewStreamRegion* region);
int ippview_read_png(FILE* file, struct IppViewStreamImage* image, const struct IppViewStreamRegion* region);
int ippview_read_png_memory(const uint8_t* bytes, size_t size, struct IppViewStreamImage* image,
                            const struct IppViewStreamRegion* region);
int ippview_read_png_rows(struct IppViewStreamImage* image, const struct IppViewStreamRegion* region, int alpha);

#ifdef __cplusplus
}
#endif
