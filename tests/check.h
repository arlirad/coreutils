#pragma once

#include <stdio.h>

/* Shared failure counter for the host tests; one test binary is one
 * translation unit, so a static definition in the header is enough. */
static int failures;

#define CHECK(condition)                                                \
    do {                                                                \
        if (!(condition)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                 \
        }                                                               \
    } while (0)
