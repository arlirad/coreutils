#include "common.h"
#include "read_retry.h"
#include <sys/stat.h>

#include <ctype.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int lines;
    int words;
    int chars;
    int bytes;
    int max_line_length;
} wc_fields;

typedef struct {
    unsigned long lines;
    unsigned long words;
    unsigned long chars;
    unsigned long bytes;
    long          max_line_length;
} wc_counts;

typedef struct {
    int         failed;
    struct stat info;
} wc_file_status;

enum {
    WC_TOTAL_AUTO = 0,
    WC_TOTAL_ALWAYS,
    WC_TOTAL_ONLY,
    WC_TOTAL_NEVER,
};

static int number_width = 1;

static void add_counts(wc_counts* total, const wc_counts* counts) {
    total->lines += counts->lines;
    total->words += counts->words;
    total->chars += counts->chars;
    total->bytes += counts->bytes;

    if (counts->max_line_length > total->max_line_length)
        total->max_line_length = counts->max_line_length;
}

static int write_number(unsigned long value, int* started) {
    char buffer[32];
    int  length =
        snprintf(buffer, sizeof buffer, started != NULL && *started ? " %*lu" : "%*lu",
                 number_width, value);

    if (length < 0 || cu_write_all(CU_STDOUT, buffer, (size_t) length) < 0)
        return -1;

    if (started != NULL)
        *started = 1;

    return 0;
}

static int write_counts(const wc_counts* counts, const wc_fields* fields,
                        const char* name) {
    int started = 0;

    if (fields->lines && write_number(counts->lines, &started) < 0)
        return -1;

    if (fields->words && write_number(counts->words, &started) < 0)
        return -1;

    if (fields->chars && write_number(counts->chars, &started) < 0)
        return -1;

    if (fields->bytes && write_number(counts->bytes, &started) < 0)
        return -1;

    if (fields->max_line_length &&
        write_number((unsigned long) counts->max_line_length, &started) < 0)
        return -1;

    if (name != NULL &&
        (cu_write_all(CU_STDOUT, " ", 1) < 0 || cu_puts_fd(CU_STDOUT, name) < 0))
        return -1;

    return cu_write_all(CU_STDOUT, "\n", 1) < 0 ? -1 : 0;
}

/* One pass over the descriptor: newlines, word starts, bytes and the longest
 * line as the standard tool measures it in the C locale (tabs to the next
 * multiple of 8, printable bytes one column, other control bytes zero). */
static int count_fd(int fd, const char* name, wc_counts* counts) {
    char          buffer[4096];
    unsigned long lines         = 0;
    unsigned long words         = 0;
    unsigned long bytes         = 0;
    long          line_position = 0;
    long          line_length   = 0;
    int           in_word       = 0;

    for (;;) {
        long count = cu_read_retry(fd, buffer, sizeof buffer);
        if (count < 0)
            return cu_error("wc", name);

        if (count == 0)
            break;

        bytes += (unsigned long) count;

        for (long index = 0; index < count; ++index) {
            unsigned char value = (unsigned char) buffer[index];

            switch (value) {
            case '\n':
                ++lines;
                /* Fall through. */
            case '\r':
            case '\f':
                if (line_position > line_length)
                    line_length = line_position;

                line_position = 0;
                in_word       = 0;

                break;
            case '\t':
                line_position += 8 - (line_position % 8);
                in_word = 0;

                break;
            case ' ':
                ++line_position;
                /* Fall through. */
            case '\v':
                in_word = 0;

                break;
            default:
                if (isprint(value))
                    ++line_position;

                int next_word = !isspace(value);

                words += !in_word && next_word;
                in_word = next_word;

                break;
            }
        }
    }

    if (line_position > line_length)
        line_length = line_position;

    counts->lines           = lines;
    counts->words           = words;
    counts->chars           = bytes;
    counts->bytes           = bytes;
    counts->max_line_length = line_length;

    return 0;
}

static int process_file(const char* path, const wc_fields* fields, wc_counts* total,
                        int print) {
    int fd = path == NULL || strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);
    if (fd < 0)
        return cu_error("wc", path);

    wc_counts counts = {0};

    int status = count_fd(fd, path == NULL ? "standard input" : path, &counts);

    /* The standard tool reports the counts it has before a read or close
     * error, so a delayed close failure still finds its line on stdout. */
    if (print && write_counts(&counts, fields, path) < 0)
        status |= 1;

    add_counts(total, &counts);

    if (fd != CU_STDIN)
        status |= cu_close(fd, "wc", path);

    return status;
}

static int selected_fields(const wc_fields* fields) {
    return fields->lines + fields->words + fields->chars + fields->bytes +
           fields->max_line_length;
}

static int compute_number_width(int file_count, char* const* names,
                                const wc_fields* fields, int total_only) {
    if (total_only)
        return 1;

    if (file_count == 0 || (file_count == 1 && selected_fields(fields) == 1))
        return 1;

    int           minimum       = 1;
    unsigned long regular_total = 0;

    for (int index = 0; index < file_count; ++index) {
        struct stat info;

        int status = names[index] == NULL || strcmp(names[index], "-") == 0
                         ? fstat(CU_STDIN, &info)
                         : stat(names[index], &info);

        if (status != 0)
            continue;

        if (!S_ISREG(info.st_mode))
            minimum = 7;
        else
            regular_total += (unsigned long) info.st_size;
    }

    int width = 1;

    while (regular_total >= 10) {
        regular_total /= 10;

        ++width;
    }

    return width < minimum ? minimum : width;
}

static int read_file_names(const char* path, char*** result, int* count) {
    int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);
    if (fd < 0)
        return -1;

    char* data = NULL;

    size_t used     = 0;
    size_t capacity = 0;

    for (;;) {
        char buffer[4096];
        long got = cu_read_retry(fd, buffer, sizeof buffer);

        if (got < 0) {
            free(data);

            if (fd != CU_STDIN)
                close(fd);

            return -1;
        }

        if (got == 0)
            break;

        if (used + (size_t) got + 1 > capacity) {
            size_t next = capacity == 0 ? 8192 : capacity;

            while (next < used + (size_t) got + 1) {
                next *= 2;
            }

            char* grown = realloc(data, next);
            if (grown == NULL) {
                free(data);

                if (fd != CU_STDIN)
                    close(fd);

                return -1;
            }

            data     = grown;
            capacity = next;
        }

        memcpy(data + used, buffer, (size_t) got);

        used += (size_t) got;
    }

    if (fd != CU_STDIN)
        close(fd);

    data[used] = '\0';

    int entries = 0;

    for (size_t index = 0; index < used; ++index) {
        if (data[index] == '\0')
            ++entries;
    }

    if (used != 0 && data[used - 1] != '\0')
        ++entries;

    char** names = malloc(((size_t) entries + 1) * sizeof(char*));
    if (names == NULL) {
        free(data);

        return -1;
    }

    int    entry = 0;
    size_t start = 0;

    for (size_t index = 0; index < used; ++index) {
        if (data[index] != '\0')
            continue;

        names[entry++] = strdup(data + start);
        start          = index + 1;
    }

    if (used != 0 && data[used - 1] != '\0')
        names[entry++] = strdup(data + start);

    names[entry] = NULL;

    *result = names;
    *count  = entries;

    return 0;
}

static int usage(void) {
    cu_usage("wc", "[OPTION]... [FILE]...");

    return 1;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"bytes", no_argument, NULL, 'c'},
        {"chars", no_argument, NULL, 'm'},
        {"lines", no_argument, NULL, 'l'},
        {"words", no_argument, NULL, 'w'},
        {"max-line-length", no_argument, NULL, 'L'},
        {"files0-from", required_argument, NULL, 'F'},
        {"total", required_argument, NULL, 'T'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    wc_fields fields     = {0};
    char*     files_from = NULL;

    int total_mode = WC_TOTAL_AUTO;

    /* main may run more than once in a host test: restart getopt. */
    optind = 0;

    cu_permute_arguments(argc, argv, "clLmw", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "clLmw", long_options, NULL)) != -1) {
        switch (option) {
        case 'c':
            fields.bytes = 1;

            break;
        case 'm':
            fields.chars = 1;

            break;
        case 'l':
            fields.lines = 1;

            break;
        case 'w':
            fields.words = 1;

            break;
        case 'L':
            fields.max_line_length = 1;

            break;
        case 'F':
            files_from = optarg;

            break;
        case 'T':
            if (strcmp(optarg, "auto") == 0)
                total_mode = WC_TOTAL_AUTO;
            else if (strcmp(optarg, "always") == 0)
                total_mode = WC_TOTAL_ALWAYS;
            else if (strcmp(optarg, "only") == 0)
                total_mode = WC_TOTAL_ONLY;
            else if (strcmp(optarg, "never") == 0)
                total_mode = WC_TOTAL_NEVER;
            else
                return usage();

            break;
        case 'h':
            return cu_help(
                "wc", "[OPTION]... [FILE]...",
                "Print newline, word, and byte counts for each FILE, and a "
                "total line if\n"
                "more than one FILE is specified.  A word is a nonempty "
                "sequence of non white\n"
                "space delimited by white space characters or by start or end "
                "of input.\n"
                "\n"
                "The options below may be used to select which counts are "
                "printed, always in\n"
                "the following order: newline, word, character, byte, maximum "
                "line length.\n"
                "\n"
                "  -c, --bytes            print the byte counts\n"
                "  -m, --chars            print the character counts\n"
                "  -l, --lines            print the newline counts\n"
                "      --files0-from=FILE read input from the files specified "
                "by NUL-terminated\n"
                "                              names in FILE; if FILE is -, "
                "read names from standard input\n"
                "  -L, --max-line-length  print the maximum display width\n"
                "  -w, --words            print the word counts\n"
                "      --total=WHEN       when to print a line with total "
                "counts; WHEN can be:\n"
                "                              auto, always, only, never\n"
                "  -h, --help             display this help and exit\n"
                "      --version          output version information and exit");
        case 'V':
            return cu_tool_version("wc");
        default:
            return usage();
        }
    }

    if (selected_fields(&fields) == 0) {
        fields.lines = 1;
        fields.words = 1;
        fields.bytes = 1;
    }

    char** names = NULL;

    int file_count  = 0;
    int names_owned = 0;
    int status      = 0;

    static char* stdin_only[] = {NULL};

    if (files_from != NULL) {
        if (optind < argc) {
            cu_error("wc", "file operands cannot be combined with --files0-from");

            return usage();
        }

        if (read_file_names(files_from, &names, &file_count) != 0)
            return cu_error("wc", files_from);

        names_owned = 1;
    }
    else if (optind < argc) {
        names      = argv + optind;
        file_count = argc - optind;
    }
    else {
        names      = stdin_only;
        file_count = 1;
    }

    number_width =
        compute_number_width(file_count, names, &fields, total_mode == WC_TOTAL_ONLY);

    wc_counts total = {0};

    for (int index = 0; index < file_count; ++index) {
        if (files_from != NULL && names[index][0] == '\0') {
            cu_error("wc", "invalid zero-length file name");

            status = 1;

            continue;
        }

        if (files_from != NULL && strcmp(files_from, "-") == 0 &&
            strcmp(names[index], "-") == 0) {
            cu_error("wc", "when reading file names from standard input, no file name "
                           "of - allowed");

            status = 1;

            continue;
        }

        if (total_mode == WC_TOTAL_ONLY) {
            if (process_file(names[index], &fields, &total, 0) != 0)
                status = 1;
        }
        else if (process_file(names[index], &fields, &total, 1) != 0) {
            status = 1;
        }
    }

    if (total_mode == WC_TOTAL_ALWAYS ||
        (total_mode == WC_TOTAL_AUTO && file_count > 1) || total_mode == WC_TOTAL_ONLY) {
        if (write_counts(&total, &fields, total_mode == WC_TOTAL_ONLY ? NULL : "total") <
            0)
            status = 1;
    }

    if (names_owned) {
        for (int index = 0; index < file_count; ++index) {
            free(names[index]);
        }

        free(names);
    }

    return status;
}
