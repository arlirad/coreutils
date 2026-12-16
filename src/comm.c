#include "common.h"
#include "records.h"

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int         suppressed[3];
static const char* output_delimiter = "\t";
static int         zero_terminated;
static int         check_order = 1;

static char terminator(void) {
    return zero_terminated ? '\0' : '\n';
}

static int compare_records(const cu_record* left, const cu_record* right) {
    size_t common = left->length < right->length ? left->length : right->length;

    int order = common == 0 ? 0 : memcmp(left->data, right->data, common);

    if (order != 0)
        return order < 0 ? -1 : 1;

    if (left->length == right->length)
        return 0;

    return left->length < right->length ? -1 : 1;
}

static int check_sorted(const cu_record_list* list, int number) {
    for (size_t index = 1; index < list->count; ++index) {
        if (compare_records(&list->records[index - 1], &list->records[index]) > 0) {
            char message[64];

            snprintf(message, sizeof message, "file %d is not in sorted order", number);

            cu_error("comm", message);

            return 1;
        }
    }

    return 0;
}

static int print_column(int column, const cu_record* record) {
    if (suppressed[column])
        return 0;

    for (int earlier = 0; earlier < column; ++earlier) {
        if (!suppressed[earlier] && cu_puts_fd(CU_STDOUT, output_delimiter) < 0)
            return -1;
    }

    if (cu_write_all(CU_STDOUT, record->data, record->length) < 0)
        return -1;

    char ending[1] = {terminator()};

    return cu_write_all(CU_STDOUT, ending, 1);
}

static int print_help(void) {
    static const cu_option options[] = {
        {'1', NULL, NULL, "suppress column 1 (lines unique to FILE1)"},
        {'2', NULL, NULL, "suppress column 2 (lines unique to FILE2)"},
        {'3', NULL, NULL, "suppress column 3 (lines that appear in both files)"},
        {0, "check-order", NULL,
         "check that the input is correctly sorted, even if\n"
         "                          all input lines are pairable"},
        {0, "nocheck-order", NULL, "do not check that the input is correctly sorted"},
        {0, "output-delimiter", "STR", "separate columns with STR"},
        {0, "total", NULL, "output a summary"},
        {'z', "zero-terminated", NULL, "line delimiter is NUL, not newline"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("comm", "[OPTION]... FILE1 FILE2",
                           "Compare sorted files FILE1 and FILE2 line by line.\n"
                           "\n"
                           "With no options, produce three-column output.  Column one\n"
                           "contains lines unique to FILE1, column two contains lines\n"
                           "unique to FILE2, and column three contains lines common to\n"
                           "both files.",
                           options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("comm", "[OPTION]... FILE1 FILE2");

    return 1;
}

int main(int argc, char** argv) {
    suppressed[0]    = 0;
    suppressed[1]    = 0;
    suppressed[2]    = 0;
    output_delimiter = "\t";
    zero_terminated  = 0;
    check_order      = 1;

    static const struct option long_options[] = {
        {"check-order", no_argument, NULL, 1000},
        {"nocheck-order", no_argument, NULL, 1001},
        {"output-delimiter", required_argument, NULL, 1002},
        {"total", no_argument, NULL, 1003},
        {"zero-terminated", no_argument, NULL, 'z'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    int total = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "123zhV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "123zhV", long_options, NULL)) != -1) {
        switch (option) {
        case '1':
            suppressed[0] = 1;

            break;
        case '2':
            suppressed[1] = 1;

            break;
        case '3':
            suppressed[2] = 1;

            break;
        case 'z':
            zero_terminated = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("comm");
        case 1000:
            check_order = 1;

            break;
        case 1001:
            check_order = 0;

            break;
        case 1002:
            output_delimiter = optarg;

            break;
        case 1003:
            total = 1;

            break;
        default:
            return usage();
        }
    }

    if (argc - optind != 2) {
        if (argc - optind < 2)
            return cu_missing_operand("comm");

        return usage();
    }

    cu_record_list files[2];

    cu_record_list_init(&files[0]);
    cu_record_list_init(&files[1]);

    int status = 0;

    for (int number = 0; number < 2; ++number) {
        const char* path = argv[optind + number];

        int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

        if (fd < 0) {
            char message[256];

            snprintf(message, sizeof message, "%s: %s", path, strerror(errno));

            status = cu_error("comm", message);

            cu_record_list_free(&files[0]);
            cu_record_list_free(&files[1]);

            return status;
        }

        if (cu_read_records(fd, terminator(), &files[number]) != 0) {
            cu_error("comm", "out of memory or read error");

            status = 1;
        }

        if (fd != CU_STDIN && cu_close(fd, "comm", path) != 0)
            status = 1;

        if (status != 0) {
            cu_record_list_free(&files[0]);
            cu_record_list_free(&files[1]);

            return status;
        }
    }

    if (check_order) {
        status |= check_sorted(&files[0], 1);
        status |= check_sorted(&files[1], 2);
    }

    size_t first  = 0;
    size_t second = 0;

    unsigned long only_first  = 0;
    unsigned long only_second = 0;
    unsigned long both        = 0;

    while (first < files[0].count && second < files[1].count) {
        int order = compare_records(&files[0].records[first], &files[1].records[second]);
        if (order < 0) {
            ++only_first;

            status |= print_column(0, &files[0].records[first++]) != 0 ? 1 : 0;
        }
        else if (order > 0) {
            ++only_second;

            status |= print_column(1, &files[1].records[second++]) != 0 ? 1 : 0;
        }
        else {
            ++both;

            status |= print_column(2, &files[0].records[first]) != 0 ? 1 : 0;

            ++first;
            ++second;
        }
    }

    while (first < files[0].count) {
        ++only_first;

        status |= print_column(0, &files[0].records[first++]) != 0 ? 1 : 0;
    }

    while (second < files[1].count) {
        ++only_second;

        status |= print_column(1, &files[1].records[second++]) != 0 ? 1 : 0;
    }

    if (total) {
        char summary[128];

        int length = snprintf(summary, sizeof summary, "%lu\t%lu\t%lu\ttotal\n",
                              only_first, only_second, both);

        if (length > 0 && cu_write_all(CU_STDOUT, summary, (size_t) length) < 0)
            status = 1;
    }

    cu_record_list_free(&files[0]);
    cu_record_list_free(&files[1]);

    return status;
}
