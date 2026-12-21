#include "png_scanlines.h"

#include <process.h>
#include <io.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <zlib.h>
#if defined(_M_X64)
#include <emmintrin.h>
#endif

enum { inflateBandRows = 32, inputBytes = 128 * 1024 };

struct PngScanlines {
    HANDLE stop, thread, free_slots[2], ready_slots[2];
    HANDLE file;
    uint8_t read_buffer[inputBytes];
    uint8_t* bands[2];
    uint8_t* previous;
    unsigned pending, stride, height, row;
    unsigned read_offset, read_size;
    uLong crc;
    int end;
};

static uint32_t be32(const uint8_t* p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static int checked_chunk(const uint8_t* chunk, unsigned length) {
    return crc32(0, chunk + 4, length + 4) == be32(chunk + 8 + length);
}

static unsigned bytes_available(struct PngScanlines* reader) {
    if (reader->read_offset == reader->read_size) {
        DWORD got = 0;
        if ((reader->stop && WaitForSingleObject(reader->stop, 0) != WAIT_TIMEOUT) ||
            !ReadFile(reader->file, reader->read_buffer, sizeof(reader->read_buffer), &got, NULL) || !got) return 0;
        reader->read_offset = 0;
        reader->read_size = got;
    }
    return reader->read_size - reader->read_offset;
}

static DWORD read_bytes(struct PngScanlines* reader, void* buffer, DWORD size) {
    DWORD total = 0;
    while (total < size) {
        const unsigned available = bytes_available(reader);
        if (!available) break;
        const unsigned count = size - total < available ? size - total : available;
        memcpy((uint8_t*)buffer + total, reader->read_buffer + reader->read_offset, count);
        reader->read_offset += count;
        total += count;
    }
    return total;
}

// Libpng handles other layouts, including color/profile metadata and animation.
static int start_idat(struct PngScanlines* reader, unsigned width, unsigned height) {
    static const uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    static const uint8_t format[] = {8, 6, 0, 0, 0};
    uint8_t file[41];
    if (read_bytes(reader, file, sizeof(file)) != sizeof(file) ||
        memcmp(file, signature, sizeof(signature)) || be32(file + 8) != 13 ||
        memcmp(file + 12, "IHDR", 4) || be32(file + 16) != width || be32(file + 20) != height ||
        memcmp(file + 24, format, sizeof(format)) || !checked_chunk(file + 8, 13) ||
        memcmp(file + 37, "IDAT", 4)) return 0;
    reader->crc = crc32(0, file + 37, 4);
    reader->pending = be32(file + 33);
    return reader->pending <= 0x7fffffffu;
}

static int refill_idat(struct PngScanlines* reader, z_stream* stream) {
    while (!reader->pending && !reader->end) {
        uint8_t boundary[12];
        if (read_bytes(reader, boundary, sizeof(boundary)) != sizeof(boundary) || be32(boundary) != reader->crc) return 0;
        reader->pending = be32(boundary + 4);
        if (!memcmp(boundary + 8, "IDAT", 4) && reader->pending <= 0x7fffffffu) {
            reader->crc = crc32(0, boundary + 8, 4);
        } else {
            uint8_t trailer[5];
            if (reader->pending || memcmp(boundary + 8, "IEND", 4) ||
                read_bytes(reader, trailer, sizeof(trailer)) != 4 ||
                be32(trailer) != crc32(0, boundary + 8, 4)) return 0;
            reader->end = 1;
        }
    }
    if (reader->end) return 1;
    const unsigned available = bytes_available(reader);
    if (!available) return 0;
    const unsigned count = reader->pending < available ? reader->pending : available;
    stream->next_in = reader->read_buffer + reader->read_offset;
    reader->crc = crc32(reader->crc, stream->next_in, count);
    reader->read_offset += count;
    reader->pending -= count;
    stream->avail_in = count;
    return 1;
}

static unsigned __stdcall inflate_png_bands(void* context) {
    struct PngScanlines* reader = context;
    z_stream stream = {0};
    if (inflateInit(&stream) != Z_OK) return 0;
    int status = Z_OK;
    for (unsigned y = 0, slot = 0; y < reader->height; slot ^= 1) {
        const HANDLE gate[] = {reader->stop, reader->free_slots[slot]};
        if (WaitForMultipleObjects(2, gate, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) break;
        const unsigned remaining = reader->height - y;
        const unsigned rows = remaining < inflateBandRows ? remaining : inflateBandRows;
        const unsigned bytes = rows * reader->stride;
        stream.next_out = reader->bands[slot];
        stream.avail_out = bytes;
        while (stream.avail_out && status == Z_OK) {
            if (!stream.avail_in && !refill_idat(reader, &stream)) break;
            status = inflate(&stream, Z_NO_FLUSH);
        }
        if (stream.avail_out) break;
        y += rows;
        if (y == reader->height) {
            uint8_t extra;
            stream.next_out = &extra;
            stream.avail_out = 1;
            while (status == Z_OK && stream.avail_out) {
                if (!stream.avail_in && !refill_idat(reader, &stream)) break;
                status = inflate(&stream, Z_NO_FLUSH);
            }
            if (status != Z_STREAM_END || !stream.avail_out || stream.avail_in || reader->pending ||
                !refill_idat(reader, &stream) || !reader->end) break;
        } else if (status != Z_OK) break;
        SetEvent(reader->ready_slots[slot]);
    }
    inflateEnd(&stream);
    return 0;
}

void ippview_close_png_scanlines(struct PngScanlines* reader) {
    if (!reader) return;
    if (reader->thread) {
        SetEvent(reader->stop);
        WaitForSingleObject(reader->thread, INFINITE);
        CloseHandle(reader->thread);
    }
    if (reader->stop) CloseHandle(reader->stop);
    for (unsigned i = 0; i < 2; ++i) {
        if (reader->free_slots[i]) CloseHandle(reader->free_slots[i]);
        if (reader->ready_slots[i]) CloseHandle(reader->ready_slots[i]);
        free(reader->bands[i]);
    }
    free(reader->previous);
    if (reader->file != INVALID_HANDLE_VALUE) CloseHandle(reader->file);
    free(reader);
}

struct PngScanlines* ippview_start_png_scanlines(FILE* file, unsigned width, unsigned height,
                                                int (*cancelled)(void*), void* context) {
    if (!file || width > 16384 || (uint64_t)width * height * 4 < (64u << 20) ||
        GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) <= 4) return NULL;
    DWORD_PTR cores, system;
    if (GetProcessAffinityMask(GetCurrentProcess(), &cores, &system)) {
        for (unsigned i = 0; i < 4 && cores; ++i) cores &= cores - 1;
        if (!cores) return NULL;
    }
    if (cancelled && cancelled(context)) return NULL;
    const intptr_t original = _get_osfhandle(_fileno(file));
    if (original == -1) return NULL;
    struct PngScanlines* reader = calloc(1, sizeof(*reader));
    if (!reader) return NULL;
    reader->file = ReOpenFile((HANDLE)original, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              FILE_FLAG_SEQUENTIAL_SCAN);
    if (reader->file == INVALID_HANDLE_VALUE || !start_idat(reader, width, height)) goto failure;
    reader->stride = width * 4 + 1;
    reader->height = height;
    reader->previous = calloc(width, 4);
    reader->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!reader->previous || !reader->stop) goto failure;
    for (unsigned i = 0; i < 2; ++i) {
        reader->bands[i] = malloc((size_t)reader->stride * inflateBandRows);
        reader->free_slots[i] = CreateEventW(NULL, FALSE, TRUE, NULL);
        reader->ready_slots[i] = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!reader->bands[i] || !reader->free_slots[i] || !reader->ready_slots[i]) goto failure;
    }
    reader->thread = (HANDLE)_beginthreadex(NULL, 0, inflate_png_bands, reader, 0, NULL);
    if (reader->thread) return reader;
failure:
    ippview_close_png_scanlines(reader);
    return NULL;
}

#if defined(_M_X64)
static __inline __m128i png_load_pixel(const uint8_t* p) {
    int value;
    memcpy(&value, p, 4);
    return _mm_cvtsi32_si128(value);
}

static __inline void png_save_pixel(uint8_t* p, __m128i pixel) {
    int value = _mm_cvtsi128_si32(pixel);
    memcpy(p, &value, 4);
}

static __inline __m128i absolute_words(__m128i v) {
    return _mm_max_epi16(v, _mm_sub_epi16(_mm_setzero_si128(), v));
}

static void unfilter_paeth(uint8_t* row, const uint8_t* prior, unsigned bytes) {
    const __m128i zero = _mm_setzero_si128();
    __m128i left = zero, upper_left = zero;
    for (unsigned x = 0; x < bytes; x += 4) {
        const __m128i above = _mm_unpacklo_epi8(png_load_pixel(prior + x), zero);
        const __m128i a = _mm_sub_epi16(above, upper_left);
        const __m128i b = _mm_sub_epi16(left, upper_left);
        const __m128i da = absolute_words(a);
        const __m128i db = absolute_words(b);
        const __m128i dc = absolute_words(_mm_add_epi16(a, b));
        const __m128i choose_c = _mm_cmpgt_epi16(_mm_min_epi16(da, db), dc);
        const __m128i choose_b = _mm_cmpgt_epi16(da, db);
        const __m128i ab = _mm_or_si128(_mm_and_si128(choose_b, above), _mm_andnot_si128(choose_b, left));
        const __m128i prediction = _mm_or_si128(_mm_and_si128(choose_c, upper_left), _mm_andnot_si128(choose_c, ab));
        const __m128i pixel = _mm_add_epi8(png_load_pixel(row + x), _mm_packus_epi16(prediction, zero));
        png_save_pixel(row + x, pixel);
        left = _mm_unpacklo_epi8(pixel, zero);
        upper_left = above;
    }
}
#endif

static int unfilter(uint8_t* row, const uint8_t* prior, unsigned bytes, unsigned filter) {
    unsigned x = 0;
    switch (filter) {
    case 0: return 1;
    case 1:
#if defined(_M_X64)
        {
            __m128i carry = _mm_setzero_si128();
            for (; bytes - x >= 16; x += 16) {
                __m128i values = _mm_loadu_si128((const __m128i*)(row + x));
                values = _mm_add_epi8(values, _mm_slli_si128(values, 4));
                values = _mm_add_epi8(values, _mm_slli_si128(values, 8));
                values = _mm_add_epi8(values, carry);
                _mm_storeu_si128((__m128i*)(row + x), values);
                carry = _mm_shuffle_epi32(values, _MM_SHUFFLE(3, 3, 3, 3));
            }
        }
#endif
        if (x < 4) x = 4;
        for (; x < bytes; ++x) row[x] += row[x - 4];
        return 1;
    case 2:
#if defined(_M_X64)
        for (; bytes - x >= 16; x += 16) {
            const __m128i data = _mm_loadu_si128((const __m128i*)(row + x));
            const __m128i above = _mm_loadu_si128((const __m128i*)(prior + x));
            _mm_storeu_si128((__m128i*)(row + x), _mm_add_epi8(data, above));
        }
#endif
        for (; x < bytes; ++x) row[x] += prior[x];
        return 1;
    case 3:
#if defined(_M_X64)
        {
            const __m128i one = _mm_set1_epi8(1);
            __m128i left = _mm_setzero_si128();
            for (; x < bytes; x += 4) {
                const __m128i above = png_load_pixel(prior + x);
                const __m128i rounded = _mm_avg_epu8(left, above);
                const __m128i correction = _mm_and_si128(_mm_xor_si128(left, above), one);
                left = _mm_add_epi8(png_load_pixel(row + x), _mm_sub_epi8(rounded, correction));
                png_save_pixel(row + x, left);
            }
        }
#else
        for (; x < 4; ++x) row[x] += prior[x] / 2;
        for (; x < bytes; ++x) row[x] += (prior[x] + row[x - 4]) / 2;
#endif
        return 1;
    case 4:
#if defined(_M_X64)
        unfilter_paeth(row, prior, bytes);
#else
        for (; x < 4; ++x) row[x] += prior[x];
        for (; x < bytes; ++x) {
            const int a = row[x - 4], b = prior[x], c = prior[x - 4];
            const int da = abs(b - c), db = abs(a - c), dc = abs(b + a - 2 * c);
            row[x] += da <= db && da <= dc ? a : db <= dc ? b : c;
        }
#endif
        return 1;
    default: return 0;
    }
}

int ippview_next_png_scanline(struct PngScanlines* reader, uint8_t* output) {
    const unsigned y = reader->row;
    if (y >= reader->height) return 0;
    const unsigned in_band = y % inflateBandRows;
    const unsigned slot = y / inflateBandRows % 2;
    if (!in_band) {
        const HANDLE available[] = {reader->ready_slots[slot], reader->thread};
        if (WaitForMultipleObjects(2, available, FALSE, INFINITE) != WAIT_OBJECT_0) return 0;
    }
    uint8_t* raw = reader->bands[slot] + (size_t)in_band * reader->stride;
    const uint8_t* prior = in_band ? raw + 1 - reader->stride : reader->previous;
    const unsigned bytes = reader->stride - 1;
    if (!unfilter(raw + 1, prior, bytes, raw[0])) return 0;
    memcpy(output, raw + 1, bytes);
    if (in_band + 1 == inflateBandRows || y + 1 == reader->height) {
        memcpy(reader->previous, raw + 1, bytes);
        SetEvent(reader->free_slots[slot]);
    }
    ++reader->row;
    return 1;
}
