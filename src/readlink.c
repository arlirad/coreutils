#include "common.h"

#include <limits.h>

#define READLINK_INITIAL_CAPACITY ((size_t) PATH_MAX)
#define READLINK_MAX_CAPACITY ((size_t) 4 * PATH_MAX)

static int read_target(const char* path, char** target, size_t* length) {
    size_t capacity = READLINK_INITIAL_CAPACITY;

    char* buffer = malloc(capacity);

    int failure = ENOMEM;

    if (buffer == 0)
        goto fail;

    for (;;) {
        long count = readlink(path, buffer, capacity);
        if (count < 0) {
            if (errno != ERANGE) {
                failure = errno != 0 ? errno : EIO;

                goto fail;
            }
        }
        else if ((size_t) count < capacity) {
            *target = buffer;
            *length = (size_t) count;

            return 0;
        }

        if (capacity >= READLINK_MAX_CAPACITY) {
            failure = ENAMETOOLONG;

            goto fail;
        }

        size_t next = capacity * 2;
        if (next > READLINK_MAX_CAPACITY)
            next = READLINK_MAX_CAPACITY;

        char* grown = realloc(buffer, next);
        if (grown == 0)
            goto fail;

        buffer   = grown;
        capacity = next;
    }

fail:
    free(buffer);

    errno = failure;

    return -1;
}

int main(int argc, char** argv) {
    if (argc == 2 && cu_is_help(argv[1]))
        return cu_help("readlink", "LINK", "Print a symbolic link target.");

    if (argc == 2 && cu_is_version(argv[1]))
        return cu_tool_version("readlink");

    if (argc != 2)
        return cu_usage("readlink", "LINK");

    char* target = 0;

    size_t length = 0;

    if (read_target(argv[1], &target, &length) != 0)
        return cu_error("readlink", strerror(errno));

    int status = 0;

    if (cu_write_all(CU_STDOUT, target, length) < 0 || cu_puts("\n") < 0)
        status = 1;

    free(target);

    return status;
}
