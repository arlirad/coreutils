#include "common.h"
#include "records.h"

#include <ctype.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    cu_record_list lines;
} join_file;

static size_t      join_field[2] = {1, 1};
static int         ignore_case;
static int         print_unpaired[2];
static int         only_unpaired[2];
static const char* empty_replace;
static char        separator;
static int         header;
static int         check_order = 1;
static int         zero_terminated;

typedef struct {
    size_t file;
    size_t field; /* 0 for the join field */
} join_output_field;

static join_output_field* output_format;
static size_t             output_format_count;

static char terminator(void) {
    return zero_terminated ? '\0' : '\n';
}

static int is_blank(char value) {
    return value == ' ' || value == '\t';
}

/* 1-based field NUMBER of LINE; returns 0 when it exists. */
static int field_bounds(const cu_record* line, size_t number, size_t* start,
                        size_t* length) {
    size_t position = 0;
    size_t current  = 0;

    if (separator != '\0') {
        for (;;) {
            size_t begin = position;

            while (position < line->length && line->data[position] != separator) {
                ++position;
            }

            ++current;

            if (current == number) {
                *start  = begin;
                *length = position - begin;

                return 0;
            }

            if (position >= line->length)
                return -1;

            ++position;
        }
    }

    while (position < line->length) {
        while (position < line->length && is_blank(line->data[position])) {
            ++position;
        }

        size_t begin = position;

        while (position < line->length && !is_blank(line->data[position])) {
            ++position;
        }

        if (begin == position)
            break;

        ++current;

        if (current == number) {
            *start  = begin;
            *length = position - begin;

            return 0;
        }
    }

    return -1;
}

static int key_bounds(const cu_record* line, size_t number, size_t* start,
                      size_t* length) {
    if (field_bounds(line, number, start, length) != 0) {
        *start  = 0;
        *length = 0;
    }

    return 0;
}

static int compare_field(const cu_record* left, size_t left_field, const cu_record* right,
                         size_t right_field) {
    size_t left_start;
    size_t left_length;
    size_t right_start;
    size_t right_length;

    key_bounds(left, left_field, &left_start, &left_length);
    key_bounds(right, right_field, &right_start, &right_length);

    size_t common = left_length < right_length ? left_length : right_length;

    for (size_t index = 0; index < common; ++index) {
        unsigned char left_value  = (unsigned char) left->data[left_start + index];
        unsigned char right_value = (unsigned char) right->data[right_start + index];

        if (ignore_case) {
            left_value  = (unsigned char) tolower(left_value);
            right_value = (unsigned char) tolower(right_value);
        }

        if (left_value != right_value)
            return left_value < right_value ? -1 : 1;
    }

    if (left_length == right_length)
        return 0;

    return left_length < right_length ? -1 : 1;
}

static int compare_keys(const cu_record* left, const cu_record* right) {
    return compare_field(left, join_field[0], right, join_field[1]);
}

static int same_key(const cu_record* left, const cu_record* right, size_t number) {
    return compare_field(left, join_field[number], right, join_field[number]) == 0;
}

static int check_sorted(const join_file* file, int number) {
    for (size_t index = 1; index < file->lines.count; ++index) {
        if (compare_field(&file->lines.records[index - 1], join_field[number],
                          &file->lines.records[index], join_field[number]) > 0) {
            char message[64];

            snprintf(message, sizeof message, "file %d is not in sorted order",
                     number + 1);

            cu_error("join", message);

            return 1;
        }
    }

    return 0;
}

static int write_field(cu_buffer* output, const cu_record* line, size_t number) {
    size_t start;
    size_t length;

    if (field_bounds(line, number, &start, &length) != 0) {
        if (empty_replace == NULL)
            return 0;

        return cu_buffer_append(output, empty_replace, strlen(empty_replace));
    }

    return cu_buffer_append(output, line->data + start, length);
}

static int write_separator(cu_buffer* output) {
    char value = separator != '\0' ? separator : ' ';

    return cu_buffer_push(output, value);
}

static int write_join_field(cu_buffer* output, const cu_record* line, size_t number) {
    size_t start;
    size_t length;

    if (field_bounds(line, number, &start, &length) == 0)
        return cu_buffer_append(output, line->data + start, length);

    if (empty_replace != NULL)
        return cu_buffer_append(output, empty_replace, strlen(empty_replace));

    return 0;
}

static int output_pair(const cu_record* first, const cu_record* second) {
    cu_buffer output;

    int used = 0;

    cu_buffer_init(&output);

    if (output_format_count != 0) {
        for (size_t index = 0; index < output_format_count; ++index) {
            if (used++ != 0 && write_separator(&output) != 0)
                goto failed;

            const join_output_field* spec = &output_format[index];

            if (spec->field == 0) {
                if (write_join_field(&output, first, join_field[0]) != 0)
                    goto failed;
            }
            else if (write_field(&output, spec->file == 1 ? first : second,
                                 spec->field) != 0) {
                goto failed;
            }
        }
    }
    else {
        size_t start;
        size_t length;

        if (write_join_field(&output, first, join_field[0]) != 0)
            goto failed;

        for (size_t field = 1;; ++field) {
            if (field == join_field[0])
                continue;

            if (field_bounds(first, field, &start, &length) != 0)
                break;

            if (write_separator(&output) != 0 ||
                cu_buffer_append(&output, first->data + start, length) != 0)
                goto failed;
        }

        for (size_t field = 1;; ++field) {
            if (field == join_field[1])
                continue;

            if (field_bounds(second, field, &start, &length) != 0)
                break;

            if (write_separator(&output) != 0 ||
                cu_buffer_append(&output, second->data + start, length) != 0)
                goto failed;
        }
    }

    if (cu_buffer_push(&output, terminator()) != 0 ||
        cu_buffer_flush(&output, CU_STDOUT) != 0) {
        cu_buffer_free(&output);

        return -1;
    }

    cu_buffer_free(&output);

    return 0;

failed:
    cu_buffer_free(&output);

    return -1;
}

static int output_unpaired(const cu_record* line, size_t number) {
    cu_buffer output;

    cu_buffer_init(&output);

    if (output_format_count != 0) {
        for (size_t index = 0; index < output_format_count; ++index) {
            const join_output_field* spec = &output_format[index];

            if (index != 0 && write_separator(&output) != 0)
                goto failed;

            if (spec->field == 0) {
                if (spec->file == 0 || spec->file == number + 1) {
                    if (write_join_field(&output, line, join_field[number]) != 0)
                        goto failed;
                }
                else if (empty_replace != NULL &&
                         cu_buffer_append(&output, empty_replace,
                                          strlen(empty_replace)) != 0) {
                    goto failed;
                }
            }
            else if (spec->file == number + 1) {
                if (write_field(&output, line, spec->field) != 0)
                    goto failed;
            }
            else if (empty_replace != NULL &&
                     cu_buffer_append(&output, empty_replace, strlen(empty_replace)) !=
                         0) {
                goto failed;
            }
        }
    }
    else {
        size_t start;
        size_t length;

        if (write_join_field(&output, line, join_field[number]) != 0)
            goto failed;

        for (size_t field = 1;; ++field) {
            if (field == join_field[number])
                continue;

            if (field_bounds(line, field, &start, &length) != 0)
                break;

            if (write_separator(&output) != 0 ||
                cu_buffer_append(&output, line->data + start, length) != 0)
                goto failed;
        }
    }

    if (cu_buffer_push(&output, terminator()) != 0 ||
        cu_buffer_flush(&output, CU_STDOUT) != 0) {
        cu_buffer_free(&output);

        return -1;
    }

    cu_buffer_free(&output);

    return 0;

failed:
    cu_buffer_free(&output);

    return -1;
}

static int join_files(join_file* files) {
    size_t first  = 0;
    size_t second = 0;

    int suppress_pairs = only_unpaired[0] || only_unpaired[1];

    while (first < files[0].lines.count && second < files[1].lines.count) {
        int order =
            compare_keys(&files[0].lines.records[first], &files[1].lines.records[second]);
        if (order < 0) {
            if ((print_unpaired[0] || only_unpaired[0]) &&
                output_unpaired(&files[0].lines.records[first], 0) != 0)
                return -1;

            ++first;
        }
        else if (order > 0) {
            if ((print_unpaired[1] || only_unpaired[1]) &&
                output_unpaired(&files[1].lines.records[second], 1) != 0)
                return -1;

            ++second;
        }
        else {
            size_t first_end  = first + 1;
            size_t second_end = second + 1;

            while (first_end < files[0].lines.count &&
                   same_key(&files[0].lines.records[first],
                            &files[0].lines.records[first_end], 0)) {
                ++first_end;
            }

            while (second_end < files[1].lines.count &&
                   same_key(&files[1].lines.records[second],
                            &files[1].lines.records[second_end], 1)) {
                ++second_end;
            }

            if (!suppress_pairs) {
                for (size_t left = first; left < first_end; ++left) {
                    for (size_t right = second; right < second_end; ++right) {
                        if (output_pair(&files[0].lines.records[left],
                                        &files[1].lines.records[right]) != 0)
                            return -1;
                    }
                }
            }

            first  = first_end;
            second = second_end;
        }
    }

    while (first < files[0].lines.count) {
        if ((print_unpaired[0] || only_unpaired[0]) &&
            output_unpaired(&files[0].lines.records[first], 0) != 0)
            return -1;

        ++first;
    }

    while (second < files[1].lines.count) {
        if ((print_unpaired[1] || only_unpaired[1]) &&
            output_unpaired(&files[1].lines.records[second], 1) != 0)
            return -1;

        ++second;
    }

    return 0;
}

static int add_output_spec(const char* text) {
    const char* cursor = text;

    while (*cursor != '\0') {
        while (*cursor == ',' || *cursor == ' ' || *cursor == '\t') {
            ++cursor;
        }

        if (*cursor == '\0')
            break;

        char* end = NULL;

        long file  = strtol(cursor, &end, 10);
        long field = 0;

        if (end == cursor)
            return -1;

        cursor = end;

        if (*cursor == '.') {
            ++cursor;

            field = strtol(cursor, &end, 10);

            if (end == cursor)
                return -1;

            cursor = end;
        }

        if (field == 0) {
            if (file != 0)
                return -1;
        }
        else if (file != 1 && file != 2) {
            return -1;
        }

        join_output_field* grown =
            realloc(output_format, (output_format_count + 1) * sizeof *grown);
        if (grown == NULL)
            return -1;

        output_format                            = grown;
        output_format[output_format_count].file  = (size_t) file;
        output_format[output_format_count].field = (size_t) field;

        ++output_format_count;
    }

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {0, "header", NULL, "treat the first line in each file as field headers"},
        {'1', NULL, "FIELD", "join on this FIELD of file 1"},
        {'2', NULL, "FIELD", "join on this FIELD of file 2"},
        {'j', NULL, "FIELD", "equivalent to '-1 FIELD -2 FIELD'"},
        {'a', NULL, "FILENUM", "also print unpairable lines from file FILENUM"},
        {'e', NULL, "EMPTY", "replace missing input fields with EMPTY"},
        {'i', NULL, NULL, "ignore differences in case when comparing fields"},
        {'o', NULL, "FORMAT", "obey FORMAT while constructing output line"},
        {'t', NULL, "CHAR", "use CHAR as input and output field separator"},
        {'v', NULL, "FILENUM", "like -a FILENUM, but suppress joined output lines"},
        {'z', NULL, NULL, "line delimiter is NUL, not newline"},
        {0, "check-order", NULL, "check that the input is correctly sorted"},
        {0, "nocheck-order", NULL, "do not check that the input is correctly sorted"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "join", "[OPTION]... FILE1 FILE2",
        "For each pair of input lines with identical join fields, write a line to\n"
        "standard output.  The default join field is the first, delimited by blanks.\n"
        "When FILE1 or FILE2 (not both) is -, read standard input.",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("join", "[OPTION]... FILE1 FILE2");

    return 1;
}

int main(int argc, char** argv) {
    join_field[0]     = 1;
    join_field[1]     = 1;
    ignore_case       = 0;
    print_unpaired[0] = 0;
    print_unpaired[1] = 0;
    only_unpaired[0]  = 0;
    only_unpaired[1]  = 0;
    empty_replace     = NULL;
    separator         = '\0';
    header            = 0;
    check_order       = 1;
    zero_terminated   = 0;

    static const struct option long_options[] = {
        {"header", no_argument, NULL, 1000},
        {"check-order", no_argument, NULL, 1001},
        {"nocheck-order", no_argument, NULL, 1002},
        {"zero-terminated", no_argument, NULL, 'z'},
        {"ignore-case", no_argument, NULL, 'i'},
        {"join-field", required_argument, NULL, 'j'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "1:2:j:a:e:io:t:v:zhV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "1:2:j:a:e:io:t:v:zhV", long_options,
                                 NULL)) != -1) {
        switch (option) {
        case '1':
            join_field[0] = (size_t) strtoul(optarg, NULL, 10);

            break;
        case '2':
            join_field[1] = (size_t) strtoul(optarg, NULL, 10);

            break;
        case 'j':
            join_field[0] = join_field[1] = (size_t) strtoul(optarg, NULL, 10);

            break;
        case 'a':
        case 'v': {
            int number = (int) strtol(optarg, NULL, 10);

            if (number != 1 && number != 2)
                return cu_error("join", "invalid file number");

            if (option == 'a')
                print_unpaired[number - 1] = 1;
            else
                only_unpaired[number - 1] = 1;

            break;
        }
        case 'e':
            empty_replace = optarg;

            break;
        case 'i':
            ignore_case = 1;

            break;
        case 'o':
            if (add_output_spec(optarg) != 0)
                return cu_error("join", "invalid field specifier");

            break;
        case 't':
            if (optarg[0] == '\0' || optarg[1] != '\0')
                return cu_error("join", "multi-character tab");

            separator = optarg[0];

            break;
        case 'z':
            zero_terminated = 1;

            break;
        case 1000:
            header = 1;

            break;
        case 1001:
            check_order = 1;

            break;
        case 1002:
            check_order = 0;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("join");
        default:
            return usage();
        }
    }

    if (join_field[0] == 0 || join_field[1] == 0)
        return cu_error("join", "invalid field number");

    if (argc - optind != 2) {
        if (argc - optind < 2)
            return cu_missing_operand("join");

        return usage();
    }

    join_file files[2];

    int status = 0;

    for (int number = 0; number < 2; ++number) {
        const char* path = argv[optind + number];

        int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

        cu_record_list_init(&files[number].lines);

        if (fd < 0) {
            char message[256];

            snprintf(message, sizeof message, "%s: %s", path, strerror(errno));

            status = cu_error("join", message);
        }
        else {
            if (cu_read_records(fd, terminator(), &files[number].lines) != 0) {
                cu_error("join", "out of memory or read error");

                status = 1;
            }

            if (fd != CU_STDIN && cu_close(fd, "join", path) != 0)
                status = 1;
        }

        if (status != 0) {
            for (int index = 0; index < 2; ++index) {
                cu_record_list_free(&files[index].lines);
            }

            free(output_format);

            return status;
        }
    }

    size_t starts[2] = {0, 0};

    if (header && files[0].lines.count != 0 && files[1].lines.count != 0) {
        if (output_pair(&files[0].lines.records[0], &files[1].lines.records[0]) != 0) {
            cu_error("join", "write error");

            status = 1;
        }

        starts[0] = 1;
        starts[1] = 1;
    }

    if (check_order) {
        status |= check_sorted(&files[0], 0);
        status |= check_sorted(&files[1], 1);
    }

    join_file trimmed[2] = {
        {files[0].lines},
        {files[1].lines},
    };

    trimmed[0].lines.records += starts[0];
    trimmed[0].lines.count -= starts[0];
    trimmed[1].lines.records += starts[1];
    trimmed[1].lines.count -= starts[1];

    if (join_files(trimmed) != 0) {
        cu_error("join", "write error");

        status = 1;
    }

    cu_record_list_free(&files[0].lines);
    cu_record_list_free(&files[1].lines);
    free(output_format);

    return status;
}
