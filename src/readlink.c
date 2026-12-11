#include "common.h"
#include <sys/stat.h>

#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define READLINK_INITIAL_CAPACITY ((size_t) PATH_MAX)
#define READLINK_MAX_CAPACITY ((size_t) 4 * PATH_MAX)
#define READLINK_WORK_CAPACITY ((size_t) 4 * PATH_MAX)

enum {
    CANONICALIZE_EXISTING = 0, /* -e: every component must exist */
    CANONICALIZE_LAST     = 1, /* -f: all but the last must exist */
    CANONICALIZE_MISSING  = 2, /* -m: no requirement */
};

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

/* Lexical + symlink resolution of an absolute or relative PATH.  MODE is one
 * of the CANONICALIZE_* values; -f only requires the components before the
 * last one to exist and -m requires none. */
static int canonicalize(const char* path, int mode, char* output, size_t capacity) {
    char work[READLINK_WORK_CAPACITY];
    char resolved[READLINK_WORK_CAPACITY];

    if (path[0] == '/') {
        snprintf(work, sizeof work, "%s", path);
    }
    else {
        char cwd[PATH_MAX];

        if (getcwd(cwd, sizeof cwd) == NULL)
            return -1;

        snprintf(work, sizeof work, "%s/%s", cwd, path);
    }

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

        char candidate[READLINK_WORK_CAPACITY];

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

            char spliced[READLINK_WORK_CAPACITY];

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

            if (!(mode == CANONICALIZE_MISSING || (mode == CANONICALIZE_LAST && last))) {
                if (errno == 0)
                    errno = ENOENT;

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
            canonical_mode = CANONICALIZE_LAST;

            break;
        case 'e':
            canonical_mode = CANONICALIZE_EXISTING;

            break;
        case 'm':
            canonical_mode = CANONICALIZE_MISSING;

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
        char   canonical[READLINK_WORK_CAPACITY];

        int failure;

        if (canonical_mode >= 0) {
            if (canonicalize(argv[index], canonical_mode, canonical, sizeof canonical) !=
                0) {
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
