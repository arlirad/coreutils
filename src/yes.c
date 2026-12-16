#include "common.h"

#include <getopt.h>
#include <stdio.h>

static int print_help(void) {
    static const cu_option options[] = {
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("yes", "[STRING]...",
                           "Repeatedly output a line with all specified STRING(s), or "
                           "'y'.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "", long_options, NULL)) != -1) {
        switch (option) {
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("yes");
        default:
            return cu_usage("yes", "[STRING]...");
        }
    }

    size_t length = 1;

    for (int index = optind; index < argc; ++index) {
        length += strlen(argv[index]) + 1;
    }

    char* line = (char*) malloc(length);
    if (line == NULL)
        return cu_error("yes", "cannot allocate memory");

    size_t used = 0;

    if (optind == argc) {
        line[used++] = 'y';
    }
    else {
        for (int index = optind; index < argc; ++index) {
            if (index != optind)
                line[used++] = ' ';

            size_t argument_length = strlen(argv[index]);

            memcpy(line + used, argv[index], argument_length);

            used += argument_length;
        }
    }

    line[used++] = '\n';

    for (;;) {
        if (cu_write_all(CU_STDOUT, line, used) < 0) {
            free(line);

            return 1;
        }
    }
}
