#include "common.h"
#include "records.h"

#include <fcntl.h>
#include <getopt.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    size_t start;
    size_t end;
} tac_pair;

static int         before;
static int         use_regex;
static const char* separator = "\n";

static tac_pair* matches;
static size_t    match_count;
static size_t    match_capacity;

static tac_pair* records;
static size_t    record_count;
static size_t    record_capacity;

static int add_pair(tac_pair** pairs, size_t* count, size_t* capacity, size_t start,
                    size_t end) {
    if (*count == *capacity) {
        size_t next = *capacity == 0 ? 16 : *capacity * 2;

        tac_pair* grown = realloc(*pairs, next * sizeof **pairs);

        if (grown == NULL)
            return -1;

        *pairs    = grown;
        *capacity = next;
    }

    (*pairs)[*count].start = start;
    (*pairs)[*count].end   = end;

    ++*count;

    return 0;
}

static int collect_matches(const char* data, size_t length) {
    size_t separator_length = strlen(separator);
    size_t position         = 0;

    while (separator_length != 0 && position + separator_length <= length) {
        size_t found = position;

        while (found + separator_length <= length &&
               memcmp(data + found, separator, separator_length) != 0) {
            ++found;
        }

        if (found + separator_length > length)
            break;

        if (add_pair(&matches, &match_count, &match_capacity, found,
                     found + separator_length) != 0)
            return -1;

        position = found + separator_length;
    }

    return 0;
}

static int collect_regex_matches(const char* data, size_t length, regex_t* expression) {
    size_t position = 0;

    while (position <= length) {
        regmatch_t match;

        int flags = position != 0 ? REG_NOTBOL : 0;

        if (regexec(expression, data + position, 1, &match, flags) != 0)
            break;

        size_t start = position + (size_t) match.rm_so;
        size_t end   = position + (size_t) match.rm_eo;

        if (start == end) {
            if (start >= length)
                break;

            position = start + 1;

            continue;
        }

        if (add_pair(&matches, &match_count, &match_capacity, start, end) != 0)
            return -1;

        position = end;
    }

    return 0;
}

static int build_records(size_t length) {
    size_t position = 0;

    for (size_t index = 0; index < match_count; ++index) {
        size_t boundary = before ? matches[index].start : matches[index].end;

        if (boundary > position &&
            add_pair(&records, &record_count, &record_capacity, position, boundary) != 0)
            return -1;

        position = boundary;
    }

    if (position < length &&
        add_pair(&records, &record_count, &record_capacity, position, length) != 0)
        return -1;

    return 0;
}

static int tac_fd(int fd, const char* name, regex_t* expression) {
    char* data = NULL;

    size_t length = 0;

    if (cu_read_all(fd, &data, &length) != 0)
        return cu_error("tac", "out of memory");

    int failed = use_regex ? collect_regex_matches(data, length, expression)
                           : collect_matches(data, length);
    if (failed == 0)
        failed = build_records(length);

    int status = 0;

    if (failed != 0) {
        cu_error("tac", "out of memory");

        status = 1;
    }
    else {
        for (size_t index = record_count; index-- > 0;) {
            if (cu_write_all(CU_STDOUT, data + records[index].start,
                             records[index].end - records[index].start) < 0) {
                status = 1;

                break;
            }
        }
    }

    free(data);

    match_count  = 0;
    record_count = 0;

    (void) name;

    return status;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'b', "before", NULL, "attach the separator before instead of after"},
        {'r', "regex", NULL, "interpret the separator as a regular expression"},
        {'s', "separator", "STRING", "use STRING as the separator instead of newline"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("tac", "[OPTION]... [FILE]...",
                           "Write each FILE to standard output, last line first.\n"
                           "With no FILE, or when FILE is -, read standard input.",
                           options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("tac", "[OPTION]... [FILE]...");

    return 1;
}

int main(int argc, char** argv) {
    before       = 0;
    use_regex    = 0;
    separator    = "\n";
    match_count  = 0;
    record_count = 0;

    static const struct option long_options[] = {
        {"before", no_argument, NULL, 'b'},          {"regex", no_argument, NULL, 'r'},
        {"separator", required_argument, NULL, 's'}, {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},         {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "brs:hV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "brs:hV", long_options, NULL)) != -1) {
        switch (option) {
        case 'b':
            before = 1;

            break;
        case 'r':
            use_regex = 1;

            break;
        case 's':
            separator = optarg;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("tac");
        default:
            return usage();
        }
    }

    regex_t  expression;
    regex_t* expression_pointer = NULL;

    if (use_regex) {
        int status = regcomp(&expression, separator, 0);
        if (status != 0) {
            char message[256];

            regerror(status, &expression, message, sizeof message);

            return cu_error("tac", message);
        }

        expression_pointer = &expression;
    }

    int status = 0;

    if (optind == argc) {
        status = tac_fd(CU_STDIN, "-", expression_pointer);
    }
    else {
        for (int index = optind; index < argc; ++index) {
            const char* path = argv[index];

            int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

            if (fd < 0) {
                char message[256];

                snprintf(message, sizeof message, "%s: %s", path, strerror(errno));

                status = cu_error("tac", message);

                continue;
            }

            status |= tac_fd(fd, path, expression_pointer);

            if (fd != CU_STDIN)
                status |= cu_close(fd, "tac", path) != 0 ? 1 : 0;
        }
    }

    if (use_regex)
        regfree(&expression);

    return status;
}
