#include "common.h"
#include "read_retry.h"

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    int number;
    int number_nonblank;
    int squeeze_blank;
    int show_ends;
    int show_nonprinting;
    int show_tabs;
} cat_options;

/* Kept across files, like the standard tool: numbering is continuous and a
 * blank-line run spans file boundaries. */
typedef struct {
    unsigned long line_number;
    int           newline_run;
    int           pending_cr;
} cat_state;

typedef struct {
    char   data[8192];
    size_t used;
    int    failed;
} cat_output;

static void output_flush(cat_output* output) {
    if (output->used == 0)
        return;

    if (cu_write_all(CU_STDOUT, output->data, output->used) < 0)
        output->failed = 1;

    output->used = 0;
}

static void output_char(cat_output* output, char value) {
    if (output->used == sizeof output->data)
        output_flush(output);

    output->data[output->used++] = value;
}

static void output_string(cat_output* output, const char* text) {
    while (*text != '\0') {
        output_char(output, *text++);
    }
}

static void output_line_number(cat_output* output, cat_state* state) {
    char buffer[32];
    int  length = snprintf(buffer, sizeof buffer, "%6lu\t", state->line_number++);

    for (int index = 0; index < length; ++index) {
        output_char(output, buffer[index]);
    }
}

static void output_quoted(cat_output* output, unsigned char value,
                          const cat_options* options) {
    if (options->show_nonprinting) {
        if (value >= 32) {
            if (value < 127) {
                output_char(output, (char) value);
            }
            else if (value == 127) {
                output_string(output, "^?");
            }
            else {
                output_string(output, "M-");

                unsigned char remainder = value - 128;
                if (remainder >= 32) {
                    if (remainder < 127)
                        output_char(output, (char) remainder);
                    else
                        output_string(output, "^?");
                }
                else {
                    output_char(output, '^');
                    output_char(output, (char) (remainder + 64));
                }
            }
        }
        else if (value == '\t' && !options->show_tabs) {
            output_char(output, '\t');
        }
        else {
            output_char(output, '^');
            output_char(output, (char) (value + 64));
        }
    }
    else if (value == '\t' && options->show_tabs) {
        output_string(output, "^I");
    }
    else {
        output_char(output, (char) value);
    }
}

static void process_byte(cat_output* output, cat_state* state, const cat_options* options,
                         unsigned char value) {
    if (value == '\n') {
        /* The run counts newlines since the last ordinary character; the
         * first two are always kept and -s drops the rest. */
        if (++state->newline_run > 0) {
            if (state->newline_run >= 2) {
                state->newline_run = 2;

                if (options->squeeze_blank)
                    return;
            }

            if (options->number && !options->number_nonblank)
                output_line_number(output, state);
        }

        if (options->show_ends) {
            if (state->pending_cr) {
                output_string(output, "^M");

                state->pending_cr = 0;
            }

            output_char(output, '$');
        }

        output_char(output, '\n');

        return;
    }

    if (state->pending_cr) {
        output_char(output, '\r');

        state->pending_cr = 0;
    }

    int at_line_start = state->newline_run >= 0;

    state->newline_run = -1;

    if (at_line_start && options->number)
        output_line_number(output, state);

    /* -E shows a CR that precedes LF as ^M; hold it until the next byte
     * settles whether this is such a pair. */
    if (!options->show_nonprinting && value == '\r' && options->show_ends) {
        state->pending_cr = 1;

        return;
    }

    output_quoted(output, value, options);
}

/* Report a failed cat step with the reason, not just the file name. */
static int cat_error(const char* name) {
    char detail[320];

    snprintf(detail, sizeof detail, "%s: %s", name, strerror(errno));

    return cu_error("cat", detail);
}

static int cat_fd(int fd, const char* name, cat_output* output, cat_state* state,
                  const cat_options* options) {
    char buffer[4096];
    int  status = 0;

    for (;;) {
        long count = cu_read_retry(fd, buffer, sizeof buffer);
        if (count < 0) {
            status |= cat_error(name);

            break;
        }

        if (count == 0)
            break;

        for (long index = 0; index < count; ++index) {
            process_byte(output, state, options, (unsigned char) buffer[index]);
        }

        if (output->failed) {
            status = 1;

            break;
        }
    }

    output_flush(output);

    return status | (output->failed ? 1 : 0);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"number-nonblank", no_argument, NULL, 'b'},
        {"number", no_argument, NULL, 'n'},
        {"squeeze-blank", no_argument, NULL, 's'},
        {"show-nonprinting", no_argument, NULL, 'v'},
        {"show-ends", no_argument, NULL, 'E'},
        {"show-tabs", no_argument, NULL, 'T'},
        {"show-all", no_argument, NULL, 'A'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    cat_options options = {0};

    /* main may run more than once in a host test: restart getopt. */
    optind = 0;

    cu_permute_arguments(argc, argv, "benstuvAETh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "benstuvAETh", long_options, NULL)) != -1) {
        switch (option) {
        case 'b':
            options.number          = 1;
            options.number_nonblank = 1;

            break;
        case 'e':
            options.show_ends        = 1;
            options.show_nonprinting = 1;

            break;
        case 'n':
            options.number = 1;

            break;
        case 's':
            options.squeeze_blank = 1;

            break;
        case 't':
            options.show_tabs        = 1;
            options.show_nonprinting = 1;

            break;
        case 'u':
            /* The output is already unbuffered at the utility level. */
            break;
        case 'v':
            options.show_nonprinting = 1;

            break;
        case 'A':
            options.show_nonprinting = 1;
            options.show_ends        = 1;
            options.show_tabs        = 1;

            break;
        case 'E':
            options.show_ends = 1;

            break;
        case 'T':
            options.show_tabs = 1;

            break;
        case 'h':
            return cu_help("cat", "[OPTION]... [FILE]...",
                           "Concatenate FILE(s) to standard output; - means standard "
                           "input.\n"
                           "\n"
                           "  -A, --show-all           equivalent to -vET\n"
                           "  -b, --number-nonblank    number nonempty output lines, "
                           "overrides -n\n"
                           "  -e                       equivalent to -vE\n"
                           "  -E, --show-ends          display $ at end of each line\n"
                           "  -n, --number             number all output lines\n"
                           "  -s, --squeeze-blank      suppress repeated empty output "
                           "lines\n"
                           "  -t                       equivalent to -vT\n"
                           "  -T, --show-tabs          display TAB characters as ^I\n"
                           "  -u                       (ignored)\n"
                           "  -v, --show-nonprinting   use ^ and M- notation, except "
                           "for LFD and TAB\n"
                           "  -h, --help               display this help and exit\n"
                           "      --version            output version information and "
                           "exit");
        case 'V':
            return cu_tool_version("cat");
        default:
            return cu_usage("cat", "[OPTION]... [FILE]...");
        }
    }

    cat_output output = {{0}, 0, 0};
    cat_state  state  = {1, 0, 0};

    int status = 0;

    if (optind == argc) {
        status |= cat_fd(CU_STDIN, "-", &output, &state, &options);
    }
    else {
        for (int index = optind; index < argc; ++index) {
            const char* path = argv[index];

            if (strcmp(path, "-") == 0) {
                status |= cat_fd(CU_STDIN, "-", &output, &state, &options);

                continue;
            }

            int fd = open(path, O_RDONLY);
            if (fd < 0) {
                status |= cat_error(path);

                continue;
            }

            status |= cat_fd(fd, path, &output, &state, &options);
            status |= cu_close(fd, "cat", path);
        }
    }

    if (state.pending_cr)
        output_char(&output, '\r');

    output_flush(&output);

    if (output.failed)
        status = 1;

    return status != 0;
}
