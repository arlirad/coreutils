#include "common.h"
#include "grep_regex.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int invert;
    int numbered;
    int insensitive;
    int names;
} grep_options;

static int parse_options(const char* value, grep_options* options) {
    if (value[1] == '\0')
        return -1;

    for (const char* p = value + 1; *p != '\0'; ++p) {
        switch (*p) {
        case 'h':
            options->names = 0;

            break;
        case 'H':
            options->names = 1;

            break;
        case 'i':
            options->insensitive = 1;

            break;
        case 'n':
            options->numbered = 1;

            break;
        case 'v':
            options->invert = 1;

            break;
        default:
            return -1;
        }
    }

    return 0;
}

static int write_prefix(const char* name, unsigned long number, int numbered) {
    if (name != 0 && (cu_puts_fd(CU_STDOUT, name) < 0 || cu_puts_fd(CU_STDOUT, ":") < 0))
        return -1;

    if (numbered) {
        char prefix[32];
        int  length = snprintf(prefix, sizeof prefix, "%lu:", number);

        if (length < 0 || cu_write_all(CU_STDOUT, prefix, (size_t) length) < 0)
            return -1;
    }

    return 0;
}

static int grep_fd(int fd, const char* name, const gre_regex* regex,
                   const grep_options* options) {
    cu_line_reader reader;

    unsigned long number  = 0;
    int           matched = 0;

    cu_line_reader_init(&reader, fd);

    for (;;) {
        int status = cu_read_line(&reader);
        if (status == 0)
            break;

        if (status < 0) {
            cu_line_reader_destroy(&reader);

            return status == -2 ? cu_error("grep", "out of memory")
                                : cu_error("grep", name);
        }

        char* line = reader.line;

        size_t length = reader.line_length;

        ++number;

        int found = gre_match(regex, line, length);
        if (found < 0) {
            cu_line_reader_destroy(&reader);

            cu_error("grep", "match limit exceeded");

            return 2;
        }

        if ((found != 0) == (options->invert == 0)) {
            matched = 1;

            if (write_prefix(name, number, options->numbered) < 0) {
                cu_line_reader_destroy(&reader);

                return 2;
            }

            if (cu_write_all(CU_STDOUT, line, length) < 0) {
                cu_line_reader_destroy(&reader);

                return 2;
            }

            if (line[length - 1] != '\n' && cu_puts_fd(CU_STDOUT, "\n") < 0) {
                cu_line_reader_destroy(&reader);

                return 2;
            }
        }
    }

    cu_line_reader_destroy(&reader);

    return matched ? 0 : 1;
}

int main(int argc, char** argv) {
    cu_args args;

    cu_args_init(&args, argc, argv);

    grep_options options = {0, 0, 0, -1};

    const char* pattern = 0;

    const char* value;

    while ((value = cu_args_next(&args)) != 0) {
        if (__builtin_strcmp(value, "--help") == 0)
            return cu_help("grep", "[-h] [-H] [-i] [-n] [-v] PATTERN [FILE]...",
                           "Print lines matching the POSIX basic regular expression "
                           "PATTERN; - means "
                           "standard input.\nSupported: ^ $ . * [ ] \\ \\( \\) \\{m,n\\} "
                           "and \\1-\\9.");

        if (cu_is_version(value))
            return cu_tool_version("grep");

        if (args.options && value[0] == '-') {
            if (parse_options(value, &options) != 0)
                return cu_error("grep", "unknown option");

            continue;
        }

        pattern = value;

        break;
    }

    if (pattern == 0)
        return cu_usage("grep", "[-h] [-H] [-i] [-n] [-v] PATTERN [FILE]...");

    gre_regex regex;

    if (gre_compile(&regex, pattern, options.insensitive) != 0) {
        cu_error("grep", "invalid regular expression");

        return 2;
    }

    int match_found = 0;
    int error_seen  = 0;
    int files       = args.index < argc;

    if (options.names < 0)
        options.names = files && argc - args.index > 1;

    if (!files) {
        int status = grep_fd(CU_STDIN, 0, &regex, &options);

        gre_free(&regex);

        return status;
    }

    for (int i = args.index; i < argc; ++i) {
        int fd = __builtin_strcmp(argv[i], "-") == 0 ? CU_STDIN : open(argv[i], O_RDONLY);
        if (fd < 0) {
            cu_error("grep", argv[i]);

            error_seen = 1;

            continue;
        }

        int result = grep_fd(fd, options.names ? argv[i] : 0, &regex, &options);
        if (result == 0)
            match_found = 1;
        else if (result == 2)
            error_seen = 1;

        if (fd != CU_STDIN && cu_close(fd, "grep", argv[i]) != 0)
            error_seen = 1;
    }

    gre_free(&regex);

    if (error_seen)
        return 2;

    return match_found ? 0 : 1;
}
