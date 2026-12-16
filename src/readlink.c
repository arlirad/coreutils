#include "canonical.h"
#include "common.h"

#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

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

static int print_help(void) {
    static const cu_option options[] = {
        {'f', "canonicalize", NULL,
         "canonicalize by following every symlink in\n"
         "                          every component of the given name recursively;\n"
         "                          all but the last component must exist"},
        {'e', "canonicalize-existing", NULL,
         "canonicalize, with every component required to exist"},
        {'m', "canonicalize-missing", NULL,
         "canonicalize, with no requirements on components"},
        {'n', "no-newline", NULL, "do not print the trailing newline"},
        {'s', "silent", NULL, "suppress error messages"},
        {'v', "verbose", NULL, "report error messages"},
        {'z', "zero", NULL, "end each output line with NUL, not newline"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("readlink", "[OPTION]... FILE...",
                           "Print value of a symbolic link or canonical file name.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"canonicalize", no_argument, NULL, 'f'},
        {"canonicalize-existing", no_argument, NULL, 'e'},
        {"canonicalize-missing", no_argument, NULL, 'm'},
        {"no-newline", no_argument, NULL, 'n'},
        {"silent", no_argument, NULL, 's'},
        {"quiet", no_argument, NULL, 's'},
        {"verbose", no_argument, NULL, 'v'},
        {"zero", no_argument, NULL, 'z'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    int canonical_mode = -1;
    int no_newline     = 0;
    int silent         = 0;
    int zero           = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "femnsvzh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "femnsvzh", long_options, NULL)) != -1) {
        switch (option) {
        case 'f':
            canonical_mode = CU_CANONICALIZE_LAST;

            break;
        case 'e':
            canonical_mode = CU_CANONICALIZE_EXISTING;

            break;
        case 'm':
            canonical_mode = CU_CANONICALIZE_MISSING;

            break;
        case 'n':
            no_newline = 1;

            break;
        case 's':
            silent = 1;

            break;
        case 'v':
            silent = 0;

            break;
        case 'z':
            zero = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("readlink");
        default:
            return cu_usage("readlink", "[OPTION]... FILE...");
        }
    }

    if (optind == argc)
        return cu_usage("readlink", "[OPTION]... FILE...");

    const char terminator = zero ? '\0' : '\n';

    int status = 0;

    for (int index = optind; index < argc; ++index) {
        char* target = NULL;

        size_t length = 0;
        char   canonical[CU_CANONICAL_CAPACITY];

        int failure;

        if (canonical_mode >= 0) {
            if (cu_canonicalize(argv[index], canonical_mode, canonical,
                                sizeof canonical) != 0) {
                failure = errno != 0 ? errno : EIO;
            }
            else {
                target  = canonical;
                length  = strlen(canonical);
                failure = 0;
            }
        }
        else {
            failure = read_target(argv[index], &target, &length) != 0
                          ? (errno != 0 ? errno : EIO)
                          : 0;
        }

        if (failure != 0) {
            if (!silent) {
                cu_puts_fd(CU_STDERR, "readlink: ");
                cu_puts_fd(CU_STDERR, argv[index]);
                cu_puts_fd(CU_STDERR, ": ");
                cu_puts_fd(CU_STDERR, strerror(failure));
                cu_puts_fd(CU_STDERR, "\n");
            }

            status = 1;

            if (target != canonical)
                free(target);

            continue;
        }

        if (cu_write_all(CU_STDOUT, target, length) < 0 ||
            (!no_newline && cu_write_all(CU_STDOUT, &terminator, 1) < 0))
            status = 1;

        if (target != canonical)
            free(target);
    }

    return status;
}
