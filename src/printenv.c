#include "common.h"

#include <getopt.h>
#include <stdio.h>

extern char** environ;

static int print_help(void) {
    static const cu_option options[] = {
        {'0', "null", NULL, "end each output line with NUL, not newline"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("printenv", "[OPTION]... [VARIABLE]...",
                           "Print the values of the specified environment VARIABLEs.\n"
                           "If no VARIABLE is specified, print name and value pairs "
                           "for all of them.",
                           options, sizeof options / sizeof options[0]);
}

static const char* find_variable(const char* name) {
    if (environ == NULL)
        return NULL;

    size_t length = strlen(name);

    for (char** entry = environ; *entry != NULL; ++entry) {
        if (strncmp(*entry, name, length) == 0 && (*entry)[length] == '=')
            return *entry + length + 1;
    }

    return NULL;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"null", no_argument, NULL, '0'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    int null_output = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "0", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "0", long_options, NULL)) != -1) {
        switch (option) {
        case '0':
            null_output = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("printenv");
        default:
            return cu_usage("printenv", "[OPTION]... [VARIABLE]...");
        }
    }

    const char terminator = null_output ? '\0' : '\n';

    if (optind == argc) {
        if (environ == NULL)
            return 0;

        for (char** entry = environ; *entry != NULL; ++entry) {
            if (cu_puts(*entry) < 0 || cu_write_all(CU_STDOUT, &terminator, 1) < 0)
                return 1;
        }

        return 0;
    }

    int status = 0;

    for (int index = optind; index < argc; ++index) {
        const char* value = find_variable(argv[index]);
        if (value == NULL) {
            status = 1;

            continue;
        }

        if (cu_puts(value) < 0 || cu_write_all(CU_STDOUT, &terminator, 1) < 0)
            return 1;
    }

    return status;
}
