#include "common.h"
#include <sys/stat.h>

#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>

static int                no_create;
static int                io_blocks;
static int                have_size;
static int                have_reference;
static int                relative;
static unsigned long long size_value;
static const char*        reference_path;

static int print_help(void) {
    static const cu_option options[] = {
        {'c', "no-create", NULL, "do not create any files"},
        {'o', "io-blocks", NULL, "treat SIZE as number of IO blocks instead of bytes"},
        {'r', "reference", "RFILE", "base size on RFILE"},
        {'s', "size", "SIZE", "set or adjust the file size by SIZE bytes"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "truncate", "OPTION... FILE...",
        "Shrink or extend the size of each FILE to the specified size.\n"
        "A FILE argument that does not exist is created.  SIZE is an integer with\n"
        "an optional unit suffix: k/K (1024), M, G, T, P, E, Z or Y; a trailing B\n"
        "makes the power-of-1000 value and iB the power-of-1024 value.  A leading\n"
        "'+' or '-' grows or shrinks the file.",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    return cu_usage("truncate", "OPTION... FILE...");
}

/* Parse a GNU-style size: [+-]NUMBER[SUFFIX]. */
static int parse_size(const char* text, int* sign, unsigned long long* value) {
    *sign = 0;

    if (*text == '+') {
        *sign = 1;

        ++text;
    }
    else if (*text == '-') {
        *sign = -1;

        ++text;
    }

    if (*text < '0' || *text > '9')
        return -1;

    errno = 0;

    char* end = NULL;

    unsigned long long number = strtoull(text, &end, 10);

    if (end == text || errno == ERANGE)
        return -1;

    unsigned long long multiplier = 1;
    unsigned long long power      = 0;

    switch (*end) {
    case '\0':
        break;
    case 'k':
    case 'K':
        power = 1;

        ++end;

        break;
    case 'm':
    case 'M':
        power = 2;

        ++end;

        break;
    case 'g':
    case 'G':
        power = 3;

        ++end;

        break;
    case 't':
    case 'T':
        power = 4;

        ++end;

        break;
    case 'p':
    case 'P':
        power = 5;

        ++end;

        break;
    case 'e':
    case 'E':
        power = 6;

        ++end;

        break;
    case 'z':
    case 'Z':
        power = 7;

        ++end;

        break;
    case 'y':
    case 'Y':
        power = 8;

        ++end;

        break;
    default:
        return -1;
    }

    if (power != 0) {
        multiplier = 1024;

        for (unsigned long long step = 1; step < power; ++step) {
            multiplier *= 1024;
        }
    }

    if (power != 0 && end[0] == 'B') {
        multiplier = 1000;

        for (unsigned long long step = 1; step < power; ++step) {
            multiplier *= 1000;
        }

        ++end;
    }
    else if (power != 0 && end[0] == 'i' && end[1] == 'B') {
        end += 2;
    }

    if (*end != '\0')
        return -1;

    if (number != 0 && multiplier > ULLONG_MAX / number)
        return -1;

    *value = number * multiplier;

    return 0;
}

static int truncate_one(const char* path, unsigned long long reference_size) {
    int flags = O_WRONLY | (no_create ? 0 : O_CREAT);
    int fd    = open(path, flags, 0666);

    if (fd < 0) {
        if (no_create && errno == ENOENT)
            return 0;

        char message[PATH_MAX + 64];

        snprintf(message, sizeof message, "cannot open '%s' for writing: %s", path,
                 strerror(errno));

        return cu_error("truncate", message);
    }

    struct stat info;

    if (fstat(fd, &info) != 0) {
        char message[PATH_MAX + 64];

        snprintf(message, sizeof message, "cannot stat '%s': %s", path, strerror(errno));
        (void) close(fd);

        return cu_error("truncate", message);
    }

    unsigned long long base =
        have_reference ? reference_size : (unsigned long long) info.st_size;
    unsigned long long length = base;

    if (have_size) {
        unsigned long long value = size_value;

        if (io_blocks) {
            unsigned long long block =
                info.st_blksize > 0 ? (unsigned long long) info.st_blksize : 512;

            if (value != 0 && block > ULLONG_MAX / value) {
                (void) close(fd);

                return cu_error("truncate", "invalid number: value too large");
            }

            value *= block;
        }

        if (relative > 0)
            length = base > ULLONG_MAX - value ? ULLONG_MAX : base + value;
        else if (relative < 0)
            length = value > base ? 0 : base - value;
        else
            length = value;
    }

    if (length > (unsigned long long) LLONG_MAX) {
        (void) close(fd);

        return cu_error("truncate", "File too large");
    }

    if (ftruncate(fd, (off_t) length) != 0) {
        char message[PATH_MAX + 64];

        snprintf(message, sizeof message, "failed to truncate '%s' at %llu bytes: %s",
                 path, length, strerror(errno));
        (void) close(fd);

        return cu_error("truncate", message);
    }

    return cu_close(fd, "truncate", path);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"no-create", no_argument, NULL, 'c'},
        {"io-blocks", no_argument, NULL, 'o'},
        {"reference", required_argument, NULL, 'r'},
        {"size", required_argument, NULL, 's'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    no_create      = 0;
    io_blocks      = 0;
    have_size      = 0;
    have_reference = 0;
    relative       = 0;
    size_value     = 0;
    reference_path = NULL;

    optind = 0;

    cu_permute_arguments(argc, argv, "cor:s:", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "cor:s:", long_options, NULL)) != -1) {
        switch (option) {
        case 'c':
            no_create = 1;

            break;
        case 'o':
            io_blocks = 1;

            break;
        case 'r':
            have_reference = 1;
            reference_path = optarg;

            break;
        case 's': {
            int sign = 0;

            if (parse_size(optarg, &sign, &size_value) != 0) {
                char message[256];

                snprintf(message, sizeof message, "invalid number '%s'", optarg);

                return cu_error("truncate", message);
            }

            relative  = sign;
            have_size = 1;

            break;
        }
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("truncate");
        default:
            return usage();
        }
    }

    if (!have_size && !have_reference) {
        (void) cu_error("truncate", "you must specify either '--size' or '--reference'");
        cu_try_help("truncate");

        return 1;
    }

    if (have_reference && have_size && relative == 0) {
        (void) cu_error("truncate",
                        "you must specify a relative '--size' with '--reference'");
        cu_try_help("truncate");

        return 1;
    }

    unsigned long long reference_size = 0;

    if (have_reference) {
        struct stat info;

        if (stat(reference_path, &info) != 0) {
            char message[PATH_MAX + 64];

            snprintf(message, sizeof message, "cannot stat '%s': %s", reference_path,
                     strerror(errno));

            return cu_error("truncate", message);
        }

        reference_size = (unsigned long long) info.st_size;
    }

    if (optind == argc)
        return cu_missing_file_operand("truncate");

    int status = 0;

    for (int index = optind; index < argc; ++index) {
        status |= truncate_one(argv[index], reference_size);
    }

    return status;
}
