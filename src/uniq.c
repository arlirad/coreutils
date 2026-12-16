#include "common.h"
#include "records.h"

#include <ctype.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int  count_lines;
static int  repeated_only;
static int  all_repeated;
static int  unique_only;
static int  ignore_case;
static long skip_fields;
static long skip_chars;
static long check_chars = -1;
static int  zero_terminated;

static char terminator(void) {
    return zero_terminated ? '\0' : '\n';
}

static int is_blank(char value) {
    return value == ' ' || value == '\t';
}

/* First byte of the comparison key: SKIP_FIELDS blank-separated fields, then
 * SKIP_CHARS characters. */
static size_t key_offset(const cu_record* record) {
    size_t position = 0;

    for (long field = 0; field < skip_fields; ++field) {
        while (position < record->length && is_blank(record->data[position])) {
            ++position;
        }

        while (position < record->length && !is_blank(record->data[position])) {
            ++position;
        }
    }

    position += (size_t) skip_chars;

    if (position > record->length)
        position = record->length;

    return position;
}

static int fold(char value) {
    return ignore_case ? tolower((unsigned char) value) : (unsigned char) value;
}

static int records_equal(const cu_record* left, const cu_record* right) {
    size_t left_start   = key_offset(left);
    size_t right_start  = key_offset(right);
    size_t left_length  = left->length - left_start;
    size_t right_length = right->length - right_start;

    if (check_chars >= 0) {
        if (left_length > (size_t) check_chars)
            left_length = (size_t) check_chars;

        if (right_length > (size_t) check_chars)
            right_length = (size_t) check_chars;
    }

    if (left_length != right_length)
        return 0;

    for (size_t index = 0; index < left_length; ++index) {
        if (fold(left->data[left_start + index]) !=
            fold(right->data[right_start + index]))
            return 0;
    }

    return 1;
}

static int write_record(const cu_record* record) {
    if (cu_write_all(CU_STDOUT, record->data, record->length) < 0)
        return -1;

    char ending = terminator();

    return cu_write_all(CU_STDOUT, &ending, 1);
}

static int write_group(cu_record* group, size_t count) {
    if (all_repeated) {
        if (count < 2)
            return 0;

        for (size_t index = 0; index < count; ++index) {
            if (write_record(&group[index]) != 0)
                return -1;
        }

        return 0;
    }

    int wanted = count == 1 ? !repeated_only : !unique_only;
    if (!wanted)
        return 0;

    if (count_lines) {
        char buffer[32];

        int length = snprintf(buffer, sizeof buffer, "%7lu ", (unsigned long) count);

        if (length < 0 || cu_write_all(CU_STDOUT, buffer, (size_t) length) < 0)
            return -1;
    }

    return write_record(&group[0]);
}

static int print_help(void) {
    static const cu_option options[] = {
        {'c', "count", NULL, "prefix lines by the number of occurrences"},
        {'d', "repeated", NULL, "only print duplicate lines, one for each group"},
        {'D', NULL, NULL, "print all duplicate lines"},
        {0, "all-repeated", "METHOD", "like -D, but allow separating groups"},
        {'f', "skip-fields", "N", "avoid comparing the first N fields"},
        {'i', "ignore-case", NULL, "ignore differences in case when comparing"},
        {'s', "skip-chars", "N", "avoid comparing the first N characters"},
        {'u', "unique", NULL, "only print unique lines"},
        {'w', "check-chars", "N", "compare no more than N characters in lines"},
        {'z', "zero-terminated", NULL, "line delimiter is NUL, not newline"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "uniq", "[OPTION]... [INPUT [OUTPUT]]",
        "Filter adjacent matching lines from INPUT (or standard input),\n"
        "writing to OUTPUT (or standard output).\n"
        "\n"
        "With no options, matching lines are merged to the first occurrence.",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("uniq", "[OPTION]... [INPUT [OUTPUT]]");

    return 1;
}

int main(int argc, char** argv) {
    count_lines     = 0;
    repeated_only   = 0;
    all_repeated    = 0;
    unique_only     = 0;
    ignore_case     = 0;
    skip_fields     = 0;
    skip_chars      = 0;
    check_chars     = -1;
    zero_terminated = 0;

    static const struct option long_options[] = {
        {"count", no_argument, NULL, 'c'},
        {"repeated", no_argument, NULL, 'd'},
        {"all-repeated", optional_argument, NULL, 'D'},
        {"skip-fields", required_argument, NULL, 'f'},
        {"ignore-case", no_argument, NULL, 'i'},
        {"skip-chars", required_argument, NULL, 's'},
        {"unique", no_argument, NULL, 'u'},
        {"check-chars", required_argument, NULL, 'w'},
        {"zero-terminated", no_argument, NULL, 'z'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "cdDf:is:uw:zhV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "cdDf:is:uw:zhV", long_options, NULL)) !=
           -1) {
        switch (option) {
        case 'c':
            count_lines = 1;

            break;
        case 'd':
            repeated_only = 1;

            break;
        case 'D':
            all_repeated = 1;

            break;
        case 'f':
            skip_fields = strtol(optarg, NULL, 10);

            break;
        case 'i':
            ignore_case = 1;

            break;
        case 's':
            skip_chars = strtol(optarg, NULL, 10);

            break;
        case 'u':
            unique_only = 1;

            break;
        case 'w':
            check_chars = strtol(optarg, NULL, 10);

            break;
        case 'z':
            zero_terminated = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("uniq");
        default:
            return usage();
        }
    }

    if (argc - optind > 2)
        return usage();

    const char* input_path  = optind < argc ? argv[optind] : "-";
    const char* output_path = optind + 1 < argc ? argv[optind + 1] : NULL;

    int input = strcmp(input_path, "-") == 0 ? CU_STDIN : open(input_path, O_RDONLY);

    if (input < 0) {
        char message[256];

        snprintf(message, sizeof message, "%s: %s", input_path, strerror(errno));

        return cu_error("uniq", message);
    }

    cu_record_list records;

    cu_record_list_init(&records);

    if (cu_read_records(input, terminator(), &records) != 0) {
        if (input != CU_STDIN)
            (void) close(input);

        return cu_error("uniq", "out of memory or read error");
    }

    if (input != CU_STDIN && cu_close(input, "uniq", input_path) != 0) {
        cu_record_list_free(&records);

        return 1;
    }

    int output = CU_STDOUT;

    if (output_path != NULL) {
        output = open(output_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (output < 0) {
            char message[256];

            snprintf(message, sizeof message, "%s: %s", output_path, strerror(errno));

            cu_record_list_free(&records);

            return cu_error("uniq", message);
        }
    }

    int    saved_stdout = CU_STDOUT;
    int    status       = 0;
    size_t index        = 0;

    if (output != CU_STDOUT) {
        saved_stdout = dup(CU_STDOUT);

        if (saved_stdout < 0 || dup2(output, CU_STDOUT) < 0)
            status = 1;
    }

    while (status == 0 && index < records.count) {
        size_t group = 1;

        while (index + group < records.count &&
               records_equal(&records.records[index], &records.records[index + group])) {
            ++group;
        }

        if (write_group(&records.records[index], group) != 0) {
            status = cu_error("uniq", "write error");

            break;
        }

        index += group;
    }

    if (output != CU_STDOUT) {
        if (saved_stdout >= 0 && dup2(saved_stdout, CU_STDOUT) < 0)
            status = 1;

        if (saved_stdout >= 0)
            close(saved_stdout);

        if (close(output) != 0)
            status = 1;
    }

    cu_record_list_free(&records);

    return status;
}
