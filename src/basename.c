#include "common.h"

#include <string.h>

static int all_slashes(const char* value) {
    if (value[0] == '\0')
        return 0;

    for (const char* cursor = value; *cursor != '\0'; ++cursor) {
        if (*cursor != '/')
            return 0;
    }

    return 1;
}

static int print_basename(const char* value, const char* suffix, char terminator) {
    if (value[0] == '\0')
        return cu_write_all(CU_STDOUT, &terminator, 1) < 0;

    if (all_slashes(value))
        return cu_puts("/") < 0 || cu_write_all(CU_STDOUT, &terminator, 1) < 0;

    size_t end = strlen(value);

    while (end != 0 && value[end - 1] == '/') {
        --end;
    }

    size_t start = end;

    while (start != 0 && value[start - 1] != '/') {
        --start;
    }

    size_t length = end - start;

    if (suffix != 0) {
        size_t suffix_length = strlen(suffix);

        if (suffix_length < length &&
            memcmp(value + start + length - suffix_length, suffix, suffix_length) == 0)
            length -= suffix_length;
    }

    return cu_write_all(CU_STDOUT, value + start, length) < 0 ||
           cu_write_all(CU_STDOUT, &terminator, 1) < 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'a', "multiple", NULL, "support multiple arguments and treat each as a NAME"},
        {'s', "suffix", "SUFFIX", "remove a trailing SUFFIX; implies -a"},
        {'z', "zero", NULL, "end each output line with NUL, not newline"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("basename", "NAME [SUFFIX]\n  or:  basename OPTION... NAME...",
                           "Print NAME with any leading directory components removed.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"multiple", no_argument, NULL, 'a'}, {"suffix", required_argument, NULL, 's'},
        {"zero", no_argument, NULL, 'z'},     {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},  {NULL, 0, NULL, 0},
    };

    int multiple = 0;
    int zero     = 0;

    const char* suffix = NULL;

    optind = 0;

    cu_permute_arguments(argc, argv, "as:zh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "as:zh", long_options, NULL)) != -1) {
        switch (option) {
        case 'a':
            multiple = 1;

            break;
        case 's':
            suffix   = optarg;
            multiple = 1;

            break;
        case 'z':
            zero = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("basename");
        default:
            return cu_usage("basename", "STRING [SUFFIX]");
        }
    }

    const int operands = argc - optind;
    if (operands == 0)
        return cu_usage("basename", "STRING [SUFFIX]");

    const char terminator = zero ? '\0' : '\n';

    if (!multiple) {
        if (operands > 2)
            return cu_usage("basename", "STRING [SUFFIX]");

        if (operands == 2)
            suffix = argv[optind + 1];

        return print_basename(argv[optind], suffix, terminator);
    }

    int status = 0;

    for (int index = optind; index < argc; ++index) {
        status |= print_basename(argv[index], suffix, terminator);
    }

    return status;
}
