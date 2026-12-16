#include "common.h"
#include "records.h"

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int            initial_only;
static unsigned long* tab_stops;
static size_t         tab_stop_count;
static unsigned long  tab_every = 8;

typedef struct {
    unsigned long column;
    int           initial;
} expand_state;

static void free_tab_stops(void) {
    free(tab_stops);

    tab_stops      = NULL;
    tab_stop_count = 0;
    tab_every      = 8;
}

static int parse_tab_stops(const char* text) {
    unsigned long values[256];
    size_t        count = 0;

    const char* cursor = text;

    while (*cursor != '\0') {
        while (*cursor == ' ' || *cursor == '\t' || *cursor == ',') {
            ++cursor;
        }

        if (*cursor == '\0')
            break;

        char* end = NULL;

        unsigned long value = strtoul(cursor, &end, 10);

        if (end == cursor || value == 0 || count == 256)
            return -1;

        if (count != 0 && value <= values[count - 1])
            return -1;

        values[count++] = value;
        cursor          = end;
    }

    if (count == 0)
        return -1;

    if (count == 1) {
        tab_every = values[0];

        return 0;
    }

    tab_stops = malloc(count * sizeof *tab_stops);
    if (tab_stops == NULL)
        return -1;

    memcpy(tab_stops, values, count * sizeof *tab_stops);

    tab_stop_count = count;

    return 0;
}

static unsigned long next_stop(unsigned long column) {
    if (tab_stop_count == 0)
        return (column / tab_every + 1) * tab_every;

    for (size_t index = 0; index < tab_stop_count; ++index) {
        if (tab_stops[index] > column)
            return tab_stops[index];
    }

    return column + 1;
}

static int expand_fd(int fd, expand_state* state, cu_buffer* output) {
    char buffer[4096];

    for (;;) {
        long got = cu_read_some(fd, buffer, sizeof buffer);
        if (got < 0)
            return -1;

        if (got == 0)
            break;

        for (long index = 0; index < got; ++index) {
            char value = buffer[index];
            if (value == '\t') {
                unsigned long stop = next_stop(state->column);

                if (initial_only && !state->initial) {
                    if (cu_buffer_push(output, '\t') < 0)
                        return -1;
                }
                else {
                    while (state->column < stop) {
                        if (cu_buffer_push(output, ' ') < 0)
                            return -1;

                        ++state->column;
                    }
                }

                state->column = stop;
            }
            else if (value == '\b') {
                if (state->column != 0)
                    --state->column;

                if (cu_buffer_push(output, value) < 0)
                    return -1;
            }
            else {
                if (cu_buffer_push(output, value) < 0)
                    return -1;

                if (value == '\n') {
                    state->column  = 0;
                    state->initial = 1;
                }
                else {
                    ++state->column;

                    if (value != ' ')
                        state->initial = 0;
                }
            }

            if (output->length >= 8192 && cu_buffer_flush(output, CU_STDOUT) != 0)
                return -1;
        }
    }

    return cu_buffer_flush(output, CU_STDOUT);
}

static int print_help(void) {
    static const cu_option options[] = {
        {'i', "initial", NULL, "do not convert tabs after non blanks"},
        {'t', "tabs", "LIST", "use comma separated LIST of tab positions"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "expand", "[OPTION]... [FILE]...",
        "Convert tabs in each FILE to spaces, writing to standard output.\n"
        "With no FILE, or when FILE is -, read standard input.",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("expand", "[OPTION]... [FILE]...");

    return 1;
}

int main(int argc, char** argv) {
    initial_only = 0;

    free_tab_stops();

    static const struct option long_options[] = {
        {"initial", no_argument, NULL, 'i'},
        {"tabs", required_argument, NULL, 't'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "it:hV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "it:hV", long_options, NULL)) != -1) {
        switch (option) {
        case 'i':
            initial_only = 1;

            break;
        case 't':
            if (parse_tab_stops(optarg) != 0)
                return cu_error("expand", "invalid tab size");

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("expand");
        default:
            return usage();
        }
    }

    expand_state state = {0, 1};
    cu_buffer    output;

    int status = 0;

    cu_buffer_init(&output);

    if (optind == argc) {
        if (expand_fd(CU_STDIN, &state, &output) != 0)
            status = cu_error("expand", "read error");
    }
    else {
        for (int index = optind; index < argc; ++index) {
            const char* path = argv[index];

            int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

            if (fd < 0) {
                char message[256];

                snprintf(message, sizeof message, "%s: %s", path, strerror(errno));

                status = cu_error("expand", message);

                continue;
            }

            if (expand_fd(fd, &state, &output) != 0)
                status = cu_error("expand", "read error");

            if (fd != CU_STDIN)
                status |= cu_close(fd, "expand", path) != 0 ? 1 : 0;
        }
    }

    cu_buffer_free(&output);
    free_tab_stops();

    return status;
}
