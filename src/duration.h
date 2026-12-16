#pragma once

/*
 * Shared time-interval parsing for sleep and timeout.
 *
 * A duration is a non-negative decimal number with an optional one-letter
 * suffix: s (seconds, the default), m (minutes), h (hours) or d (days).
 * "inf" and "infinity" mean an unbounded wait and set *INFINITE instead of
 * filling *RESULT.
 */

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CU_DURATION_MAX_SECONDS 0x7fffffffL

static int cu_parse_duration(const char* text, struct timespec* result, int* infinite) {
    *infinite       = 0;
    result->tv_sec  = 0;
    result->tv_nsec = 0;

    if (text == NULL || text[0] == '\0')
        return -1;

    if (strcmp(text, "inf") == 0 || strcmp(text, "infinity") == 0) {
        *infinite = 1;

        return 0;
    }

    errno = 0;

    char* end = NULL;

    double value = strtod(text, &end);

    if (end == text || errno == ERANGE || isnan(value) || isinf(value) || value < 0)
        return -1;

    switch (*end) {
    case '\0':
        break;
    case 's':
        ++end;

        break;
    case 'm':
        value *= 60;

        ++end;

        break;
    case 'h':
        value *= 3600;

        ++end;

        break;
    case 'd':
        value *= 86400;

        ++end;

        break;
    default:
        return -1;
    }

    if (*end != '\0' || isnan(value) || value < 0)
        return -1;

    if (value >= (double) CU_DURATION_MAX_SECONDS) {
        result->tv_sec = CU_DURATION_MAX_SECONDS;

        return 0;
    }

    time_t seconds = (time_t) value;

    double fraction = value - (double) seconds;

    long nanoseconds = (long) (fraction * 1000000000.0);

    if (nanoseconds < 0)
        nanoseconds = 0;

    if (nanoseconds > 999999999)
        nanoseconds = 999999999;

    result->tv_sec  = seconds;
    result->tv_nsec = nanoseconds;

    return 0;
}

/* TOTAL += PART, saturating instead of wrapping. */
static void cu_duration_add(struct timespec* total, const struct timespec* part) {
    if (total->tv_sec > CU_DURATION_MAX_SECONDS - part->tv_sec) {
        total->tv_sec  = CU_DURATION_MAX_SECONDS;
        total->tv_nsec = 0;

        return;
    }

    total->tv_sec += part->tv_sec;
    total->tv_nsec += part->tv_nsec;

    if (total->tv_nsec >= 1000000000L) {
        total->tv_nsec -= 1000000000L;

        if (total->tv_sec < CU_DURATION_MAX_SECONDS)
            ++total->tv_sec;
    }
}
