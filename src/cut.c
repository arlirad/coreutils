#include "common.h"

#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define CUT_LIST_OK 0
#define CUT_LIST_INVALID (-1)
#define CUT_LIST_TOO_LARGE (-2)
#define CUT_LIST_OUT_OF_MEMORY (-3)

typedef struct {
    unsigned long first;
    unsigned long last;
} cut_range;

typedef struct {
    cut_range* ranges;
    size_t     count;
    size_t     capacity;
} cut_selection;

static void cut_selection_init(cut_selection* selection) {
    selection->ranges   = 0;
    selection->count    = 0;
    selection->capacity = 0;
}

static void cut_selection_destroy(cut_selection* selection) {
    free(selection->ranges);
    cut_selection_init(selection);
}

static int cut_selection_add(cut_selection* selection, unsigned long first,
                             unsigned long last) {
    if (selection->count == selection->capacity) {
        size_t next_capacity = selection->capacity == 0 ? 8 : selection->capacity * 2;

        cut_range* grown =
            realloc(selection->ranges, next_capacity * sizeof *selection->ranges);
        if (grown == 0)
            return -1;

        selection->ranges   = grown;
        selection->capacity = next_capacity;
    }

    selection->ranges[selection->count].first = first;
    selection->ranges[selection->count].last  = last;

    ++selection->count;

    return 0;
}

static int cut_range_compare(const void* left, const void* right) {
    const cut_range* first  = (const cut_range*) left;
    const cut_range* second = (const cut_range*) right;

    if (first->first != second->first)
        return first->first < second->first ? -1 : 1;

    if (first->last != second->last)
        return first->last < second->last ? -1 : 1;

    return 0;
}

static void cut_selection_normalize(cut_selection* selection) {
    if (selection->count == 0)
        return;

    qsort(selection->ranges, selection->count, sizeof *selection->ranges,
          cut_range_compare);

    size_t merged = 1;

    for (size_t index = 1; index < selection->count; ++index) {
        cut_range* previous = &selection->ranges[merged - 1];
        cut_range* current  = &selection->ranges[index];

        if (current->first <= previous->last) {
            if (current->last > previous->last)
                previous->last = current->last;
        }
        else {
            selection->ranges[merged] = *current;

            ++merged;
        }
    }

    selection->count = merged;
}

static int cut_field_selected(const cut_selection* selection, size_t* cursor,
                              unsigned long field) {
    while (*cursor < selection->count && field > selection->ranges[*cursor].last) {
        ++*cursor;
    }

    return *cursor < selection->count && field >= selection->ranges[*cursor].first;
}

static int cut_parse_number(const char* text, char** end, unsigned long* value) {
    errno  = 0;
    *value = strtoul(text, end, 10);

    if (*end == text)
        return CUT_LIST_INVALID;

    if (errno == ERANGE)
        return CUT_LIST_TOO_LARGE;

    return CUT_LIST_OK;
}

static int cut_field_list(const char* list, cut_selection* selection) {
    const char* cursor = list;

    if (*cursor == '\0')
        return CUT_LIST_INVALID;

    for (;;) {
        const char* item = cursor;
        char*       end;

        unsigned long first;
        unsigned long last;

        if (*item == '-') {
            int status = cut_parse_number(item + 1, &end, &last);
            if (status != CUT_LIST_OK)
                return status;

            if (last == 0)
                return CUT_LIST_INVALID;

            first = 1;
        }
        else {
            int status = cut_parse_number(item, &end, &first);
            if (status != CUT_LIST_OK)
                return status;

            if (first == 0)
                return CUT_LIST_INVALID;

            last = first;

            if (*end == '-') {
                if (end[1] == '\0' || end[1] == ',') {
                    last = ULONG_MAX;

                    ++end;
                }
                else {
                    char* range_end;

                    status = cut_parse_number(end + 1, &range_end, &last);
                    if (status != CUT_LIST_OK)
                        return status;

                    if (last == 0)
                        return CUT_LIST_INVALID;

                    end = range_end;
                }
            }
        }

        if (first > last)
            return CUT_LIST_INVALID;

        if (cut_selection_add(selection, first, last) != 0)
            return CUT_LIST_OUT_OF_MEMORY;

        if (*end == '\0')
            break;

        if (*end != ',')
            return CUT_LIST_INVALID;

        cursor = end + 1;

        if (*cursor == '\0')
            return CUT_LIST_INVALID;
    }

    return CUT_LIST_OK;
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

static int cut_fd(int fd, const char* name, char delimiter,
                  const cut_selection* selection) {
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
        size_t        range   = 0;
        int           emitted = 0;

        for (;;) {
            char* end = cursor;

            while (*end != delimiter && *end != '\n' && *end != '\0') {
                ++end;
            }

            char saved = *end;

            *end = '\0';

            if (cut_field_selected(selection, &range, field)) {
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

    cut_selection selection;

    cut_selection_init(&selection);

    int list_status = cut_field_list(list, &selection);
    if (list_status == CUT_LIST_TOO_LARGE) {
        cut_selection_destroy(&selection);
        cu_error("cut", "field number is too large");

        return 2;
    }

    if (list_status == CUT_LIST_OUT_OF_MEMORY) {
        cut_selection_destroy(&selection);

        return cu_error("cut", "out of memory");
    }

    if (list_status != CUT_LIST_OK) {
        cut_selection_destroy(&selection);

        return cu_usage("cut", "-f LIST [-d DELIM] [FILE]...");
    }

    cut_selection_normalize(&selection);

    int status = 0;

    if (first_file < 0) {
        status = cut_fd(CU_STDIN, "standard input", delimiter, &selection);

        cut_selection_destroy(&selection);

        return status;
    }

    for (int i = first_file; i < argc; ++i) {
        int fd = __builtin_strcmp(argv[i], "-") == 0 ? CU_STDIN : open(argv[i], O_RDONLY);
        if (fd < 0) {
            cu_error("cut", argv[i]);

            status = 1;

            continue;
        }

        status |= cut_fd(fd, argv[i], delimiter, &selection);

        if (fd != CU_STDIN)
            close(fd);
    }

    cut_selection_destroy(&selection);

    return status;
}
