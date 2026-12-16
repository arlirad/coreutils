#include "common.h"
#include "records.h"

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    cu_record_list lines;
} paste_input;

static char*  delimiters;
static size_t delimiter_count;
static int    serial;
static int    zero_terminated;

static char terminator(void) {
    return zero_terminated ? '\0' : '\n';
}

static void free_delimiters(void) {
    free(delimiters);

    delimiters      = NULL;
    delimiter_count = 0;
}

static int set_delimiters(const char* text) {
    free_delimiters();

    size_t length = strlen(text);
    if (length == 0)
        return 0;

    delimiters = malloc(length);
    if (delimiters == NULL)
        return -1;

    size_t used = 0;

    for (size_t index = 0; index < length; ++index) {
        char value = text[index];

        if (value == '\\' && index + 1 < length) {
            value = text[++index];
            if (value == 'n')
                value = '\n';
            else if (value == 't')
                value = '\t';
            else if (value == '0')
                value = '\0';
        }

        delimiters[used++] = value;
    }

    delimiter_count = used;

    return 0;
}

static int write_delimiter(size_t* index) {
    if (delimiter_count == 0) {
        ++*index;

        return 0;
    }

    char value = delimiters[*index % delimiter_count];

    ++*index;

    if (value == '\0')
        return 0;

    return cu_write_all(CU_STDOUT, &value, 1);
}

static int write_terminator(void) {
    char ending = terminator();

    return cu_write_all(CU_STDOUT, &ending, 1);
}

static int paste_parallel(paste_input* inputs, size_t count) {
    size_t rows = 0;

    for (size_t index = 0; index < count; ++index) {
        if (inputs[index].lines.count > rows)
            rows = inputs[index].lines.count;
    }

    for (size_t row = 0; row < rows; ++row) {
        size_t delimiter = 0;

        for (size_t index = 0; index < count; ++index) {
            if (row < inputs[index].lines.count) {
                const cu_record* line = &inputs[index].lines.records[row];

                if (cu_write_all(CU_STDOUT, line->data, line->length) < 0)
                    return -1;
            }

            if (index + 1 < count && write_delimiter(&delimiter) != 0)
                return -1;
        }

        if (write_terminator() != 0)
            return -1;
    }

    return 0;
}

static int paste_serial(paste_input* inputs, size_t count) {
    for (size_t index = 0; index < count; ++index) {
        if (inputs[index].lines.count == 0)
            continue;

        size_t delimiter = 0;

        for (size_t line = 0; line < inputs[index].lines.count; ++line) {
            if (line != 0 && write_delimiter(&delimiter) != 0)
                return -1;

            const cu_record* record = &inputs[index].lines.records[line];

            if (cu_write_all(CU_STDOUT, record->data, record->length) < 0)
                return -1;
        }

        if (write_terminator() != 0)
            return -1;
    }

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'d', "delimiters", "LIST", "reuse characters from LIST instead of TABs"},
        {'s', "serial", NULL, "paste one file at a time instead of in parallel"},
        {'z', "zero-terminated", NULL, "line delimiter is NUL, not newline"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("paste", "[OPTION]... [FILE]...",
                           "Merge lines of files: write lines consisting of the\n"
                           "sequentially corresponding lines of each FILE, separated by\n"
                           "TAB, to standard output.  With no FILE, read standard input.",
                           options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("paste", "[OPTION]... [FILE]...");

    return 1;
}

int main(int argc, char** argv) {
    serial          = 0;
    zero_terminated = 0;

    if (set_delimiters("\t") != 0)
        return cu_error("paste", "out of memory");

    static const struct option long_options[] = {
        {"delimiters", required_argument, NULL, 'd'}, {"serial", no_argument, NULL, 's'},
        {"zero-terminated", no_argument, NULL, 'z'},  {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},          {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "d:szhV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "d:szhV", long_options, NULL)) != -1) {
        switch (option) {
        case 'd':
            if (set_delimiters(optarg) != 0)
                return cu_error("paste", "out of memory");

            break;
        case 's':
            serial = 1;

            break;
        case 'z':
            zero_terminated = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("paste");
        default:
            return usage();
        }
    }

    size_t count = argc > optind ? (size_t) (argc - optind) : 1;

    paste_input* inputs = calloc(count, sizeof *inputs);

    if (inputs == NULL) {
        free_delimiters();

        return cu_error("paste", "out of memory");
    }

    int status = 0;

    for (size_t index = 0; index < count; ++index) {
        const char* path = argc > optind ? argv[optind + (int) index] : "-";

        int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

        cu_record_list_init(&inputs[index].lines);

        if (fd < 0) {
            char message[256];

            snprintf(message, sizeof message, "%s: %s", path, strerror(errno));

            status = cu_error("paste", message);

            continue;
        }

        if (cu_read_records(fd, terminator(), &inputs[index].lines) != 0) {
            cu_error("paste", "out of memory or read error");

            status = 1;
        }

        if (fd != CU_STDIN && cu_close(fd, "paste", path) != 0)
            status = 1;
    }

    if (status == 0) {
        int written =
            serial ? paste_serial(inputs, count) : paste_parallel(inputs, count);
        if (written != 0) {
            cu_error("paste", "write error");

            status = 1;
        }
    }

    for (size_t index = 0; index < count; ++index) {
        cu_record_list_free(&inputs[index].lines);
    }

    free(inputs);
    free_delimiters();

    return status;
}
