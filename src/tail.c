#include "common.h"
#include "read_retry.h"

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int           from_end; /* 1: last COUNT, 0: start at COUNT (+N form) */
    int           count_lines;
    unsigned long count;
    int           headers; /* -1 automatic, 0 quiet, 1 verbose */
    int           follow;
    char          delimiter;
} tail_options;

typedef struct {
    char*         data;
    size_t        used;
    size_t        capacity;
    size_t        start;
    unsigned long lines;
} tail_buffer;

static int parse_count(const char* text, unsigned long* value) {
    char* end = NULL;

    errno  = 0;
    *value = strtoul(text, &end, 10);

    if (end == text || errno == ERANGE)
        return -1;

    unsigned long multiplier = 1;

    if (*end != '\0') {
        if (end[1] != '\0')
            return -1;

        switch (*end) {
        case 'b':
            multiplier = 512;

            break;
        case 'k':
        case 'K':
            multiplier = 1024;

            break;
        case 'M':
            multiplier = 1024UL * 1024;

            break;
        case 'G':
            multiplier = 1024UL * 1024 * 1024;

            break;
        default:
            return -1;
        }
    }

    if (*value > ((unsigned long) -1) / multiplier)
        return -1;

    *value *= multiplier;

    return 0;
}

static int print_header(const char* name, int first) {
    if (!first && cu_puts("\n") < 0)
        return -1;

    cu_puts("==> ");
    cu_puts(name);
    cu_puts(" <==\n");

    return 0;
}

static int buffer_reserve(tail_buffer* buffer, size_t extra) {
    if (buffer->used + extra <= buffer->capacity)
        return 0;

    if (buffer->start != 0) {
        size_t length = buffer->used - buffer->start;

        memmove(buffer->data, buffer->data + buffer->start, length);

        buffer->used -= buffer->start;
        buffer->start = 0;

        if (buffer->used + extra <= buffer->capacity)
            return 0;
    }

    size_t next = buffer->capacity == 0 ? 8192 : buffer->capacity;

    while (next < buffer->used + extra) {
        next *= 2;
    }

    char* grown = realloc(buffer->data, next);
    if (grown == NULL)
        return -1;

    buffer->data     = grown;
    buffer->capacity = next;

    return 0;
}

/* Keep only the last COUNT lines of the buffer. */
static void trim_lines(tail_buffer* buffer, unsigned long count, char delimiter) {
    while (buffer->lines > count) {
        size_t position = buffer->start;

        while (position < buffer->used && buffer->data[position] != delimiter) {
            ++position;
        }

        if (position == buffer->used)
            break;

        buffer->start = position + 1;

        --buffer->lines;
    }
}

static int collect_last(int fd, const char* name, const tail_options* options,
                        tail_buffer* buffer) {
    char chunk[4096];

    for (;;) {
        long got = cu_read_retry(fd, chunk, sizeof chunk);
        if (got < 0)
            return cu_error("tail", name);

        if (got == 0)
            break;

        if (buffer_reserve(buffer, (size_t) got) != 0)
            return cu_error("tail", "out of memory");

        memcpy(buffer->data + buffer->used, chunk, (size_t) got);

        for (long index = 0; index < got; ++index) {
            if (chunk[index] == options->delimiter)
                ++buffer->lines;
        }

        buffer->used += (size_t) got;

        if (options->count_lines)
            trim_lines(buffer, options->count, options->delimiter);
        else if (buffer->used - buffer->start > options->count)
            buffer->start = buffer->used - options->count;
    }

    return 0;
}

static int print_buffer(const tail_buffer* buffer) {
    if (buffer->used == buffer->start)
        return 0;

    return cu_write_all(CU_STDOUT, buffer->data + buffer->start,
                        buffer->used - buffer->start) < 0
               ? 1
               : 0;
}

/* Skip the first COUNT-1 units and copy the rest. */
static int copy_from(int fd, const char* name, const tail_options* options) {
    unsigned long skip = options->count > 0 ? options->count - 1 : 0;
    char          chunk[4096];

    for (;;) {
        long got = cu_read_retry(fd, chunk, sizeof chunk);
        if (got < 0)
            return cu_error("tail", name);

        if (got == 0)
            return 0;

        long used = 0;

        if (!options->count_lines) {
            unsigned long take = skip < (unsigned long) got ? skip : (unsigned long) got;

            used = (long) take;
            skip -= take;
        }
        else {
            while (skip != 0 && used < got) {
                if (chunk[used++] == options->delimiter)
                    --skip;
            }
        }

        if (used < got) {
            if (cu_write_all(CU_STDOUT, chunk + used, (size_t) (got - used)) < 0)
                return 1;
        }
    }
}

static int follow_fd(int fd, const char* name) {
    char chunk[4096];

    for (;;) {
        long got = cu_read_retry(fd, chunk, sizeof chunk);
        if (got < 0)
            return cu_error("tail", name);

        if (got > 0) {
            if (cu_write_all(CU_STDOUT, chunk, (size_t) got) < 0)
                return 1;

            continue;
        }

        struct timespec pause = {0, 100 * 1000 * 1000};

        (void) nanosleep(&pause, NULL);
    }
}

static int tail_fd(int fd, const char* name, const tail_options* options) {
    if (!options->from_end) {
        int status = copy_from(fd, name, options);

        return status == 0 && options->follow ? follow_fd(fd, name) : status;
    }

    tail_buffer buffer = {0};

    int status = collect_last(fd, name, options, &buffer);

    if (status == 0)
        status = print_buffer(&buffer);

    free(buffer.data);

    if (status == 0 && options->follow)
        status = follow_fd(fd, name);

    return status;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'c', "bytes", "[-]NUM",
         "output the last NUM bytes; with +NUM start at byte NUM"},
        {'f', "follow", "[=name|descriptor]", "output appended data as the file grows"},
        {'n', "lines", "[-]NUM",
         "output the last NUM lines; with +NUM start at line NUM"},
        {'q', "quiet", NULL, "never output headers giving file names"},
        {'s', "silent", NULL, "never output headers giving file names"},
        {'v', "verbose", NULL, "always output headers giving file names"},
        {'z', "zero-terminated", NULL, "line delimiter is NUL, not newline"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("tail", "[OPTION]... [FILE]...",
                           "Print the last 10 lines of each FILE.  With more than one "
                           "FILE a header names each one.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"bytes", required_argument, NULL, 'c'},
        {"follow", optional_argument, NULL, 'f'},
        {"lines", required_argument, NULL, 'n'},
        {"quiet", no_argument, NULL, 'q'},
        {"silent", no_argument, NULL, 'q'},
        {"verbose", no_argument, NULL, 'v'},
        {"zero-terminated", no_argument, NULL, 'z'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    tail_options options = {1, 1, 10, -1, 0, '\n'};

    int obsolete = 0;

    /* The historical -NUM and +NUM forms. */
    if (argc > 1 && ((argv[1][0] == '-' && argv[1][1] >= '0' && argv[1][1] <= '9') ||
                     (argv[1][0] == '+' && argv[1][1] >= '0' && argv[1][1] <= '9'))) {
        options.from_end = argv[1][0] == '-';

        if (parse_count(argv[1] + 1, &options.count) != 0)
            return cu_usage("tail", "[OPTION]... [FILE]...");

        obsolete = 1;

        for (int index = 1; index + 1 < argc; ++index) {
            argv[index] = argv[index + 1];
        }

        --argc;
    }

    optind = 0;

    cu_permute_arguments(argc, argv, "c:fhn:qvz", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "c:fhn:qvz", long_options, NULL)) != -1) {
        switch (option) {
        case 'c':
        case 'n': {
            const char* value = optarg;

            options.from_end = *value != '+';

            if (*value == '+' || *value == '-')
                ++value;

            if (parse_count(value, &options.count) != 0)
                return cu_usage("tail", "[OPTION]... [FILE]...");

            options.count_lines = option == 'n';

            break;
        }
        case 'f':
            options.follow = 1;

            break;
        case 'q':
            options.headers = 0;

            break;
        case 'v':
            options.headers = 1;

            break;
        case 'z':
            options.delimiter = '\0';

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("tail");
        default:
            return cu_usage("tail", "[OPTION]... [FILE]...");
        }
    }

    (void) obsolete;

    const int files = argc - optind;

    if (options.follow && files > 1)
        return cu_error("tail", "-f with multiple files is not supported");

    if (options.headers < 0)
        options.headers = files > 1;

    int status     = 0;
    int first_file = 1;

    if (files == 0) {
        if (options.headers && print_header("standard input", first_file) < 0)
            return 1;

        return tail_fd(CU_STDIN, "standard input", &options);
    }

    for (int index = optind; index < argc; ++index) {
        const char* name  = argv[index];
        const char* label = name;

        int fd = CU_STDIN;

        if (strcmp(name, "-") == 0)
            label = "standard input";
        else
            fd = open(name, O_RDONLY);

        if (fd < 0) {
            status |= cu_error("tail", name);

            continue;
        }

        if (options.headers && print_header(label, first_file) < 0)
            status |= 1;
        else
            status |= tail_fd(fd, label, &options);

        first_file = 0;

        if (fd != CU_STDIN)
            status |= cu_close(fd, "tail", name);
    }

    return status;
}
