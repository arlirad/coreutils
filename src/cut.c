#include "common.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>

#define CUT_MAX_FIELD 64

static int selected[CUT_MAX_FIELD + 1];

static int selected_field(unsigned long field) {
    return field <= CUT_MAX_FIELD && selected[field];
}

static int cut_parse_delimiter(const char* value, char* delimiter) {
    if (value[0] != '\0' && value[1] == '\0') {
        *delimiter = value[0];

        return 0;
    }

    if (value[0] != '\\' || value[1] == '\0' || value[2] != '\0')
        return -1;

    if (value[1] == 't')
        *delimiter = '\t';
    else if (value[1] == 'n')
        *delimiter = '\n';
    else if (value[1] == '\\')
        *delimiter = '\\';
    else
        return -1;

    return 0;
}

static int cut_field_list(const char* list) {
    const char* cursor = list;

    if (*cursor == '\0')
        return -1;

    for (;;) {
        const char* item = cursor;
        char*       end;

        unsigned long first;
        unsigned long last;

        if (*item == '-') {
            first = 1;
            last  = strtoul(item + 1, &end, 10);

            if (end == item + 1 || last == 0 || last > CUT_MAX_FIELD)
                return -1;
        }
        else {
            first = strtoul(item, &end, 10);

            if (end == item || first == 0 || first > CUT_MAX_FIELD)
                return -1;

            last = first;

            if (*end == '-') {
                char* range_end;

                last = strtoul(end + 1, &range_end, 10);

                if (range_end == end + 1)
                    last = CUT_MAX_FIELD;
                else if (last == 0 || last > CUT_MAX_FIELD)
                    return -1;

                end = range_end;
            }
        }

        if (first > last)
            return -1;

        for (unsigned long field = first; field <= last; ++field) {
            selected[field] = 1;
        }

        if (*end == '\0')
            break;

        if (*end != ',')
            return -1;

        cursor = end + 1;

        if (*cursor == '\0')
            return -1;
    }

    return 0;
}

static int cut_fd(int fd, const char* name, char delimiter) {
    cu_line_reader reader;

    cu_line_reader_init(&reader, fd);

    for (;;) {
        int status = cu_read_line(&reader);
        if (status == 0)
            break;

        if (status < 0) {
            cu_line_reader_destroy(&reader);

            return status == -2 ? cu_error("cut", "out of memory")
                                : cu_error("cut", name);
        }

        char* cursor = reader.line;

        unsigned long field   = 1;
        int           emitted = 0;

        for (;;) {
            char* end = cursor;

            while (*end != delimiter && *end != '\n' && *end != '\0') {
                ++end;
            }

            char saved = *end;

            *end = '\0';

            if (selected_field(field)) {
                if (emitted && cu_write_all(CU_STDOUT, &delimiter, 1) < 0) {
                    cu_line_reader_destroy(&reader);

                    return 1;
                }

                if (cu_write_all(CU_STDOUT, cursor, strlen(cursor)) < 0) {
                    cu_line_reader_destroy(&reader);

                    return 1;
                }

                emitted = 1;
            }

            if (saved == '\0' || saved == '\n')
                break;

            *end   = saved;
            cursor = end + 1;

            ++field;
        }

        if (cu_puts_fd(CU_STDOUT, "\n") < 0) {
            cu_line_reader_destroy(&reader);

            return 1;
        }
    }

    cu_line_reader_destroy(&reader);

    return 0;
}

int main(int argc, char** argv) {
    cu_args args;

    cu_args_init(&args, argc, argv);

    char delimiter = '\t';

    const char* list = 0;
    const char* value;

    int first_file = -1;

    while ((value = cu_args_next(&args)) != 0) {
        if (cu_is_help(value))
            return cu_help("cut", "-f LIST [-d DELIM] [FILE]...",
                           "Print selected fields from each input line.");

        if (cu_is_version(value))
            return cu_version("cut");

        if (args.options && __builtin_strcmp(value, "-d") == 0) {
            if (args.index >= argc)
                return cu_usage("cut", "-f LIST [-d DELIM] [FILE]...");

            if (cut_parse_delimiter(argv[args.index++], &delimiter) != 0)
                return cu_error("cut", "the delimiter must be a single character");

            continue;
        }

        if (args.options && __builtin_strcmp(value, "-f") == 0) {
            if (args.index >= argc)
                return cu_usage("cut", "-f LIST [-d DELIM] [FILE]...");

            list = argv[args.index++];

            continue;
        }

        if (args.options && value[0] == '-')
            return cu_error("cut", "unknown option");

        if (list == 0)
            return cu_usage("cut", "-f LIST [-d DELIM] [FILE]...");

        first_file = args.index - 1;

        break;
    }

    if (list == 0)
        return cu_usage("cut", "-f LIST [-d DELIM] [FILE]...");

    if (cut_field_list(list) != 0)
        return cu_usage("cut", "-f LIST [-d DELIM] [FILE]...");

    int status = 0;

    if (first_file < 0)
        return cut_fd(CU_STDIN, "standard input", delimiter);

    for (int i = first_file; i < argc; ++i) {
        int fd = __builtin_strcmp(argv[i], "-") == 0 ? CU_STDIN : open(argv[i], O_RDONLY);
        if (fd < 0) {
            cu_error("cut", argv[i]);

            status = 1;

            continue;
        }

        status |= cut_fd(fd, argv[i], delimiter);

        if (fd != CU_STDIN)
            close(fd);
    }

    return status;
}
