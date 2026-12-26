#pragma once
#include <stdio.h>
#include <stdlib.h>

// Release builds define NDEBUG. Keep test failures visible to CTest.
#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)
