#include "png_bands.h"

#include <png.h>

// libpng error jumps stay in C and never cross the C++ band provider.
static int encode(png_structp png, png_infop info, FILE* file, unsigned width, unsigned height,
                  IppViewReadBand read, void* context) {
    if (setjmp(png_jmpbuf(png))) return 0;
    png_init_io(png, file);
    png_set_IHDR(png, info, width, height, 8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_set_sRGB(png, info, PNG_sRGB_INTENT_RELATIVE);
    png_set_filter(png, PNG_FILTER_TYPE_BASE, PNG_FILTER_SUB);
    png_set_compression_level(png, 1);
    png_write_info(png, info);
    png_set_bgr(png);
    const unsigned stride = width * 4;
    const unsigned batch = (4u << 20) / stride;
    for (unsigned top = 0; top < height; top += batch) {
        const unsigned count = height - top < batch ? height - top : batch;
        const unsigned char* data = read(context, top, count);
        if (!data) return 0;
        for (unsigned i = 0; i < count; ++i) png_write_row(png, data + i * stride);
    }
    png_write_end(png, info);
    return 1;
}

int ippview_write_png(FILE* file, unsigned width, unsigned height, IppViewReadBand read, void* context) {
    if (!file || !read || !width || !height || width > (1u << 20) || height > (1u << 20)) return 0;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) return 0;
    png_infop info = png_create_info_struct(png);
    const int ok = info && encode(png, info, file, width, height, read, context);
    png_destroy_write_struct(&png, &info);
    return ok;
}
