#pragma once

/*
 * Shared path canonicalization for readlink and realpath.
 *
 * The resolver walks PATH component by component, following symlinks until
 * every component is resolved.  MODE says how strict it is about
 * existence; -m accepts everything, -f requires everything except the last
 * component, and -e requires the whole path.  A trailing slash always
 * requires the final component to be a directory (except with -m).
 */

#include <sys/stat.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CU_CANONICAL_CAPACITY ((size_t) 4 * PATH_MAX)

enum {
    CU_CANONICALIZE_EXISTING = 0, /* -e: every component must exist */
    CU_CANONICALIZE_LAST     = 1, /* -f: all but the last must exist */
    CU_CANONICALIZE_MISSING  = 2, /* -m: no requirement */
};

/* Resolve PATH into OUTPUT (CAPACITY bytes) and return 0, or return -1 with
 * errno set.  The result never ends in a slash unless it is the root. */
static int cu_canonicalize(const char* path, int mode, char* output, size_t capacity) {
    char work[CU_CANONICAL_CAPACITY];
    char resolved[CU_CANONICAL_CAPACITY];

    if (path[0] == '/') {
        snprintf(work, sizeof work, "%s", path);
    }
    else {
        char cwd[PATH_MAX];

        if (getcwd(cwd, sizeof cwd) == NULL)
            return -1;

        snprintf(work, sizeof work, "%s/%s", cwd, path);
    }

    const size_t path_length = strlen(path);
    const int    trailing    = mode != CU_CANONICALIZE_MISSING && path_length > 1 &&
                         path[path_length - 1] == '/';

    size_t resolved_length = 0;
    int    links           = 0;

    const char* cursor = work;

    while (*cursor != '\0') {
        while (*cursor == '/') {
            ++cursor;
        }

        const char* component = cursor;

        while (*cursor != '\0' && *cursor != '/') {
            ++cursor;
        }

        const size_t length = (size_t) (cursor - component);
        if (length == 0)
            continue;

        if (length == 1 && component[0] == '.')
            continue;

        if (length == 2 && component[0] == '.' && component[1] == '.') {
            while (resolved_length > 0 && resolved[resolved_length - 1] != '/') {
                --resolved_length;
            }

            if (resolved_length > 0)
                --resolved_length;

            continue;
        }

        char candidate[CU_CANONICAL_CAPACITY];

        if (resolved_length + length + 2 > sizeof candidate) {
            errno = ENAMETOOLONG;

            return -1;
        }

        memcpy(candidate, resolved, resolved_length);

        size_t used = resolved_length;

        candidate[used++] = '/';

        memcpy(candidate + used, component, length);

        candidate[used + length] = '\0';

        struct stat info;

        if (lstat(candidate, &info) == 0 && S_ISLNK(info.st_mode)) {
            if (++links > 40) {
                errno = ELOOP;

                return -1;
            }

            char target[PATH_MAX];

            long got = readlink(candidate, target, sizeof target - 1);

            if (got < 0)
                return -1;

            target[got] = '\0';

            char spliced[CU_CANONICAL_CAPACITY];

            if (snprintf(spliced, sizeof spliced, "%s%s", target, cursor) >=
                (int) sizeof spliced) {
                errno = ENAMETOOLONG;

                return -1;
            }

            if (target[0] == '/')
                resolved_length = 0;

            memcpy(work, spliced, strlen(spliced) + 1);

            cursor = work;

            continue;
        }

        if (lstat(candidate, &info) < 0) {
            const char* rest = cursor;

            while (*rest == '/') {
                ++rest;
            }

            const int last = *rest == '\0';

            if (!(mode == CU_CANONICALIZE_MISSING ||
                  (mode == CU_CANONICALIZE_LAST && last))) {
                if (errno == 0)
                    errno = ENOENT;

                return -1;
            }
        }
        else if (trailing && !S_ISDIR(info.st_mode)) {
            const char* rest = cursor;

            while (*rest == '/') {
                ++rest;
            }

            if (*rest == '\0') {
                errno = ENOTDIR;

                return -1;
            }
        }

        if (resolved_length + length + 1 >= sizeof resolved) {
            errno = ENAMETOOLONG;

            return -1;
        }

        resolved[resolved_length++] = '/';

        memcpy(resolved + resolved_length, component, length);

        resolved_length += length;
    }

    if (resolved_length == 0)
        resolved[resolved_length++] = '/';

    resolved[resolved_length] = '\0';

    if (strlen(resolved) + 1 > capacity) {
        errno = ENAMETOOLONG;

        return -1;
    }

    memcpy(output, resolved, resolved_length + 1);

    return 0;
}
