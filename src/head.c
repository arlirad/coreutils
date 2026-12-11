#include "common.h"
#include "read_retry.h"

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEAD_DEFAULT_LINES 10

typedef struct {
    int           count_lines; /* -n (1) versus -c (0) */
    int           elide;       /* negative count: drop the last COUNT units */
    unsigned long count;
    int           headers;   /* -1 automatic, 0 quiet, 1 verbose */
    char          delimiter; /* '\n', or '\0' with -z */
} head_options;

/* A sliding window used by the negative forms: data[start, used) is the tail
 * kept so far, and everything before it has been written. */
typedef struct {
    char*  data;
    size_t start;
    size_t used;
    size_t capacity;
} head_window;

static int window_reserve(head_window* window, size_t extra) {
    if (window->used + extra <= window->capacity)
        return 0;

    if (window->start != 0) {
        memmove(window->data, window->data + window->start, window->used - window->start);

        window->used -= window->start;
        window->start = 0;

        if (window->used + extra <= window->capacity)
            return 0;
    }

    size_t next = window->capacity == 0 ? 8192 : window->capacity;

    while (next < window->used + extra) {
        next *= 2;
    }

    char* grown = realloc(window->data, next);
    if (grown == NULL)
        return -1;

    window->data     = grown;
    window->capacity = next;

    return 0;
}

static int window_append(head_window* window, const char* bytes, size_t length) {
    if (window_reserve(window, length) != 0)
        return -1;

    memcpy(window->data + window->used, bytes, length);

    window->used += length;

    return 0;
}

static int window_write(head_window* window, size_t length) {
    if (length != 0 && cu_write_all(CU_STDOUT, window->data + window->start, length) < 0)
        return -1;

    window->start += length;

    return 0;
}

static int copy_positive_bytes(int fd, const char* name, unsigned long limit) {
    char buffer[4096];

    while (limit != 0) {
        size_t wanted = limit < sizeof buffer ? (size_t) limit : sizeof buffer;
        long   count  = cu_read_retry(fd, buffer, wanted);

        if (count < 0)
            return cu_error("head", name);

        if (count == 0)
            return 0;

        if (cu_write_all(CU_STDOUT, buffer, (size_t) count) < 0)
            return 1;

        limit -= (unsigned long) count;
    }

    return 0;
}

static int copy_positive_lines(int fd, const char* name, unsigned long limit,
                               char delimiter) {
    char          buffer[4096];
    unsigned long lines = 0;

    while (lines < limit) {
        long count = cu_read_retry(fd, buffer, sizeof buffer);
        if (count < 0)
            return cu_error("head", name);

        if (count == 0)
            return 0;

        long used = 0;

        while (used < count) {
            if (buffer[used++] == delimiter && ++lines == limit)
                break;
        }

        if (cu_write_all(CU_STDOUT, buffer, (size_t) used) < 0)
            return 1;
    }

    return 0;
}

static int copy_all(int fd, const char* name) {
    char buffer[4096];

    for (;;) {
        long count = cu_read_retry(fd, buffer, sizeof buffer);
        if (count < 0)
            return cu_error("head", name);

        if (count == 0)
            return 0;

        if (cu_write_all(CU_STDOUT, buffer, (size_t) count) < 0)
            return 1;
    }
}

static int elide_bytes(int fd, const char* name, unsigned long keep) {
    head_window window = {0};

    char buffer[4096];

    for (;;) {
        long count = cu_read_retry(fd, buffer, sizeof buffer);
        if (count < 0) {
            free(window.data);

            return cu_error("head", name);
        }

        if (count == 0)
            break;

        if (window_append(&window, buffer, (size_t) count) != 0) {
            free(window.data);

            return cu_error("head", "out of memory");
        }

        size_t pending = window.used - window.start;

        if (pending > keep && window_write(&window, pending - keep) < 0) {
            free(window.data);

            return 1;
        }
    }

    free(window.data);

    return 0;
}

/* First complete line in [start, used), delimiter included. */
static size_t first_line_end(const head_window* window, char delimiter) {
    for (size_t index = window->start; index < window->used; ++index) {
        if (window->data[index] == delimiter)
            return index + 1 - window->start;
    }

    return 0;
}

static int elide_lines(int fd, const char* name, unsigned long keep, char delimiter) {
    head_window window = {0};

    char          buffer[4096];
    unsigned long lines = 0;

    for (;;) {
        long count = cu_read_retry(fd, buffer, sizeof buffer);
        if (count < 0) {
            free(window.data);

            return cu_error("head", name);
        }

        if (count == 0)
            break;

        if (window_append(&window, buffer, (size_t) count) != 0) {
            free(window.data);

            return cu_error("head", "out of memory");
        }

        for (size_t index = window.used - (size_t) count; index < window.used; ++index) {
            if (window.data[index] == delimiter)
                ++lines;
        }

        while (lines > keep) {
            size_t length = first_line_end(&window, delimiter);

            if (length == 0 || window_write(&window, length) < 0) {
                free(window.data);

                return 1;
            }

            --lines;
        }
    }

    int partial = window.used > window.start && window.data[window.used - 1] != delimiter;

    unsigned long drop = keep;

    if (partial && drop > 0)
        --drop;

    while (lines > drop) {
        size_t length = first_line_end(&window, delimiter);

        if (length == 0 || window_write(&window, length) < 0) {
            free(window.data);

            return 1;
        }

        --lines;
    }

    free(window.data);

    return 0;
}

static int print_header(const char* name, int first) {
    if (!first && cu_puts("\n") < 0)
        return -1;

    if (cu_puts("==> ") < 0 || cu_puts(name) < 0)
        return -1;

    return cu_puts(" <==\n");
}

static int copy_fd(int fd, const char* name, const head_options* options) {
    if (!options->elide)
        return options->count_lines
                   ? copy_positive_lines(fd, name, options->count, options->delimiter)
                   : copy_positive_bytes(fd, name, options->count);

    return options->count_lines
               ? elide_lines(fd, name, options->count, options->delimiter)
               : elide_bytes(fd, name, options->count);
}

static int parse_count(const char* text, unsigned long* value, int* elide) {
    *elide = 0;

    if (*text == '-') {
        *elide = 1;

        ++text;
    }

    if (*text < '0' || *text > '9')
        return -1;

    errno = 0;

    char* end = NULL;

    unsigned long number = strtoul(text, &end, 10);

    if (errno == ERANGE)
        return -1;

    unsigned long multiplier = 1;

    if (*end != '\0') {
        const char* suffix = end;

        if (strcmp(suffix, "b") == 0)
            multiplier = 512;
        else if (strcmp(suffix, "k") == 0 || strcmp(suffix, "K") == 0)
            multiplier = 1024;
        else if (strcmp(suffix, "kB") == 0 || strcmp(suffix, "KB") == 0)
            multiplier = 1000;
        else if (strcmp(suffix, "M") == 0)
            multiplier = 1024UL * 1024;
        else if (strcmp(suffix, "MB") == 0)
            multiplier = 1000UL * 1000;
        else if (strcmp(suffix, "G") == 0)
            multiplier = 1024UL * 1024 * 1024;
        else if (strcmp(suffix, "GB") == 0)
            multiplier = 1000UL * 1000 * 1000;
        else
            return -1;
    }

    if (number > ((unsigned long) -1) / multiplier)
        return -1;

    *value = number * multiplier;

    return 0;
}

static int usage(void) {
    cu_usage("head", "[OPTION]... [FILE]...");

    return 1;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"bytes", required_argument, NULL, 'c'},
        {"lines", required_argument, NULL, 'n'},
        {"quiet", no_argument, NULL, 'q'},
        {"silent", no_argument, NULL, 'q'},
        {"verbose", no_argument, NULL, 'v'},
        {"zero-terminated", no_argument, NULL, 'z'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    head_options options = {1, 0, HEAD_DEFAULT_LINES, -1, '\n'};

    /* The historical -NUM (optionally -NUMc) form, still accepted by GNU. */
    if (argc > 1 && argv[1][0] == '-' && argv[1][1] >= '0' && argv[1][1] <= '9') {
        const char* digits = argv[1] + 1;

        size_t length = strlen(digits);
        int    bytes  = digits[length - 1] == 'c';

        char number[32];

        size_t number_length = bytes ? length - 1 : length;

        if (number_length >= sizeof number)
            return usage();

        memcpy(number, digits, number_length);

        number[number_length] = '\0';

        if (parse_count(number, &options.count, &options.elide) != 0)
            return usage();

        options.count_lines = bytes ? 0 : 1;

        /* Consume the historical option so getopt does not reject "-NUM". */
        for (int index = 1; index + 1 < argc; ++index) {
            argv[index] = argv[index + 1];
        }

        --argc;
    }

    /* main may run more than once in a host test: restart getopt. */
    optind = 0;

    cu_permute_arguments(argc, argv, "c:n:qvzh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "c:n:qvzh", long_options, NULL)) != -1) {
        switch (option) {
        case 'c':
        case 'n':
            if (parse_count(optarg, &options.count, &options.elide) != 0)
                return usage();

            options.count_lines = option == 'n';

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
            return cu_help(
                "head", "[OPTION]... [FILE]...",
                "Print the first 10 lines of each FILE; with more than one FILE, a "
                "header names each file.\n"
                "\n"
                "  -c, --bytes=[-]NUM    print the first NUM bytes; with -NUM, print all "
                "but the last NUM\n"
                "  -n, --lines=[-]NUM    print the first NUM lines instead of the first "
                "10; with -NUM, print all but the last NUM\n"
                "  -q, --quiet, --silent  never print headers giving file names\n"
                "  -v, --verbose         always print headers giving file names\n"
                "  -z, --zero-terminated line delimiter is NUL, not newline\n"
                "  -h, --help            display this help and exit\n"
                "      --version         output version information and exit");
        case 'V':
            return cu_tool_version("head");
        default:
            return usage();
        }
    }

    if (options.headers < 0)
        options.headers = argc - optind > 1;

    int status     = 0;
    int first_file = 1;

    if (optind == argc) {
        if (options.headers && print_header("standard input", first_file) < 0)
            return 1;

        return copy_fd(CU_STDIN, "standard input", &options);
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
            status |= cu_error("head", name);

            continue;
        }

        if (options.headers && print_header(label, first_file) < 0)
            status |= 1;
        else
            status |= copy_fd(fd, label, &options);

        first_file = 0;

        if (fd != CU_STDIN)
            status |= cu_close(fd, "head", name);
    }

    return status;
}
