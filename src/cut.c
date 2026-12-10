#include "common.h"
#include "read_retry.h"

#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    CUT_BYTES = 0,
    CUT_CHARS,
    CUT_FIELDS,
};

typedef struct {
    unsigned long first;
    unsigned long last;
} cut_range;

typedef struct {
    cut_range* ranges;
    size_t     count;
    size_t     capacity;
} cut_selection;

static cut_selection selection;

static unsigned char delimiter = '\t';
static int           delimiter_given;
static int           only_delimited;
static int           line_zero;
static int           complement;
static const char*   output_delimiter;

static void error_message(const char* format, ...) {
    char buffer[256];

    va_list arguments;

    va_start(arguments, format);
    vsnprintf(buffer, sizeof buffer, format, arguments);
    va_end(arguments);

    cu_puts_fd(CU_STDERR, "cut: ");
    cu_puts_fd(CU_STDERR, buffer);
    cu_puts_fd(CU_STDERR, "\n");
}

static void try_help(void) {
    cu_puts_fd(CU_STDERR, "Try 'cut --help' for more information.\n");
}

static int selection_add(unsigned long first, unsigned long last) {
    if (selection.count == selection.capacity) {
        size_t next = selection.capacity == 0 ? 8 : selection.capacity * 2;

        cut_range* grown = realloc(selection.ranges, next * sizeof(cut_range));

        if (grown == NULL)
            return -1;

        selection.ranges   = grown;
        selection.capacity = next;
    }

    selection.ranges[selection.count].first = first;
    selection.ranges[selection.count].last  = last;

    ++selection.count;

    return 0;
}

static int range_compare(const void* left, const void* right) {
    const cut_range* first  = (const cut_range*) left;
    const cut_range* second = (const cut_range*) right;

    if (first->first != second->first)
        return first->first < second->first ? -1 : 1;

    if (first->last != second->last)
        return first->last < second->last ? -1 : 1;

    return 0;
}

static void selection_normalize(void) {
    if (selection.count == 0)
        return;

    qsort(selection.ranges, selection.count, sizeof(cut_range), range_compare);

    size_t merged = 1;

    for (size_t index = 1; index < selection.count; ++index) {
        cut_range* previous = &selection.ranges[merged - 1];
        cut_range* current  = &selection.ranges[index];

        if (current->first <= previous->last) {
            if (current->last > previous->last)
                previous->last = current->last;
        }
        else {
            selection.ranges[merged] = *current;

            ++merged;
        }
    }

    selection.count = merged;
}

/* Replace the selection with its complement over [1, ULONG_MAX]. */
static void selection_complement(void) {
    cut_selection inverted = {0};

    cut_selection saved = selection;

    selection = inverted;

    unsigned long start = 1;

    for (size_t index = 0; index < saved.count; ++index) {
        if (start < saved.ranges[index].first &&
            selection_add(start, saved.ranges[index].first - 1) != 0)
            return;

        if (saved.ranges[index].last == ULONG_MAX) {
            start = ULONG_MAX;

            break;
        }

        start = saved.ranges[index].last + 1;
    }

    if (start <= ULONG_MAX)
        (void) selection_add(start, ULONG_MAX);

    free(saved.ranges);
}

static int selection_contains(unsigned long value) {
    for (size_t index = 0; index < selection.count; ++index) {
        if (value < selection.ranges[index].first)
            return 0;

        if (value <= selection.ranges[index].last)
            return 1;
    }

    return 0;
}

static int parse_number(const char* text, char** end, unsigned long* value) {
    errno  = 0;
    *value = strtoul(text, end, 10);

    if (*end == text)
        return 0;

    return errno == ERANGE ? -1 : 1;
}

/* LIST is a comma separated set of N, N-M, N- and -M ranges. */
static int parse_list(const char* list, int fields) {
    const char* label = fields ? "field" : "byte/character";

    if (*list == '\0')
        return 0;

    for (;;) {
        unsigned long first;
        unsigned long last;

        char* end;

        if (*list == '-') {
            int status = parse_number(list + 1, &end, &last);
            if (status == 0) {
                error_message("invalid range with no endpoint: -");
                try_help();

                return -1;
            }

            if (status < 0) {
                error_message(fields ? "field number '%s' is too large"
                                     : "byte/character offset '%s' is too large",
                              list + 1);
                try_help();

                return -1;
            }

            first = 1;

            if (last == 0) {
                error_message("invalid decreasing range");
                try_help();

                return -1;
            }
        }
        else {
            int status = parse_number(list, &end, &first);
            if (status == 0) {
                error_message("%s", fields
                                        ? "fields are numbered from 1"
                                        : "byte/character positions are numbered from 1");

                try_help();

                return -1;
            }

            if (status < 0) {
                error_message(fields ? "field number '%s' is too large"
                                     : "byte/character offset '%s' is too large",
                              list);
                try_help();

                return -1;
            }

            if (first == 0) {
                error_message("%s", fields
                                        ? "fields are numbered from 1"
                                        : "byte/character positions are numbered from 1");
                try_help();

                return -1;
            }

            last = first;

            if (*end == '-') {
                if (end[1] == '\0' || end[1] == ',') {
                    last = ULONG_MAX;
                    end += 1;
                }
                else {
                    char* range_end;

                    status = parse_number(end + 1, &range_end, &last);

                    if (status <= 0) {
                        error_message("invalid %s range", label);
                        try_help();

                        return -1;
                    }

                    if (last < first) {
                        error_message("invalid decreasing range");
                        try_help();

                        return -1;
                    }

                    if (*range_end != '\0' && *range_end != ',') {
                        error_message("invalid %s range", label);
                        try_help();

                        return -1;
                    }

                    end = range_end;
                }
            }
        }

        if (selection_add(first, last) != 0) {
            cu_error("cut", "out of memory");

            return -1;
        }

        if (*end == '\0')
            return 0;

        if (*end != ',') {
            error_message("invalid %s range", label);
            try_help();

            return -1;
        }

        list = end + 1;
    }
}

static int write_bytes(const void* data, size_t length) {
    return cu_write_all(CU_STDOUT, data, length);
}

static int write_string(const char* text) {
    return write_bytes(text, strlen(text));
}

static int cut_record(const char* line, size_t length, int mode) {
    char terminator = line_zero ? '\0' : '\n';
    int  status     = 0;

    if (mode == CUT_FIELDS) {
        if (memchr(line, delimiter, length) == NULL) {
            if (only_delimited)
                return 0;

            if (write_bytes(line, length) < 0)
                status = 1;

            if (write_bytes(&terminator, 1) < 0)
                status = 1;

            return status;
        }

        unsigned long field   = 1;
        int           emitted = 0;
        size_t        start   = 0;

        for (;;) {
            size_t stop = start;

            while (stop < length && line[stop] != (char) delimiter) {
                ++stop;
            }

            if (selection_contains(field)) {
                if (emitted) {
                    if (output_delimiter != NULL) {
                        if (write_string(output_delimiter) < 0)
                            status = 1;
                    }
                    else if (write_bytes(&delimiter, 1) < 0) {
                        status = 1;
                    }
                }

                if (write_bytes(line + start, stop - start) < 0)
                    status = 1;

                emitted = 1;
            }

            if (stop == length)
                break;

            start = stop + 1;

            ++field;
        }
    }
    else {
        int emitted = 0;

        for (size_t index = 0; index < selection.count; ++index) {
            unsigned long first = selection.ranges[index].first;
            unsigned long last  = selection.ranges[index].last;

            if (first > length)
                continue;

            if (last > length)
                last = length;

            if (emitted && output_delimiter != NULL) {
                if (write_string(output_delimiter) < 0)
                    status = 1;
            }

            if (write_bytes(line + first - 1, (size_t) (last - first + 1)) < 0)
                status = 1;

            emitted = 1;
        }
    }

    if (write_bytes(&terminator, 1) < 0)
        status = 1;

    return status;
}

static int cut_fd(int fd, const char* name, int mode) {
    char* line = NULL;

    size_t used     = 0;
    size_t capacity = 0;

    char buffer[4096];

    char record_end = line_zero ? '\0' : '\n';

    int status = 0;

    for (;;) {
        long count = cu_read_retry(fd, buffer, sizeof buffer);
        if (count < 0) {
            free(line);

            return cu_error("cut", name);
        }

        if (count == 0)
            break;

        for (long index = 0; index < count; ++index) {
            if (buffer[index] == record_end) {
                if (cut_record(line, used, mode) != 0)
                    status = 1;

                used = 0;

                continue;
            }

            if (used == capacity) {
                size_t next = capacity == 0 ? 256 : capacity * 2;

                char* grown = realloc(line, next);

                if (grown == NULL) {
                    free(line);

                    return cu_error("cut", "out of memory");
                }

                line     = grown;
                capacity = next;
            }

            line[used++] = buffer[index];
        }
    }

    if (used > 0 && cut_record(line, used, mode) != 0)
        status = 1;

    free(line);

    return status;
}

static int print_help(void) {
    return cu_help(
        "cut", "OPTION... [FILE]...",
        "Print selected parts of lines from each FILE to standard output.\n"
        "\n"
        "  -b, --bytes=LIST        select only these bytes\n"
        "  -c, --characters=LIST   select only these characters\n"
        "  -d, --delimiter=DELIM   use DELIM instead of TAB for field delimiter\n"
        "  -f, --fields=LIST       select only these fields; also print any line\n"
        "                            that contains no delimiter character, unless -s\n"
        "  -s, --only-delimited    do not print lines not containing delimiters\n"
        "      --complement        complement the set of selected bytes, characters\n"
        "                            or fields\n"
        "      --output-delimiter=STRING  use STRING as the output delimiter\n"
        "                            the default is to use the input delimiter\n"
        "  -z, --zero-terminated   line delimiter is NUL, not newline\n"
        "  -h, --help              display this help and exit\n"
        "      --version           output version information and exit");
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"bytes", required_argument, NULL, 'b'},
        {"characters", required_argument, NULL, 'c'},
        {"fields", required_argument, NULL, 'f'},
        {"delimiter", required_argument, NULL, 'd'},
        {"only-delimited", no_argument, NULL, 's'},
        {"zero-terminated", no_argument, NULL, 'z'},
        {"complement", no_argument, NULL, 1000},
        {"output-delimiter", required_argument, NULL, 1001},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    const char* list = NULL;

    int mode = -1;

    optind = 0;

    cu_permute_arguments(argc, argv, "b:c:d:f:szh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "b:c:d:f:szh", long_options, NULL)) != -1) {
        switch (option) {
        case 'b':
        case 'c':
        case 'f':
            if (mode != -1) {
                error_message("only one list may be specified");
                try_help();

                return 1;
            }

            mode = option == 'b' ? CUT_BYTES : option == 'c' ? CUT_CHARS : CUT_FIELDS;
            list = optarg;

            break;
        case 'd':
            delimiter_given = 1;

            if (optarg[0] == '\0') {
                delimiter = '\0';
            }
            else if (optarg[1] != '\0') {
                error_message("the delimiter must be a single character");
                try_help();

                return 1;
            }
            else {
                delimiter = (unsigned char) optarg[0];
            }

            break;
        case 's':
            only_delimited = 1;

            break;
        case 'z':
            line_zero = 1;

            break;
        case 1000:
            complement = 1;

            break;
        case 1001:
            output_delimiter = optarg;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("cut");
        default:
            try_help();

            return 1;
        }
    }

    if (mode == -1) {
        error_message("you must specify a list of bytes, characters, or fields");
        try_help();

        return 1;
    }

    if (delimiter_given && mode != CUT_FIELDS) {
        error_message("an input delimiter makes sense\n\tonly when operating on fields");
        try_help();

        return 1;
    }

    if (only_delimited && mode != CUT_FIELDS) {
        error_message("suppressing non-delimited lines makes sense\n\tonly when "
                      "operating on fields");
        try_help();

        return 1;
    }

    if (parse_list(list, mode == CUT_FIELDS) != 0)
        return 1;

    selection_normalize();

    if (complement)
        selection_complement();

    int status = 0;

    if (optind == argc) {
        status = cut_fd(CU_STDIN, "standard input", mode);
    }
    else {
        for (int index = optind; index < argc; ++index) {
            const char* path = argv[index];

            int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

            if (fd < 0) {
                cu_error("cut", path);

                status = 1;

                continue;
            }

            status |= cut_fd(fd, path, mode);

            if (fd != CU_STDIN)
                status |= cu_close(fd, "cut", path);
        }
    }

    free(selection.ranges);

    return status;
}
