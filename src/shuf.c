#include "common.h"
#include "records.h"

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int                echo_mode;
static long               head_count = -1;
static int                repeat;
static const char*        output_path;
static int                zero_terminated;
static int                have_range;
static unsigned long long range_low;
static unsigned long long range_high;

static char terminator(void) {
    return zero_terminated ? '\0' : '\n';
}

static size_t random_index(size_t upper) {
    if (upper <= 1)
        return 0;

    return (size_t) ((unsigned long) random() % upper);
}

static int write_entry(int fd, const cu_record* entry) {
    if (cu_write_all(fd, entry->data, entry->length) < 0)
        return -1;

    char ending = terminator();

    return cu_write_all(fd, &ending, 1);
}

static int parse_range(const char* text) {
    char* end = NULL;

    range_low = strtoull(text, &end, 10);

    if (end == text || *end != '-')
        return -1;

    const char* high_text = end + 1;

    range_high = strtoull(high_text, &end, 10);

    if (end == high_text || *end != '\0' || range_low > range_high)
        return -1;

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'e', "echo", NULL, "treat each ARG as an input line"},
        {'i', "input-range", "LO-HI", "treat each number LO through HI as an input line"},
        {'n', "head-count", "COUNT", "output at most COUNT lines"},
        {'o', "output", "FILE", "write result to FILE instead of standard output"},
        {'r', "repeat", NULL, "output lines can be repeated"},
        {'z', "zero-terminated", NULL, "line delimiter is NUL, not newline"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "shuf", "[OPTION]... [FILE]",
        "Write a random permutation of the input lines to standard output.\n"
        "With no FILE, or when FILE is -, read standard input.",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("shuf", "[OPTION]... [FILE]");

    return 1;
}

int main(int argc, char** argv) {
    echo_mode       = 0;
    head_count      = -1;
    repeat          = 0;
    output_path     = NULL;
    zero_terminated = 0;
    have_range      = 0;

    static const struct option long_options[] = {
        {"echo", no_argument, NULL, 'e'},
        {"input-range", required_argument, NULL, 'i'},
        {"head-count", required_argument, NULL, 'n'},
        {"output", required_argument, NULL, 'o'},
        {"repeat", no_argument, NULL, 'r'},
        {"zero-terminated", no_argument, NULL, 'z'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "ei:n:o:rzhV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "ei:n:o:rzhV", long_options, NULL)) != -1) {
        switch (option) {
        case 'e':
            echo_mode = 1;

            break;
        case 'i':
            if (parse_range(optarg) != 0)
                return cu_error("shuf", "invalid input range");

            have_range = 1;

            break;
        case 'n': {
            char* end = NULL;

            head_count = strtol(optarg, &end, 10);

            if (end == optarg || *end != '\0' || head_count < 0)
                return cu_error("shuf", "invalid line count");

            break;
        }
        case 'o':
            output_path = optarg;

            break;
        case 'r':
            repeat = 1;

            break;
        case 'z':
            zero_terminated = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("shuf");
        default:
            return usage();
        }
    }

    if (echo_mode && have_range)
        return cu_error("shuf", "cannot combine -e and -i options");

    cu_record_list entries;

    cu_record_list_init(&entries);

    if (echo_mode) {
        for (int index = optind; index < argc; ++index) {
            if (cu_record_list_add(&entries, argv[index], strlen(argv[index])) != 0) {
                cu_record_list_free(&entries);

                return cu_error("shuf", "out of memory");
            }
        }
    }
    else if (have_range) {
        if (argc != optind) {
            cu_record_list_free(&entries);

            return usage();
        }

        for (unsigned long long value = range_low;; ++value) {
            char buffer[32];

            int length = snprintf(buffer, sizeof buffer, "%llu", value);

            if (length < 0 ||
                cu_record_list_add(&entries, buffer, (size_t) length) != 0) {
                cu_record_list_free(&entries);

                return cu_error("shuf", "out of memory");
            }

            if (value == range_high)
                break;
        }
    }
    else {
        if (argc - optind > 1) {
            cu_record_list_free(&entries);

            return usage();
        }

        const char* path = optind < argc ? argv[optind] : "-";

        int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

        if (fd < 0) {
            char message[256];

            snprintf(message, sizeof message, "%s: %s", path, strerror(errno));

            cu_record_list_free(&entries);

            return cu_error("shuf", message);
        }

        if (cu_read_records(fd, terminator(), &entries) != 0) {
            if (fd != CU_STDIN)
                (void) close(fd);

            cu_record_list_free(&entries);

            return cu_error("shuf", "out of memory or read error");
        }

        if (fd != CU_STDIN && cu_close(fd, "shuf", path) != 0) {
            cu_record_list_free(&entries);

            return 1;
        }
    }

    srandom((unsigned int) time(NULL));

    int output = CU_STDOUT;

    if (output_path != NULL) {
        output = open(output_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (output < 0) {
            char message[256];

            snprintf(message, sizeof message, "%s: %s", output_path, strerror(errno));

            cu_record_list_free(&entries);

            return cu_error("shuf", message);
        }
    }

    int status = 0;

    if (repeat) {
        long produced = 0;

        while (entries.count != 0 && (head_count < 0 || produced < head_count)) {
            if (write_entry(output, &entries.records[random_index(entries.count)]) != 0) {
                status = cu_error("shuf", "write error");

                break;
            }

            ++produced;
        }
    }
    else {
        for (size_t index = entries.count; index-- > 1;) {
            size_t other = random_index(index + 1);

            cu_record swap = entries.records[index];

            entries.records[index] = entries.records[other];
            entries.records[other] = swap;
        }

        size_t limit = entries.count;

        if (head_count >= 0 && (size_t) head_count < limit)
            limit = (size_t) head_count;

        for (size_t index = 0; index < limit; ++index) {
            if (write_entry(output, &entries.records[index]) != 0) {
                status = cu_error("shuf", "write error");

                break;
            }
        }
    }

    if (output != CU_STDOUT && close(output) != 0)
        status = 1;

    cu_record_list_free(&entries);

    return status;
}
