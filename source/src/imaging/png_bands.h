#pragma once

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

// The caller owns each straight BGRA band until the next read.
typedef const unsigned char* (*IppViewReadBand)(void* context, unsigned top, unsigned count);
int ippview_write_png(FILE* file, unsigned width, unsigned height, IppViewReadBand read, void* context);

#ifdef __cplusplus
}
#endif
