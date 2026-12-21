#pragma once

#include <stdint.h>
#include <stdio.h>

struct PngScanlines;

struct PngScanlines* ippview_start_png_scanlines(FILE* file, unsigned width, unsigned height,
                                                int (*cancelled)(void*), void* context);
int ippview_next_png_scanline(struct PngScanlines* reader, uint8_t* output);
void ippview_close_png_scanlines(struct PngScanlines* reader);
