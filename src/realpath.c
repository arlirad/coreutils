#include "canonical.h"
#include "common.h"

#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Lexically normalize PATH into an absolute name: collapse repeated slashes,
 * drop "." components, apply ".." without following symlinks, and clamp at
 * the root.  This is the -L/-s view of the path. */
static int lexical_absolute(const char* path, char* output, size_t capacity) {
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

    size_t resolved_length = 0;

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

        if (resolved_length + length + 2 > sizeof resolved) {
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

    if (resolved_length + 1 > capacity) {
        errno = ENAMETOOLONG;

        return -1;
    }

    memcpy(output, resolved, resolved_length + 1);

    return 0;
}

/* Check the existence requirements of MODE on the literal PATH without
 * following symlinks (-s), and reject a trailing slash on a non-directory. */
static int check_components(const char* path, int mode) {
    if (mode == CU_CANONICALIZE_MISSING)
        return 0;

    const size_t path_length = strlen(path);
    const int    trailing    = path_length > 1 && path[path_length - 1] == '/';

    char   prefix[CU_CANONICAL_CAPACITY];
    size_t prefix_length = 0;

    const char* cursor = path;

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

        if (prefix_length + length + 2 > sizeof prefix) {
            errno = ENAMETOOLONG;

            return -1;
        }

        prefix[prefix_length++] = '/';

        memcpy(prefix + prefix_length, component, length);

        prefix_length += length;

        prefix[prefix_length] = '\0';

        const char* rest = cursor;

        while (*rest == '/') {
            ++rest;
        }

        const int last = *rest == '\0';

        struct stat info;

        if (lstat(prefix, &info) < 0) {
            if (mode == CU_CANONICALIZE_LAST && last)
                return 0;

            return -1;
        }

        if (last && trailing && !S_ISDIR(info.st_mode)) {
            errno = ENOTDIR;

            return -1;
        }
    }

    return 0;
}

/* Does the canonical BASE name every component of PATH? */
static int path_prefix(const char* base, const char* path) {
    const size_t length = strlen(base);

    if (length == 1 && base[0] == '/')
        return 1;

    if (strncmp(base, path, length) != 0)
        return 0;

    return path[length] == '\0' || path[length] == '/';
}

/* Write PATH relative to BASE (both absolute and canonical) into OUTPUT. */
static int relative_path(const char* path, const char* base, char* output,
                         size_t capacity) {
    size_t used = 0;

    const char* b = base;

    const char* p = path;

    while (*b == '/') {
        ++b;
    }

    while (*p == '/') {
        ++p;
    }

    for (;;) {
        const char* bs = b;

        while (*b != '\0' && *b != '/') {
            ++b;
        }

        const char* ps = p;

        while (*p != '\0' && *p != '/') {
            ++p;
        }

        const size_t bl = (size_t) (b - bs);
        const size_t pl = (size_t) (p - ps);

        if (bl > 0 && bl == pl && memcmp(bs, ps, bl) == 0) {
            while (*b == '/') {
                ++b;
            }

            while (*p == '/') {
                ++p;
            }

            continue;
        }

        b = bs;

        p = ps;

        break;
    }

    size_t ups = 0;

    while (*b != '\0') {
        while (*b != '\0' && *b != '/') {
            ++b;
        }

        while (*b == '/') {
            ++b;
        }

        ++ups;
    }

    for (size_t index = 0; index < ups; ++index) {
        if (index > 0) {
            if (used + 1 >= capacity) {
                errno = ENAMETOOLONG;

                return -1;
            }

            output[used++] = '/';
        }

        if (used + 2 >= capacity) {
            errno = ENAMETOOLONG;

            return -1;
        }

        memcpy(output + used, "..", 2);

        used += 2;
    }

    while (*p != '\0') {
        if (used > 0 && output[used - 1] != '/') {
            if (used + 1 >= capacity) {
                errno = ENAMETOOLONG;

                return -1;
            }

            output[used++] = '/';
        }

        while (*p != '\0' && *p != '/') {
            if (used + 1 >= capacity) {
                errno = ENAMETOOLONG;

                return -1;
            }

            output[used++] = *p++;
        }

        while (*p == '/') {
            ++p;
        }
    }

    if (used == 0) {
        if (capacity < 2) {
            errno = ENAMETOOLONG;

            return -1;
        }

        output[used++] = '.';
    }

    output[used] = '\0';

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'e', "canonicalize-existing", NULL, "all components of the path must exist"},
        {'m', "canonicalize-missing", NULL,
         "no path components need exist or be a directory"},
        {'L', "logical", NULL, "resolve '..' components before symlinks"},
        {'P', "physical", NULL, "resolve symlinks as encountered (default)"},
        {'q', "quiet", NULL, "suppress most error messages"},
        {'s', "strip", NULL, "don't expand symlinks"},
        {0, "relative-to", "DIR", "print the resolved path relative to DIR"},
        {0, "relative-base", "DIR", "print absolute paths unless paths below DIR"},
        {'z', "zero", NULL, "end each output line with NUL, not newline"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("realpath", "[OPTION]... FILE...",
                           "Print the resolved absolute file name; all but the last\n"
                           "component must exist.",
                           options, sizeof options / sizeof options[0]);
}

static int print_error(const char* path, int failure) {
    cu_puts_fd(CU_STDERR, "realpath: ");

    cu_puts_fd(CU_STDERR, path);

    cu_puts_fd(CU_STDERR, ": ");

    cu_puts_fd(CU_STDERR, strerror(failure));

    cu_puts_fd(CU_STDERR, "\n");

    return 1;
}

int main(int argc, char** argv) {
    enum { OPTION_RELATIVE_TO = 1, OPTION_RELATIVE_BASE };

    static const struct option long_options[] = {
        {"canonicalize-existing", no_argument, NULL, 'e'},
        {"canonicalize-missing", no_argument, NULL, 'm'},
        {"logical", no_argument, NULL, 'L'},
        {"physical", no_argument, NULL, 'P'},
        {"quiet", no_argument, NULL, 'q'},
        {"strip", no_argument, NULL, 's'},
        {"relative-to", required_argument, NULL, OPTION_RELATIVE_TO},
        {"relative-base", required_argument, NULL, OPTION_RELATIVE_BASE},
        {"zero", no_argument, NULL, 'z'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    int canonical_mode = CU_CANONICALIZE_LAST;
    int logical        = 0;
    int strip          = 0;
    int quiet          = 0;
    int zero           = 0;

    const char* relative_to   = NULL;
    const char* relative_base = NULL;

    char relative_to_canonical[CU_CANONICAL_CAPACITY];

    optind = 0;

    cu_permute_arguments(argc, argv, "emLPqszh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "emLPqszh", long_options, NULL)) != -1) {
        switch (option) {
        case 'e':
            canonical_mode = CU_CANONICALIZE_EXISTING;

            break;
        case 'm':
            canonical_mode = CU_CANONICALIZE_MISSING;

            break;
        case 'L':
            logical = 1;

            break;
        case 'P':
            logical = 0;

            break;
        case 'q':
            quiet = 1;

            break;
        case 's':
            strip = 1;

            break;
        case OPTION_RELATIVE_TO:
            relative_to = optarg;

            break;
        case OPTION_RELATIVE_BASE:
            relative_base = optarg;

            break;
        case 'z':
            zero = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("realpath");
        default:
            return cu_usage("realpath", "[OPTION]... FILE...");
        }
    }

    if (optind == argc)
        return cu_missing_file_operand("realpath");

    if (relative_to != NULL) {
        if (cu_canonicalize(relative_to, CU_CANONICALIZE_MISSING, relative_to_canonical,
                            sizeof relative_to_canonical) != 0)
            return print_error(relative_to, errno != 0 ? errno : EIO);
    }

    const char terminator = zero ? '\0' : '\n';

    int status = 0;

    for (int index = optind; index < argc; ++index) {
        const char* path = argv[index];

        char canonical[CU_CANONICAL_CAPACITY];

        int failure = 0;

        if (logical || strip) {
            char normalized[CU_CANONICAL_CAPACITY];

            if (lexical_absolute(path, normalized, sizeof normalized) != 0) {
                failure = errno != 0 ? errno : EIO;
            }
            else if (strip) {
                if (check_components(normalized, canonical_mode) != 0)
                    failure = errno != 0 ? errno : EIO;
                else
                    memcpy(canonical, normalized, strlen(normalized) + 1);
            }
            else if (cu_canonicalize(normalized, canonical_mode, canonical,
                                     sizeof canonical) != 0) {
                failure = errno != 0 ? errno : EIO;
            }
        }
        else if (cu_canonicalize(path, canonical_mode, canonical, sizeof canonical) !=
                 0) {
            failure = errno != 0 ? errno : EIO;
        }

        if (failure != 0) {
            if (!quiet)
                print_error(path, failure);

            status = 1;

            continue;
        }

        const char* print = canonical;

        char buffer[CU_CANONICAL_CAPACITY];

        if (relative_base != NULL) {
            char base[CU_CANONICAL_CAPACITY];

            if (cu_canonicalize(relative_base, CU_CANONICALIZE_MISSING, base,
                                sizeof base) != 0) {
                if (!quiet)
                    print_error(relative_base, errno != 0 ? errno : EIO);

                status = 1;

                continue;
            }

            if (path_prefix(base, canonical)) {
                const char* against = relative_to != NULL ? relative_to_canonical : base;

                if (relative_path(canonical, against, buffer, sizeof buffer) != 0) {
                    if (!quiet)
                        print_error(path, errno != 0 ? errno : EIO);

                    status = 1;

                    continue;
                }

                print = buffer;
            }
        }
        else if (relative_to != NULL) {
            if (relative_path(canonical, relative_to_canonical, buffer, sizeof buffer) !=
                0) {
                if (!quiet)
                    print_error(path, errno != 0 ? errno : EIO);

                status = 1;

                continue;
            }

            print = buffer;
        }

        if (cu_write_all(CU_STDOUT, print, strlen(print)) < 0 ||
            cu_write_all(CU_STDOUT, &terminator, 1) < 0)
            status = 1;
    }

    return status;
}
