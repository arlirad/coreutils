#include "common.h"
#include "records.h"

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int           count_bytes;
static int           break_spaces;
static unsigned long width = 80;

static unsigned long adjust_column(unsigned long column, char value) {
    if (count_bytes)
        return column + 1;

    switch (value) {
    case '\t':
        return column + 8 - column % 8;
    case '\b':
        return column == 0 ? 0 : column - 1;
    case '\r':
        return 0;
    }

    return column + 1;
}

static int write_line(cu_buffer* line) {
    if (cu_buffer_flush(line, CU_STDOUT) != 0)
        return -1;

    return cu_puts_fd(CU_STDOUT, "\n");
}

static int fold_fd(int fd) {
    char buffer[4096];

    cu_buffer line;

    unsigned long column = 0;

    cu_buffer_init(&line);

    for (;;) {
        long got = cu_read_some(fd, buffer, sizeof buffer);
        if (got < 0) {
            cu_buffer_free(&line);

            return -1;
        }

        if (got == 0)
            break;

        for (long index = 0; index < got; ++index) {
            char value = buffer[index];
            if (value == '\n') {
                if (cu_buffer_push(&line, value) < 0 ||
                    cu_buffer_flush(&line, CU_STDOUT) != 0) {
                    cu_buffer_free(&line);

                    return -1;
                }

                column = 0;

                continue;
            }

            for (;;) {
                column = adjust_column(column, value);
                if (column > width) {
                    if (break_spaces) {
                        size_t cut   = 0;
                        int    found = 0;

                        for (size_t back = line.length; back-- > 0;) {
                            if (line.data[back] == ' ' || line.data[back] == '\t') {
                                cut   = back + 1;
                                found = 1;

                                break;
                            }
                        }

                        if (found) {
                            if (cu_write_all(CU_STDOUT, line.data, cut) < 0 ||
                                cu_puts_fd(CU_STDOUT, "\n") < 0) {
                                cu_buffer_free(&line);

                                return -1;
                            }

                            size_t rest = line.length - cut;

                            memmove(line.data, line.data + cut, rest);

                            line.length = rest;
                            column      = 0;

                            for (size_t move = 0; move < rest; ++move) {
                                column = adjust_column(column, line.data[move]);
                            }

                            continue;
                        }
                    }

                    if (line.length == 0) {
                        if (cu_buffer_push(&line, value) < 0) {
                            cu_buffer_free(&line);

                            return -1;
                        }

                        break;
                    }

                    if (write_line(&line) != 0) {
                        cu_buffer_free(&line);

                        return -1;
                    }

                    column = 0;

                    continue;
                }

                if (cu_buffer_push(&line, value) < 0) {
                    cu_buffer_free(&line);

                    return -1;
                }

                break;
            }
        }
    }

    int status = 0;

    if (line.length != 0 && write_line(&line) != 0)
        status = 1;

    cu_buffer_free(&line);

    return status;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'b', "bytes", NULL, "count bytes rather than columns"},
        {'s', "spaces", NULL, "break at spaces"},
        {'w', "width", "WIDTH", "use WIDTH columns instead of 80"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("fold", "[OPTION]... [FILE]...",
                           "Wrap input lines in each FILE, writing to standard output.\n"
                           "With no FILE, or when FILE is -, read standard input.",
                           options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("fold", "[OPTION]... [FILE]...");

    return 1;
}

int main(int argc, char** argv) {
    count_bytes  = 0;
    break_spaces = 0;
    width        = 80;

    static const struct option long_options[] = {
        {"bytes", no_argument, NULL, 'b'},       {"spaces", no_argument, NULL, 's'},
        {"width", required_argument, NULL, 'w'}, {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},     {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "bsw:hV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "bsw:hV", long_options, NULL)) != -1) {
        switch (option) {
        case 'b':
            count_bytes = 1;

            break;
        case 's':
            break_spaces = 1;

            break;
        case 'w': {
            char* end = NULL;

            width = strtoul(optarg, &end, 10);

            if (end == optarg || *end != '\0' || width == 0)
                return cu_error("fold", "invalid number of columns");

            break;
        }
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("fold");
        default:
            return usage();
        }
    }

    int status = 0;

    if (optind == argc) {
        status = fold_fd(CU_STDIN);
    }
    else {
        for (int index = optind; index < argc; ++index) {
            const char* path = argv[index];

            int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

            if (fd < 0) {
                char message[256];

                snprintf(message, sizeof message, "%s: %s", path, strerror(errno));

                status = cu_error("fold", message);

                continue;
            }

            status |= fold_fd(fd);

            if (fd != CU_STDIN)
                status |= cu_close(fd, "fold", path) != 0 ? 1 : 0;
        }
    }

    return status;
}
