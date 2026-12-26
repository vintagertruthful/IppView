// Run against the same stream decoder and static codecs as the viewer.
#include "stream_decode.h"
#include "check.h"
#include <windows.h>
#include <jpeglib.h>
#include <string.h>

enum { width = 2305, height = 1821 };

static uint8_t* allocate(void* context, size_t bytes) {
    (void)context;
    return malloc(bytes);
}

static int cancelled(void* context) {
    return context && --*(int*)context < 0;
}

static void check_jpeg(int progressive) {
    struct jpeg_compress_struct encoder;
    struct jpeg_error_mgr error;
    encoder.err = jpeg_std_error(&error);
    jpeg_create_compress(&encoder);
    unsigned char* bytes = NULL;
    unsigned long size = 0;
    jpeg_mem_dest(&encoder, &bytes, &size);
    encoder.image_width = width;
    encoder.image_height = height;
    encoder.input_components = 3;
    encoder.in_color_space = JCS_RGB;
    jpeg_set_defaults(&encoder);
    if (progressive) jpeg_simple_progression(&encoder);
    jpeg_start_compress(&encoder, TRUE);
    uint8_t row[width * 3];
    JSAMPROW rows[] = {row};
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            row[3 * x] = (uint8_t)x;
            row[3 * x + 1] = (uint8_t)y;
            row[3 * x + 2] = (uint8_t)(x ^ y);
        }
        CHECK(jpeg_write_scanlines(&encoder, rows, 1) == 1);
    }
    jpeg_finish_compress(&encoder);
    jpeg_destroy_compress(&encoder);

    struct JpegRead* scans = NULL;
    const struct IppViewStreamImage base = {.allocate = allocate, .cancelled = cancelled};
    struct IppViewStreamImage thumbnail = base;
    thumbnail.thumbnail = 1;
    thumbnail.limit_width = 108;
    thumbnail.limit_height = 72;
    CHECK(ippview_read_jpeg_memory(bytes, size, &thumbnail, NULL));
    CHECK(thumbnail.width && thumbnail.width <= 108 && thumbnail.height && thumbnail.height <= 72);
    free(thumbnail.pixels);

    struct IppViewStreamImage preview = base;
    preview.limit_width = 720;
    preview.limit_height = 512;
    preview.retain_jpeg_scans = &scans;
    CHECK(ippview_read_jpeg_memory(bytes, size, &preview, NULL));
    CHECK(preview.jpeg_progressive == progressive && (scans != NULL) == progressive);
    free(preview.pixels);

    // An interrupted output pass must not affect another viewport or sampling grid.
    if (scans) {
        const struct IppViewStreamRegion crops[] = {
            {width, height, 7, 9, 319, 255},
            {width, height, width - 513, height - 301, 513, 301},
            {width, height, 0, 0, 1, 1}
        };
        for (unsigned i = 0; i < sizeof(crops) / sizeof(crops[0]); ++i) {
            struct IppViewStreamImage fresh = base;
            fresh.limit_width = i == 1 ? 205 : crops[i].width;
            fresh.limit_height = i == 1 ? 149 : crops[i].height;
            struct IppViewStreamImage cached = fresh;
            CHECK(ippview_read_jpeg_memory(bytes, size, &fresh, &crops[i]));
            if (i == 0) {
                int remaining = 4;
                struct IppViewStreamImage interrupted = cached;
                interrupted.context = &remaining;
                CHECK(!ippview_read_jpeg_scans(scans, &interrupted, &crops[1]));
                CHECK(remaining < 0);
                free(interrupted.pixels);
            }
            CHECK(ippview_read_jpeg_scans(scans, &cached, &crops[i]));
            CHECK(fresh.width == cached.width && fresh.height == cached.height);
            CHECK(!memcmp(fresh.pixels, cached.pixels, (size_t)fresh.width * fresh.height * 4));
            free(fresh.pixels);
            free(cached.pixels);
        }
        ippview_free_jpeg_scans(scans);
    }
    free(bytes);
}

int main(void) {
    check_jpeg(0);
    MEMORYSTATUSEX memory = {0};
    memory.dwLength = sizeof(memory);
    CHECK(GlobalMemoryStatusEx(&memory));
    if (memory.dwMemoryLoad >= 85 || memory.ullAvailPhys < 384ull << 20 || memory.ullAvailPageFile < 384ull << 20) {
        fprintf(stderr, "Insufficient headroom to retain the progressive scans.\n");
        return 77;
    }
    check_jpeg(1);
    return 0;
}
